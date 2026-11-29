#include "Scheduling/EngineJobs.h"

#include "RenderGraph/Fatal.h"
#include "Testing/Testing.h"

// Addresses and layouts: docs/development/plans/sched-p3.md (Ghidra, AE 1.6.1170 and SE 1.5.97).

namespace Scheduling::EngineJobs
{
	namespace
	{
		using List = RE::BSJobs::JobListLocal;

		// RunJobsInternal's result bits (RJI, SE 68010 / AE 69378).
		constexpr std::uint32_t kDone = 0x2;          // reached the end marker or ran the last job
		constexpr std::uint32_t kStalled = 0x4;       // stopped at a sync point whose signal count was not zero
		constexpr std::uint32_t kWakeStalled = 0x10;  // passed a sync point other workers stalled at: they are pushed again
		constexpr std::uint32_t kStale = 0x20;        // the worker's list state is of an older version: nothing ran
		// The list's flags (+0xD0): the end marker is in the job array.
		constexpr std::uint32_t kEndMarker = 0x8;
		constexpr std::int64_t kNoRound = INT64_MIN;

		// A list's raw fields (CommonLib's BSJobs::JobListLocal).
		std::int64_t Load64(const List& a_list, std::size_t a_offset)
		{
			auto* field = reinterpret_cast<std::int64_t*>(reinterpret_cast<std::uintptr_t>(&a_list) + a_offset);
			return std::atomic_ref(*field).load();
		}
		std::int64_t CurrentJob(const List& a_list) { return Load64(a_list, offsetof(List, currentJob)); }
		std::int32_t Version(const List& a_list) { return static_cast<std::int32_t>(Load64(a_list, offsetof(List, version))); }
		// A worker's list state (ThreadJobListState): the version it runs at +0x8, the entry it runs at +0x10.
		std::int32_t StateVersion(const void* a_state) { return *reinterpret_cast<const std::int32_t*>(reinterpret_cast<std::uintptr_t>(a_state) + 0x8); }
		std::uint32_t StateEntry(const void* a_state) { return *reinterpret_cast<const std::uint32_t*>(reinterpret_cast<std::uintptr_t>(a_state) + 0x10); }

		/** @brief One job list's counts and its open round. */
		struct Slot
		{
			std::atomic<const List*> list{ nullptr };
			char name[48]{};
			// The open round, from Begin to the Clear that ends it. Written by the thread that begins or closes it; the version is
			// stored last.
			std::uint32_t expected = 0;  // entries before the end marker
			std::uint64_t ranAtOpen = 0;
			std::uint64_t signOffsAtOpen = 0;
			std::atomic<std::int64_t> version{ kNoRound };
			// Any thread.
			std::atomic<std::uint64_t> ran{ 0 };      // entries run: jobs and markers
			std::atomic<std::uint64_t> markers{ 0 };  // signal and sync markers among them
			std::atomic<std::uint64_t> signOffs{ 0 };
			std::atomic<std::uint64_t> stale{ 0 };
			std::atomic<std::uint64_t> stalls{ 0 };
			std::atomic<std::uint64_t> stallWakes{ 0 };
			std::atomic<std::int64_t> inside{ 0 };  // workers in RunJobsInternal at the round's version
			// Begin's thread.
			std::uint64_t rounds = 0;
			std::uint64_t dispatched = 0;
			std::uint64_t inlined = 0;
			std::uint64_t wakes = 0;
			std::uint32_t maxEntries = 0;
		};

		constexpr std::size_t kSlots = 4096;  // Hash's 12 bits
		std::array<Slot, kSlots> g_slots;
		std::atomic<std::uint32_t> g_lists{ 0 };

		/** @brief A stall probe thunk and its calls, against the jobs the hook saw run through it. */
		struct Watched
		{
			std::uintptr_t thunk = 0;
			const std::atomic<std::uint64_t>* calls = nullptr;
			const char* name = nullptr;
			std::atomic<std::uint64_t> seen{ 0 };
		};
		std::array<Watched, 64> g_watched;
		std::atomic<std::uint32_t> g_watchedCount{ 0 };
		std::uint64_t g_frameChecks = 0;
		std::uint64_t g_frameChecksSkipped = 0;
		// RunJobsInternal calls by call site: Submit's inline run, the worker loop, SE's JobThread::ThreadProc.
		enum Site : std::uint32_t
		{
			kInline,
			kWorkerLoop,
			kThreadProc,
			kSites
		};
		std::array<std::atomic<std::uint64_t>, kSites> g_siteCalls{};

		// The signal and sync markers' data pointers, the engine's functions the hooks call on.
		std::uintptr_t g_signal = 0;
		std::uintptr_t g_sync = 0;
		using SubmitFn = void (*)(List*, List*, std::uintptr_t);
		using RunFn = std::uint32_t (*)(List*, std::uintptr_t, void*, std::uintptr_t);
		using ListFn = void (*)(List*);
		SubmitFn g_submit = nullptr;
		RunFn g_run = nullptr;
		ListFn g_notify = nullptr;
		ListFn g_clear = nullptr;
		bool g_installed = false;

		// Per thread: the RunJobsInternal calls it is in, and the entries the innermost one ran.
		thread_local std::uint32_t t_depth = 0;
		thread_local std::uint64_t t_ran = 0;

		[[noreturn]] void Fail(std::string_view a_why) { RenderGraph::Fatal("engine jobs", a_why); }

		// Fibonacci hashing: the product's top 12 bits.
		std::size_t Hash(const List* a_list) { return static_cast<std::size_t>((reinterpret_cast<std::uintptr_t>(a_list) * 0x9E3779B97F4A7C15ull) >> 52); }

		Slot* Find(const List* a_list)
		{
			for (std::size_t i = Hash(a_list), n = 0; n < kSlots; ++n, i = (i + 1) & (kSlots - 1)) {
				const auto* key = g_slots[i].list.load();
				if (key == a_list)
					return &g_slots[i];
				if (!key)
					return nullptr;
			}
			return nullptr;
		}

		const char* NameOf(const List& a_list)
		{
			const auto* name = reinterpret_cast<const RE::BSFixedString*>(reinterpret_cast<std::uintptr_t>(&a_list) + offsetof(List, name));
			return name->empty() ? "(unnamed)" : name->c_str();
		}

		Slot& Insert(const List* a_list)
		{
			for (std::size_t i = Hash(a_list), n = 0; n < kSlots; ++n, i = (i + 1) & (kSlots - 1)) {
				auto& slot = g_slots[i];
				const List* key = nullptr;
				if (slot.list.compare_exchange_strong(key, a_list)) {
					std::snprintf(slot.name, sizeof(slot.name), "%s", NameOf(*a_list));
					++g_lists;
					return slot;
				}
				if (key == a_list)
					return slot;
			}
			Fail(fmt::format("more than {} job lists began; the count table is full", kSlots));
		}

		enum class Closer
		{
			Wait,   // Wait's Clear: the list is done and every worker signed off
			Clear,  // CallClear on a list that was not waited for
			Begin   // the next Begin on a list that was neither waited for nor cleared
		};

		const char* CloserName(Closer a_closer)
		{
			switch (a_closer) {
			case Closer::Wait:
				return "its wait";
			case Closer::Clear:
				return "its clear";
			default:
				return "its next Begin";
			}
		}

		/** @brief Checks the open round of a_slot against the engine's bookkeeping and ends it. Fatal on a mismatch. */
		void Close(Slot& a_slot, const List& a_list, Closer a_closer)
		{
			if (a_slot.version.load() == kNoRound)
				return;
			const auto ran = a_slot.ran.load() - a_slot.ranAtOpen;
			const auto claimed = CurrentJob(a_list);
			const auto entries = a_list.jobArray.size();
			std::string why;
			if (ran != a_slot.expected)
				why = fmt::format("{} entries ran, the list has {}", ran, a_slot.expected);
			else if (claimed != static_cast<std::int64_t>(a_slot.expected))
				why = fmt::format("the engine claimed {} entries, the list has {}", claimed, a_slot.expected);
			else if (a_slot.expected && entries != a_slot.expected + 1)
				why = fmt::format("the list has {} entries with its end marker, {} were expected", entries, a_slot.expected + 1);
			else {
				const auto& signals = a_list.signalJobCountArray;
				for (std::uint32_t i = 0; i < signals.size() && why.empty(); ++i) {
					auto* count = reinterpret_cast<std::int64_t*>(const_cast<RE::BSTAtomicValue<std::int64_t>*>(&signals[i]));
					if (const auto left = std::atomic_ref(*count).load())
						why = fmt::format("signal {} of {} still counts {} jobs", i, signals.size(), left);
				}
			}
			if (why.empty() && a_closer == Closer::Wait) {
				// Wait saw the engine's sign-up count at zero. Workers with an older ring descriptor may sign up after that; they
				// see the new version and run nothing, so only the workers at the round's version are counted here.
				const auto signOffs = a_slot.signOffs.load() - a_slot.signOffsAtOpen;
				if (const auto inside = a_slot.inside.load())
					why = fmt::format("{} workers are still in RunJobsInternal", inside);
				else if (a_slot.expected && !signOffs)
					why = "no worker signed off";
			}
			if (!why.empty())
				Fail(fmt::format("list '{}' (round {}, version {}) at {}: {}", a_slot.name, a_slot.rounds, a_slot.version.load(), CloserName(a_closer), why));
			a_slot.version.store(kNoRound);
		}

		/** @brief Begin's tail jumps to Submit: closes a round left open, opens one and submits. Begin's thread. */
		void Begin(List* a_list, List* a_waitFor, std::uintptr_t a_force)
		{
			auto& slot = Insert(a_list);
			Close(slot, *a_list, Closer::Begin);
			const auto entries = a_list->jobArray.size();
			slot.expected = entries - ((entries && (a_list->flags & kEndMarker)) ? 1 : 0);
			slot.maxEntries = std::max(slot.maxEntries, slot.expected);
			slot.ranAtOpen = slot.ran.load();
			slot.signOffsAtOpen = slot.signOffs.load();
			++slot.rounds;
			slot.version.store(Version(*a_list));
			g_submit(a_list, a_waitFor, a_force);
		}

		/** @brief The dispatch point (Submit's call to NotifyJobThreadForBegin): counts the list's wakes and passes it on. */
		void Dispatch(List* a_list)
		{
			auto* slot = Find(a_list);
			if (!slot || slot->version.load() != Version(*a_list))
				Fail(fmt::format("list '{}' was dispatched outside a counted Begin", NameOf(*a_list)));
			++slot->dispatched;
			slot->wakes += a_list->usedThreads;
			g_notify(a_list);
		}

		/** @brief Every RunJobsInternal call: one sign-up and its sign-off. */
		std::uint32_t RunJobs(List* a_list, std::uintptr_t a_thread, void* a_state, std::uintptr_t a_limit)
		{
			auto* slot = Find(a_list);
			if (!slot)
				Fail(fmt::format("list '{}' ran before any counted Begin", NameOf(*a_list)));
			// RunJobsInternal's own first check: a state of an older version runs nothing.
			const bool current = StateVersion(a_state) == Version(*a_list);
			if (current)
				++slot->inside;
			const auto outer = t_ran;
			t_ran = 0;
			++t_depth;
			const auto status = g_run(a_list, a_thread, a_state, a_limit);
			--t_depth;
			const auto ran = t_ran;
			t_ran = outer;
			if (status & kStale) {
				if (ran)
					Fail(fmt::format("list '{}': a stale worker state ran {} entries", slot->name, ran));
				++slot->stale;
			} else {
				if (!current)
					Fail(fmt::format("list '{}': a worker ran at version {}, the list was at a newer one", slot->name, StateVersion(a_state)));
				if (status & kStalled)
					++slot->stalls;
				if (status & kWakeStalled)
					++slot->stallWakes;
				++slot->signOffs;
			}
			if (current)
				--slot->inside;
			return status;
		}

		/** @brief Submit's inline run (a list asking for no workers, or forced): the Begin thread runs it alone. */
		std::uint32_t RunInline(List* a_list, std::uintptr_t a_thread, void* a_state, std::uintptr_t a_limit)
		{
			if (auto* slot = Find(a_list))
				++slot->inlined;
			++g_siteCalls[kInline];
			return RunJobs(a_list, a_thread, a_state, a_limit);
		}

		/** @brief The worker loop's RunJobsInternal call: every JobThread on AE, only Wait's helping on SE. */
		std::uint32_t RunFromWorkerLoop(List* a_list, std::uintptr_t a_thread, void* a_state, std::uintptr_t a_limit)
		{
			++g_siteCalls[kWorkerLoop];
			return RunJobs(a_list, a_thread, a_state, a_limit);
		}

		/** @brief SE's JobThread::ThreadProc, which inlines the worker loop and calls RunJobsInternal itself. */
		std::uint32_t RunFromThreadProc(List* a_list, std::uintptr_t a_thread, void* a_state, std::uintptr_t a_limit)
		{
			++g_siteCalls[kThreadProc];
			return RunJobs(a_list, a_thread, a_state, a_limit);
		}

		/** @brief Called by the job stub after each entry RunJobsInternal ran. Any thread. */
		void OnEntry(const List* a_list, const void* a_state)
		{
			if (!t_depth)
				Fail(fmt::format("list '{}': an entry ran outside a counted RunJobsInternal call", NameOf(*a_list)));
			auto* slot = Find(a_list);
			if (!slot)
				Fail(fmt::format("list '{}': an entry ran before any counted Begin", NameOf(*a_list)));
			const auto round = slot->version.load();
			if (round == kNoRound || static_cast<std::int32_t>(round) != StateVersion(a_state))
				Fail(fmt::format("list '{}': an entry ran at version {} outside its round ({})", slot->name, StateVersion(a_state), round == kNoRound ? "none open" : fmt::format("open at {}", round)));
			const auto& entry = a_list->jobArray[StateEntry(a_state)];
			const auto data = reinterpret_cast<std::uintptr_t>(entry.data);
			if (data == g_signal || data == g_sync)
				++slot->markers;
			++slot->ran;
			++t_ran;
			if (const auto watched = g_watchedCount.load(std::memory_order_acquire)) {
				const auto fn = reinterpret_cast<std::uintptr_t>(entry.func);
				for (std::uint32_t i = 0; i < watched; ++i)
					if (g_watched[i].thunk == fn) {
						++g_watched[i].seen;
						break;
					}
			}
		}

		/** @brief Wait's call to Clear: the list is done and signed off. */
		void ClearAfterWait(List* a_list)
		{
			if (auto* slot = Find(a_list))
				Close(*slot, *a_list, Closer::Wait);
			g_clear(a_list);
		}

		/** @brief JobList::CallClear's body: clears a list without waiting for it. */
		void CallClear(RE::BSJobs::JobList* a_list)
		{
			auto* list = a_list->jobList;
			if (!list)
				return;
			if (auto* slot = Find(list))
				Close(*slot, *list, Closer::Clear);
			g_clear(list);
		}

		void Report()
		{
			if (!g_installed)
				return;
			std::vector<const Slot*> used;
			for (const auto& slot : g_slots)
				if (slot.list.load() && slot.rounds)
					used.push_back(&slot);
			std::ranges::sort(used, [](const Slot* a, const Slot* b) { return a->ran.load() > b->ran.load(); });
			std::uint64_t ran = 0, markers = 0, signOffs = 0, rounds = 0, stale = 0;
			nlohmann::json lists = nlohmann::json::array();
			for (const auto* slot : used) {
				const auto slotRan = slot->ran.load(), slotMarkers = slot->markers.load(), slotSignOffs = slot->signOffs.load();
				ran += slotRan;
				markers += slotMarkers;
				signOffs += slotSignOffs;
				rounds += slot->rounds;
				stale += slot->stale.load();
				logger::info("[EngineJobs] list '{}': {} rounds ({} dispatched with {} wakes, {} inline), {} jobs and {} markers, {} sign-offs, {} stalls, {} stall wakes, {} stale, up to {} entries",
					slot->name, slot->rounds, slot->dispatched, slot->wakes, slot->inlined, slotRan - slotMarkers, slotMarkers, slotSignOffs, slot->stalls.load(), slot->stallWakes.load(),
					slot->stale.load(), slot->maxEntries);
				lists.push_back({ { "name", slot->name }, { "rounds", slot->rounds }, { "dispatched", slot->dispatched }, { "wakes", slot->wakes }, { "inline", slot->inlined },
					{ "jobs", slotRan - slotMarkers }, { "markers", slotMarkers }, { "sign_offs", slotSignOffs }, { "stalls", slot->stalls.load() },
					{ "stall_wakes", slot->stallWakes.load() }, { "stale", slot->stale.load() } });
			}
			// The line cs-test reads.
			logger::info("[EngineJobs] {} lists, {} rounds, {} jobs and {} markers, {} sign-offs, {} stale; every round matched the engine's bookkeeping; frame-job checks {} ({} skipped while the serving thread ran)",
				used.size(), rounds, ran - markers, markers, signOffs, stale, g_frameChecks, g_frameChecksSkipped);
			logger::info("[EngineJobs] RunJobsInternal calls by site: Submit inline {}, worker loop {}, JobThread::ThreadProc {}", g_siteCalls[kInline].load(),
				g_siteCalls[kWorkerLoop].load(), g_siteCalls[kThreadProc].load());
			::Testing::SetReport("engine_jobs", { { "lists", std::move(lists) }, { "rounds", rounds }, { "jobs", ran - markers }, { "markers", markers }, { "sign_offs", signOffs },
													{ "stale", stale }, { "frame_checks", g_frameChecks } });
		}

		/** @brief Fatal unless a_site is a call or jump (a_opcode) to a_target. */
		void RequireBranch(std::string_view a_what, std::uintptr_t a_site, std::uint8_t a_opcode, std::uintptr_t a_target)
		{
			const auto* bytes = reinterpret_cast<const std::uint8_t*>(a_site);
			const auto base = REL::Module::get().base();
			if (bytes[0] != a_opcode)
				Fail(fmt::format("{} at {:#x} is not the engine's code (byte {:#04x}, another mod patched it)", a_what, a_site - base, bytes[0]));
			const auto target = a_site + 5 + *reinterpret_cast<const std::int32_t*>(a_site + 1);
			if (target != a_target)
				Fail(fmt::format("{} at {:#x} goes to {:#x}, not the engine's {:#x} (another mod patched it)", a_what, a_site - base, target - base, a_target - base));
		}

		/** @brief Fatal unless a_site holds a_bytes. */
		void RequireBytes(std::string_view a_what, std::uintptr_t a_site, std::span<const std::uint8_t> a_bytes)
		{
			if (std::memcmp(reinterpret_cast<const void*>(a_site), a_bytes.data(), a_bytes.size()) != 0)
				Fail(fmt::format("{} at {:#x} is not the engine's code (another mod patched it)", a_what, a_site - REL::Module::get().base()));
		}

		/**
		* @brief Writes the job stub: RunJobsInternal's job call (mov edx,[rbx+0x10]; mov rax,[rdi]; add rdx,rdx; mov rcx,[rax+rdx*8+8];
		* call [rax+rdx*8]), then OnEntry(list in rdi, state in rbx). It has unwind data, so stack walks pass through it.
		*/
		std::uintptr_t PlaceJobStub(SKSE::Trampoline& a_trampoline)
		{
			std::vector<std::uint8_t> code = {
				0x48, 0x83, 0xEC, 0x28,        // sub rsp, 0x28
				0x8B, 0x53, 0x10,              // mov edx, [rbx+0x10]
				0x48, 0x8B, 0x07,              // mov rax, [rdi]
				0x48, 0x03, 0xD2,              // add rdx, rdx
				0x48, 0x8B, 0x4C, 0xD0, 0x08,  // mov rcx, [rax+rdx*8+8]
				0xFF, 0x14, 0xD0,              // call [rax+rdx*8]
				0x48, 0x89, 0xF9,              // mov rcx, rdi
				0x48, 0x89, 0xDA,              // mov rdx, rbx
				0x48, 0xB8                     // mov rax, imm64
			};
			const auto onEntry = reinterpret_cast<std::uintptr_t>(&OnEntry);
			for (int i = 0; i < 8; ++i)
				code.push_back(static_cast<std::uint8_t>(onEntry >> (i * 8)));
			code.insert(code.end(), { 0xFF, 0xD0,                // call rax
										0x48, 0x83, 0xC4, 0x28,  // add rsp, 0x28
										0xC3 });                 // ret
			while (code.size() % 4)
				code.push_back(0xCC);
			const auto codeSize = static_cast<std::uint32_t>(code.size());
			// UNWIND_INFO: version 1, a 4-byte prolog, one code: UWOP_ALLOC_SMALL of 0x28 at offset 4 (padded to two codes).
			const std::array<std::uint8_t, 8> unwind = { 0x01, 0x04, 0x01, 0x00, 0x04, 0x42, 0x00, 0x00 };
			// The unwind data must be 4-byte aligned: the block starts on 16 bytes.
			const auto raw = reinterpret_cast<std::uintptr_t>(a_trampoline.allocate(codeSize + unwind.size() + sizeof(RUNTIME_FUNCTION) + 15));
			auto* mem = reinterpret_cast<std::uint8_t*>((raw + 15) & ~std::uintptr_t(15));
			std::memcpy(mem, code.data(), codeSize);
			std::memcpy(mem + codeSize, unwind.data(), unwind.size());
			auto* function = reinterpret_cast<RUNTIME_FUNCTION*>(mem + codeSize + unwind.size());
			function->BeginAddress = 0;
			function->EndAddress = codeSize;
			function->UnwindData = codeSize;
			if (!::RtlAddFunctionTable(function, 1, reinterpret_cast<DWORD64>(mem)))
				Fail("the job stub's unwind data could not be registered");
			return reinterpret_cast<std::uintptr_t>(mem);
		}
	}

	void Install()
	{
		if (REL::Module::IsVR())
			return;
		const auto version = REL::Module::get().version();
		if (version != REL::Version(1, 6, 1170, 0) && version != REL::Version(1, 5, 97, 0)) {
			logger::info("[EngineJobs] the job sites are checked for AE 1.6.1170 and SE 1.5.97 only; this runtime is {}, so the job counts are off", version.string());
			return;
		}
		const bool se = !REL::Module::IsAE();
		static SKSE::Trampoline trampoline("CS engine jobs");
		trampoline.create(1024);

		const auto begin = REL::RelocationID(67991, 69352).address();
		const auto submit = REL::RelocationID(68008, 69376).address();
		const auto wait = REL::RelocationID(68009, 69377).address();
		const auto runJobs = REL::RelocationID(68010, 69378).address();
		const auto run = REL::RelocationID(68012, 69380).address();
		const auto notify = REL::RelocationID(68047, 69398).address();
		const auto clear = REL::RelocationID(68054, 69404).address();
		const auto callClear = REL::RelocationID(67994, 69355).address();
		g_signal = REL::RelocationID(523799, 410353).address();
		g_sync = REL::RelocationID(523800, 410354).address();

		// Check every site before writing any.
		const auto beginJumpA = begin + 0xB, beginJumpB = begin + 0x13;
		const auto submitRun = submit + REL::Relocate(0xC1, 0x1D2), submitNotify = submit + REL::Relocate(0xDF, 0x1F3);
		const auto workerRun = run + REL::Relocate(0x22C, 0x35C);
		// SE's JobThread::ThreadProc inlines the worker loop and calls RunJobsInternal itself; AE's calls the loop.
		const auto threadRun = se ? REL::ID(68058).address() + 0x313 : 0;
		const auto waitClear = wait + REL::Relocate(0xFD, 0xDF);
		const auto jobCall = runJobs + REL::Relocate(0xC0, 0xC7);
		RequireBranch("JobList::Begin's first jump to Submit", beginJumpA, 0xE9, submit);
		RequireBranch("JobList::Begin's second jump to Submit", beginJumpB, 0xE9, submit);
		RequireBranch("Submit's inline RunJobsInternal call", submitRun, 0xE8, runJobs);
		RequireBranch("Submit's NotifyJobThreadForBegin call", submitNotify, 0xE8, notify);
		RequireBranch("the worker loop's RunJobsInternal call", workerRun, 0xE8, runJobs);
		if (threadRun)
			RequireBranch("JobThread::ThreadProc's RunJobsInternal call", threadRun, 0xE8, runJobs);
		RequireBranch("Wait's Clear call", waitClear, 0xE8, clear);
		// mov rcx,[rcx]; test rcx,rcx; jnz Clear; ret
		RequireBytes("JobList::CallClear", callClear, std::array<std::uint8_t, 8>{ 0x48, 0x8B, 0x09, 0x48, 0x85, 0xC9, 0x0F, 0x85 });
		if (callClear + 12 + *reinterpret_cast<const std::int32_t*>(callClear + 8) != clear || *reinterpret_cast<const std::uint8_t*>(callClear + 12) != 0xC3)
			Fail("JobList::CallClear does not jump to Clear (another mod patched it)");
		// mov edx,[rbx+0x10]; mov rax,[rdi]; add rdx,rdx; mov rcx,[rax+rdx*8+8]; call [rax+rdx*8]
		static constexpr std::array<std::uint8_t, 17> kJobCall = { 0x8B, 0x53, 0x10, 0x48, 0x8B, 0x07, 0x48, 0x03, 0xD2, 0x48, 0x8B, 0x4C, 0xD0, 0x08, 0xFF, 0x14, 0xD0 };
		RequireBytes("RunJobsInternal's job call", jobCall, kJobCall);

		g_submit = reinterpret_cast<SubmitFn>(submit);
		g_run = reinterpret_cast<RunFn>(runJobs);
		g_notify = reinterpret_cast<ListFn>(notify);
		g_clear = reinterpret_cast<ListFn>(clear);
		std::ignore = trampoline.write_branch<5>(beginJumpA, &Begin);
		std::ignore = trampoline.write_branch<5>(beginJumpB, &Begin);
		std::ignore = trampoline.write_call<5>(submitRun, &RunInline);
		std::ignore = trampoline.write_call<5>(submitNotify, &Dispatch);
		std::ignore = trampoline.write_call<5>(workerRun, &RunFromWorkerLoop);
		if (threadRun)
			std::ignore = trampoline.write_call<5>(threadRun, &RunFromThreadProc);
		std::ignore = trampoline.write_call<5>(waitClear, &ClearAfterWait);
		// Its entry's 5 bytes end inside test rcx,rcx; the rest is never reached, so the boundary check is skipped.
		std::ignore = trampoline.write_branch<5>(callClear, &CallClear, true);
		// The job call becomes a call to the stub, padded with an 8-byte and a 4-byte NOP.
		const auto stub = PlaceJobStub(trampoline);
		std::array<std::uint8_t, 17> patch = { 0xE8, 0, 0, 0, 0, 0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x1F, 0x40, 0x00 };
		const auto rel = static_cast<std::int64_t>(stub) - static_cast<std::int64_t>(jobCall + 5);
		if (rel < INT32_MIN || rel > INT32_MAX)
			Fail("the job stub is out of a call's reach");
		const auto rel32 = static_cast<std::int32_t>(rel);
		std::memcpy(patch.data() + 1, &rel32, 4);
		REL::safe_write(jobCall, patch.data(), patch.size());

		g_installed = true;
		::Testing::RegisterExitReport(Report);
		logger::info("[EngineJobs] counting Skyrim's job lists at Begin, the dispatch, {} RunJobsInternal calls, each entry and the clears ({})", threadRun ? 3 : 2, se ? "SE" : "AE");
	}

	void LogEngineState()
	{
		if (!g_installed)
			return;
		const auto read = [](std::uintptr_t a_address) { return *reinterpret_cast<const std::uint64_t*>(a_address); };
		const auto threads = static_cast<std::uint32_t>(read(REL::RelocationID(523793, 410356).address()));
		// iMaxJobThreads:General, the Setting's value at +8.
		const auto maxThreads = static_cast<std::uint32_t>(read(REL::RelocationID(508784, 380745).address() + 8));
		const auto onCreate = read(REL::RelocationID(523797, 410357).address());
		const auto onStart = read(REL::RelocationID(523798, 410358).address());
		logger::info("[EngineJobs] {} JobThreads (iMaxJobThreads {}); JobThread callbacks: create {:#x}, start {:#x}", threads, maxThreads, onCreate, onStart);
	}

	void WatchFrameJob(std::uintptr_t a_thunk, const std::atomic<std::uint64_t>* a_calls, const char* a_name)
	{
		const auto count = g_watchedCount.load(std::memory_order_relaxed);
		if (!g_installed || count == g_watched.size())
			return;
		auto& watched = g_watched[count];
		watched.thunk = a_thunk;
		watched.calls = a_calls;
		watched.name = a_name;
		g_watchedCount.store(count + 1, std::memory_order_release);
	}

	void OnUpdateEnd()
	{
		const auto count = g_watchedCount.load(std::memory_order_acquire);
		if (!count)
			return;
		// The serving thread has joined this update's lists when it is idle; only then are both counts final.
		const auto* serving = RE::JobListManager::ServingThread::GetSingleton();
		if (!serving || serving->states[1] != RE::JobListManager::kNone || serving->bProcessing) {
			++g_frameChecksSkipped;
			return;
		}
		for (std::uint32_t i = 0; i < count; ++i) {
			const auto& watched = g_watched[i];
			const auto calls = watched.calls->load();
			const auto seen = watched.seen.load();
			if (calls != seen)
				Fail(fmt::format("the stall probe's {} ran {} times, the dispatch hook saw {}", watched.name, calls, seen));
		}
		++g_frameChecks;
	}
}
