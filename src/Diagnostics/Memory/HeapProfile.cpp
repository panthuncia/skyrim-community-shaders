#include "Diagnostics/Memory/HeapProfile.h"

#include "Utils/Modules.h"
#include "Utils/Switches.h"

#include <intrin.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <map>
#include <unordered_map>
#include <vector>

namespace Diagnostics::Memory::Profile
{
	namespace
	{
		constexpr double kInterval = 256.0 * 1024.0;  // mean bytes from one sample to the next
		constexpr std::uint64_t kSmallestRegion = 1ull << 20;
		constexpr std::size_t kFrames = 28;
		constexpr std::uint32_t kSamples = 1u << 18;
		constexpr std::uint32_t kBuckets = 1u << 17;
		constexpr std::uint32_t kShards = 64;
		constexpr std::uint32_t kThreads = 4096;
		constexpr std::uint32_t kFilter = 1u << 22;

		enum Source : std::uint32_t
		{
			kWindowsHeap,
			kGameHeap,
			kRegion,
		};
		constexpr std::array kSourceNames{ "windows-heap", "game-heap", "region" };

		struct Sample
		{
			std::uintptr_t address = 0;
			std::uint64_t size = 0;
			double weight = 0.0;  // the bytes it stands for
			Source source = kWindowsHeap;
			std::uint32_t frames = 0;
			std::uint32_t next = 0;  // in its bucket, or in the shard's free list. 0: none
			std::array<std::uintptr_t, kFrames> stack{};
		};

		// A thread's place by its id. Two threads that share one only share the distance to the next sample. A thread_local would not do: a
		// heap call can come before a thread has this module's TLS.
		struct alignas(64) Thread
		{
			std::atomic<std::uint32_t> inside{ 0 };  // the id of the thread whose hook runs
			std::int64_t left = 0;
			std::uint64_t random = 0;
		};

		struct alignas(64) Shard
		{
			SRWLOCK lock = SRWLOCK_INIT;
			std::uint32_t free = 0;
			std::uint32_t unused = 0, end = 0;  // the samples no one took yet
		};

		// One block from VirtualAlloc: a hook of the allocator can't allocate.
		struct State
		{
			std::array<Thread, kThreads> threads;
			std::array<Shard, kShards> shards;
			std::array<std::uint32_t, kBuckets> buckets;
			std::array<std::atomic<std::uint8_t>, kFilter> filter;  // how many samples' addresses fall on each place: a free asks here first
			std::array<Sample, kSamples> samples;
			std::atomic<std::uint64_t> dropped;
		};
		State* g_state = nullptr;

		std::uint64_t Hash(std::uintptr_t a_address)
		{
			auto x = static_cast<std::uint64_t>(a_address) >> 4;
			x = (x ^ x >> 30) * 0xbf58476d1ce4e5b9ull;
			x = (x ^ x >> 27) * 0x94d049bb133111ebull;
			return x ^ x >> 31;
		}

		/** @brief Marks this thread as inside a hook. False: it already is, so the call is the allocator's own or this file's. */
		class Guard
		{
		public:
			Guard() :
				id(::GetCurrentThreadId()), thread(g_state->threads[id >> 2 & (kThreads - 1)])
			{
				std::uint32_t none = 0;
				entered = thread.inside.compare_exchange_strong(none, id, std::memory_order_relaxed);
			}
			~Guard()
			{
				if (entered)
					thread.inside.store(0, std::memory_order_relaxed);
			}
			Guard(const Guard&) = delete;
			Guard& operator=(const Guard&) = delete;
			explicit operator bool() const { return entered; }

			/** @brief Whether an allocation of a_size is the one to keep, and the bytes it stands for then. */
			double Take(std::uint64_t a_size)
			{
				thread.left -= static_cast<std::int64_t>(a_size);
				if (thread.left > 0)
					return 0.0;
				if (!thread.random) {
					// The thread's first: only its distance is drawn.
					thread.random = Hash(id * 0x9e3779b97f4a7c15ull) | 1;
					thread.left = Distance();
					return 0.0;
				}
				thread.left = Distance();
				return static_cast<double>(a_size) / -std::expm1(-static_cast<double>(a_size) / kInterval);
			}

		private:
			std::int64_t Distance()
			{
				auto& x = thread.random;
				x ^= x << 13;
				x ^= x >> 7;
				x ^= x << 17;
				return static_cast<std::int64_t>(-std::log((static_cast<double>(x >> 11) + 1.0) * 0x1p-53) * kInterval);
			}

			const std::uint32_t id;
			Thread& thread;
			bool entered = false;
		};

		class Lock
		{
		public:
			explicit Lock(Shard& a_shard) :
				shard(a_shard) { ::AcquireSRWLockExclusive(&shard.lock); }
			~Lock() { ::ReleaseSRWLockExclusive(&shard.lock); }
			Lock(const Lock&) = delete;
			Lock& operator=(const Lock&) = delete;

		private:
			Shard& shard;
		};

		void Keep(std::uintptr_t a_address, std::uint64_t a_size, double a_weight, Source a_source, const void* a_caller)
		{
			std::array<void*, kFrames + 8> frames{};
			const auto count = ::RtlCaptureStackBackTrace(0, static_cast<DWORD>(frames.size()), frames.data(), nullptr);
			// The hook's own frames go: the caller is the first one that counts.
			const auto* const caller = std::find(frames.data(), frames.data() + count, a_caller);
			const auto skipped = caller == frames.data() + count ? 0 : caller - frames.data();
			const auto hash = Hash(a_address);
			auto& state = *g_state;
			auto& shard = state.shards[hash % kShards];
			Lock lock(shard);
			auto index = shard.free;
			if (index)
				shard.free = state.samples[index].next;
			else if (shard.unused < shard.end)
				index = shard.unused++;
			else {
				state.dropped.fetch_add(1, std::memory_order_relaxed);
				return;
			}
			auto& sample = state.samples[index];
			sample.address = a_address;
			sample.size = a_size;
			sample.weight = a_weight;
			sample.source = a_source;
			sample.frames = static_cast<std::uint32_t>(std::min<std::size_t>(count - skipped, kFrames));
			for (std::uint32_t i = 0; i < sample.frames; ++i)
				sample.stack[i] = reinterpret_cast<std::uintptr_t>(frames[skipped + i]);
			auto& bucket = state.buckets[hash % kBuckets];
			sample.next = bucket;
			bucket = index;
			state.filter[hash >> 20 & (kFilter - 1)].fetch_add(1, std::memory_order_relaxed);
		}

		/** @brief Before the memory is let go of, since another thread may get the address right after. */
		void Forget(std::uintptr_t a_address)
		{
			const auto hash = Hash(a_address);
			auto& state = *g_state;
			auto& filter = state.filter[hash >> 20 & (kFilter - 1)];
			if (!filter.load(std::memory_order_relaxed))
				return;
			auto& shard = state.shards[hash % kShards];
			Lock lock(shard);
			for (auto* link = &state.buckets[hash % kBuckets]; *link; link = &state.samples[*link].next)
				if (const auto index = *link; state.samples[index].address == a_address) {
					*link = state.samples[index].next;
					state.samples[index].address = 0;
					state.samples[index].next = shard.free;
					shard.free = index;
					filter.fetch_sub(1, std::memory_order_relaxed);
					return;
				}
		}

		/**
		 * @brief One allocation through a_allocate. What the allocator asks another one for meanwhile is part of it, so it is not kept again: a
		 * heap's segments, TBB's regions.
		 */
		template <class F>
		void* Allocate(std::uint64_t a_size, Source a_source, const void* a_caller, F&& a_allocate)
		{
			Guard guard;
			void* const address = a_allocate();
			if (guard && address && a_size)
				if (const auto weight = guard.Take(a_size); weight > 0.0)
					Keep(reinterpret_cast<std::uintptr_t>(address), a_size, weight, a_source, a_caller);
			return address;
		}

		void* (*g_heapAllocate)(void*, ULONG, SIZE_T) = nullptr;
		void* (*g_heapReallocate)(void*, ULONG, void*, SIZE_T) = nullptr;
		std::uintptr_t (*g_heapFree)(void*, ULONG, void*) = nullptr;
		LONG (*g_reserve)(HANDLE, void**, ULONG_PTR, SIZE_T*, ULONG, ULONG) = nullptr;
		LONG (*g_release)(HANDLE, void**, SIZE_T*, ULONG) = nullptr;
		void* (*g_gameAllocate)(RE::MemoryManager*, std::size_t, std::int32_t, bool) = nullptr;
		void* (*g_gameReallocate)(RE::MemoryManager*, void*, std::size_t, std::int32_t, bool) = nullptr;
		void (*g_gameFree)(RE::MemoryManager*, void*, bool) = nullptr;

		void* HeapAllocate(void* a_heap, ULONG a_flags, SIZE_T a_size)
		{
			return Allocate(a_size, kWindowsHeap, _ReturnAddress(), [&] { return g_heapAllocate(a_heap, a_flags, a_size); });
		}
		void* HeapReallocate(void* a_heap, ULONG a_flags, void* a_address, SIZE_T a_size)
		{
			if (a_address)
				Forget(reinterpret_cast<std::uintptr_t>(a_address));
			return Allocate(a_size, kWindowsHeap, _ReturnAddress(), [&] { return g_heapReallocate(a_heap, a_flags, a_address, a_size); });
		}
		std::uintptr_t HeapFree(void* a_heap, ULONG a_flags, void* a_address)
		{
			if (a_address)
				Forget(reinterpret_cast<std::uintptr_t>(a_address));
			return g_heapFree(a_heap, a_flags, a_address);
		}

		LONG Reserve(HANDLE a_process, void** a_base, ULONG_PTR a_zeroBits, SIZE_T* a_size, ULONG a_type, ULONG a_protect)
		{
			const auto result = g_reserve(a_process, a_base, a_zeroBits, a_size, a_type, a_protect);
			// Every large one is kept, whole. Its committed part is asked for when the profile is written.
			if (result >= 0 && a_type & MEM_RESERVE && a_process == ::GetCurrentProcess() && *a_size >= kSmallestRegion)
				if (Guard guard; guard)
					Keep(reinterpret_cast<std::uintptr_t>(*a_base), *a_size, static_cast<double>(*a_size), kRegion, _ReturnAddress());
			return result;
		}
		LONG Release(HANDLE a_process, void** a_base, SIZE_T* a_size, ULONG a_type)
		{
			// The address is the reservation's own unless only a part goes.
			if (a_type & MEM_RELEASE && a_process == ::GetCurrentProcess() && a_base)
				Forget(reinterpret_cast<std::uintptr_t>(*a_base));
			return g_release(a_process, a_base, a_size, a_type);
		}

		void* GameAllocate(RE::MemoryManager* a_manager, std::size_t a_size, std::int32_t a_alignment, bool a_aligned)
		{
			return Allocate(a_size, kGameHeap, _ReturnAddress(), [&] { return g_gameAllocate(a_manager, a_size, a_alignment, a_aligned); });
		}
		void* GameReallocate(RE::MemoryManager* a_manager, void* a_address, std::size_t a_size, std::int32_t a_alignment, bool a_aligned)
		{
			if (a_address)
				Forget(reinterpret_cast<std::uintptr_t>(a_address));
			return Allocate(a_size, kGameHeap, _ReturnAddress(), [&] { return g_gameReallocate(a_manager, a_address, a_size, a_alignment, a_aligned); });
		}
		void GameFree(RE::MemoryManager* a_manager, void* a_address, bool a_aligned)
		{
			if (a_address)
				Forget(reinterpret_cast<std::uintptr_t>(a_address));
			g_gameFree(a_manager, a_address, a_aligned);
		}

		template <class F>
		bool Attach(F& a_original, void* a_target, F a_hook, const char* a_name)
		{
			a_original = reinterpret_cast<F>(a_target);
			const auto result = a_target ? stl::detour_attach(reinterpret_cast<PVOID*>(&a_original), reinterpret_cast<PVOID>(a_hook)) : ERROR_PROC_NOT_FOUND;
			if (result != NO_ERROR)
				logger::error("[Memory] the profile could not hook {} ({}): its memory is left out", a_name, result);
			return result == NO_ERROR;
		}

		/** @brief Modules that allocate for others: who called them is asked instead. */
		bool AllocatesForOthers(std::string_view a_module)
		{
			static constexpr std::string_view kNames[] = { "ntdll.dll", "kernelbase.dll", "kernel32.dll", "ucrtbase.dll", "vcruntime140.dll", "vcruntime140_1.dll", "msvcp140.dll",
				"msvcrt.dll", "msvcr110.dll", "msvcp110.dll", "msvcr120.dll", "msvcp120.dll", "combase.dll", "enginefixes.dll" };
			return std::ranges::any_of(kNames, [&](std::string_view a_name) {
				return std::ranges::equal(a_name, a_module, [](char a_left, char a_right) { return a_left == std::tolower(static_cast<unsigned char>(a_right)); });
			});
		}

		/** @brief Frames as text, each module asked for once. */
		class Names
		{
		public:
			const std::string& Module(std::uintptr_t a_frame) { return Find(a_frame).first; }
			std::string Frame(std::uintptr_t a_frame)
			{
				const auto& [name, base] = Find(a_frame);
				return base ? fmt::format("{}+{:#x}", name, a_frame - base) : fmt::format("{:#x}", a_frame);
			}

		private:
			const std::pair<std::string, std::uintptr_t>& Find(std::uintptr_t a_frame)
			{
				const auto module = Util::ModuleAt(a_frame);
				const auto [it, added] = modules.try_emplace(module);
				if (added)
					it->second = { module ? Util::ModuleFileName(module) : "(no module)", reinterpret_cast<std::uintptr_t>(module) };
				return it->second;
			}
			std::unordered_map<HMODULE, std::pair<std::string, std::uintptr_t>> modules;
		};

		std::uint64_t Committed(std::uintptr_t a_base)
		{
			std::uint64_t committed = 0;
			MEMORY_BASIC_INFORMATION region{};
			for (auto at = a_base; ::VirtualQuery(reinterpret_cast<const void*>(at), &region, sizeof(region)) == sizeof(region) && reinterpret_cast<std::uintptr_t>(region.AllocationBase) == a_base;
				at = reinterpret_cast<std::uintptr_t>(region.BaseAddress) + region.RegionSize)
				committed += region.State == MEM_COMMIT ? region.RegionSize : 0;
			return committed;
		}

		std::vector<Sample> Live()
		{
			auto& state = *g_state;
			std::vector<Sample> live;
			live.reserve(kSamples);  // taken before the locks: an allocation here would ask for one
			for (std::uint32_t shard = 0; shard < kShards; ++shard) {
				Lock lock(state.shards[shard]);
				const auto first = std::max(1u, shard * (kSamples / kShards));
				for (auto i = first; i < state.shards[shard].unused; ++i)
					if (state.samples[i].address)
						live.push_back(state.samples[i]);
			}
			return live;
		}
	}

	void Install()
	{
		if (!Switches::On("CS_MEMORY_PROFILE"))
			return;
		auto* const state = static_cast<State*>(::VirtualAlloc(nullptr, sizeof(State), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
		if (!state)
			return;
		// The block is zero, which is every part's start but this.
		for (std::uint32_t i = 0; i < kShards; ++i) {
			state->shards[i].unused = std::max(1u, i * (kSamples / kShards));
			state->shards[i].end = (i + 1) * (kSamples / kShards);
		}
		g_state = state;
		const auto ntdll = ::GetModuleHandleW(L"ntdll.dll");
		const auto address = [&](const char* a_name) { return reinterpret_cast<void*>(::GetProcAddress(ntdll, a_name)); };
		// The frees first, so that nothing is kept that could then go unseen.
		Attach(g_heapFree, address("RtlFreeHeap"), &HeapFree, "RtlFreeHeap");
		Attach(g_heapReallocate, address("RtlReAllocateHeap"), &HeapReallocate, "RtlReAllocateHeap");
		Attach(g_heapAllocate, address("RtlAllocateHeap"), &HeapAllocate, "RtlAllocateHeap");
		Attach(g_release, address("NtFreeVirtualMemory"), &Release, "NtFreeVirtualMemory");
		Attach(g_reserve, address("NtAllocateVirtualMemory"), &Reserve, "NtAllocateVirtualMemory");
		logger::warn("[Memory] CS_MEMORY_PROFILE: allocations are sampled with their call stacks, so the game is slower");
	}

	void InstallGame()
	{
		if (!g_state)
			return;
		Attach(g_gameFree, reinterpret_cast<void*>(REL::RelocationID(66861, 68117).address()), &GameFree, "MemoryManager::Deallocate");
		Attach(g_gameReallocate, reinterpret_cast<void*>(REL::RelocationID(66860, 68116).address()), &GameReallocate, "MemoryManager::Reallocate");
		Attach(g_gameAllocate, reinterpret_cast<void*>(REL::RelocationID(66859, 68115).address()), &GameAllocate, "MemoryManager::Allocate");
	}

	bool On() { return g_state != nullptr; }

	std::string RegionStack(std::uintptr_t a_base)
	{
		if (!g_state)
			return {};
		const auto hash = Hash(a_base);
		auto& state = *g_state;
		Sample found;
		{
			Lock lock(state.shards[hash % kShards]);
			for (auto index = state.buckets[hash % kBuckets]; index; index = state.samples[index].next)
				if (state.samples[index].address == a_base)
					found = state.samples[index];
		}
		std::string text;
		Names names;
		for (std::uint32_t i = 0; i < found.frames; ++i)
			text += (i ? ";" : "") + names.Frame(found.stack[i]);
		return text;
	}

	std::string Tsv()
	{
		if (!g_state)
			return {};
		struct Group
		{
			double bytes = 0.0;
			std::uint64_t samples = 0;
		};
		struct Stack
		{
			Group group;
			Source source{};
			std::string owner;
			std::uint32_t frames = 0;
			std::array<std::uintptr_t, kFrames> stack{};
		};
		Names names;
		std::map<std::pair<std::string, Source>, Group> owners;
		std::unordered_map<std::uint64_t, Stack> stacks;
		for (auto& sample : Live()) {
			const auto bytes = sample.source == kRegion ? static_cast<double>(Committed(sample.address)) : sample.weight;
			std::uint64_t key = sample.source;
			for (std::uint32_t i = 0; i < sample.frames; ++i)
				key = Hash(static_cast<std::uintptr_t>((key ^ sample.stack[i]) * 0x9e3779b97f4a7c15ull)) + i;
			auto& stack = stacks[key];
			if (stack.owner.empty()) {
				stack.source = sample.source;
				stack.frames = sample.frames;
				stack.stack = sample.stack;
				stack.owner = "(unknown)";
				for (std::uint32_t i = 0; i < sample.frames; ++i)
					if (const auto& module = names.Module(sample.stack[i]); !AllocatesForOthers(module)) {
						stack.owner = module;
						break;
					}
			}
			stack.group.bytes += bytes;
			++stack.group.samples;
			auto& owner = owners[{ stack.owner, sample.source }];
			owner.bytes += bytes;
			++owner.samples;
		}
		std::string out = fmt::format("# bytes are estimates from {} samples kept, one in about {} KB; {} had no room\nkind\tsource\tbytes\tsamples\towner\tstack\n", [&] {
				std::uint64_t count = 0;
				for (const auto& [key, group] : owners)
					count += group.samples;
				return count; }(), static_cast<int>(kInterval / 1024.0), g_state->dropped.load(std::memory_order_relaxed));
		std::vector<std::pair<std::pair<std::string, Source>, Group>> rows(owners.begin(), owners.end());
		std::ranges::sort(rows, std::greater{}, [](const auto& a_row) { return a_row.second.bytes; });
		for (const auto& [key, group] : rows)
			out += fmt::format("module\t{}\t{:.0f}\t{}\t{}\t\n", kSourceNames[key.second], group.bytes, group.samples, key.first);
		std::vector<const Stack*> largest;
		for (const auto& [key, stack] : stacks)
			largest.push_back(&stack);
		std::ranges::sort(largest, std::greater{}, [](const Stack* a_stack) { return a_stack->group.bytes; });
		for (const auto* stack : largest) {
			out += fmt::format("stack\t{}\t{:.0f}\t{}\t{}\t", kSourceNames[stack->source], stack->group.bytes, stack->group.samples, stack->owner);
			for (std::uint32_t i = 0; i < stack->frames; ++i)
				out += (i ? ";" : "") + names.Frame(stack->stack[i]);
			out += '\n';
		}
		return out;
	}
}
