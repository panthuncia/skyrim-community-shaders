#include "IOThreadLimitFix.h"

#include "EnginePorts/CodeCheck.h"
#include "Testing/Testing.h"
#include "Utils/VersionedRelocation.h"

#include <thread>

namespace
{
	// Far above the threads of a game with several plugins' pools. The engine walks the slots only when it frees finished entries.
	constexpr std::uint32_t kThreads = 256;

	// A key no task has. The engine takes the bucket from bits 16 to 23 (the priority) and the top byte (the kind) without a check, so
	// both are zero here.
	constexpr std::int64_t kNoTask = 0x00FFFFFFFF00FFFF;

	/** @brief The IOManager's BSTaskManager constructor: a slot for each of the I/O threads and for a_otherThreads more. */
	struct MakeTaskManager
	{
		static void* thunk(void* a_manager, std::uint32_t a_otherThreads, std::uint32_t a_ioThreads, std::uint32_t a_buckets)
		{
			return func(a_manager, (std::max)(a_otherThreads, kThreads), a_ioThreads, a_buckets);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	/** @brief The constructor of the queue of finished tasks, one queue for each priority. */
	struct MakeFinishedQueue
	{
		static void* thunk(void* a_queue, std::uint32_t a_priorities, std::uint32_t a_threads, std::uint32_t a_freeAt)
		{
			return func(a_queue, a_priorities, (std::max)(a_threads, kThreads), a_freeAt);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	bool CallsEngineOrHook(std::uintptr_t a_site, std::uintptr_t a_engine)
	{
		const auto target = Util::VersionedRelocation::GetCallTarget(a_site);
		return target == a_engine || (target && RenderGraph::Engine::CodeCheck::IsHook(target));
	}
}

void IOThreadLimitFix::Install()
{
	const auto constructor = REL::RelocationID(73967, 75703).address();
	const auto managerSite = constructor + 0x28;
	const auto queueSite = constructor + 0xD9;
	if (!CallsEngineOrHook(managerSite, REL::RelocationID(73893, 75630).address()) || !CallsEngineOrHook(queueSite, REL::RelocationID(12978, 13132).address())) {
		logger::warn("[Engine Fixes] {} not applied: unexpected code in the IOManager's constructor (another mod or an unverified runtime)", GetName());
		return;
	}
	stl::write_thunk_call<MakeTaskManager>(managerSite);
	stl::write_thunk_call<MakeFinishedQueue>(queueSite);
	::Testing::RegisterExitReport([] {
		if (const auto* manager = RE::IOManager::GetSingleton())
			logger::info("[Engine Fixes] threads that queued file loads: {} of {} slots", +manager->interfaces->numInterfaces, manager->interfaces->maxInterfaces);
	});
}

bool IOThreadLimitFix::TakeSlots(std::uint32_t a_threads)
{
	auto* manager = RE::IOManager::GetSingleton();
	if (!manager)
		return false;
	const auto& table = *manager->interfaces;
	const std::uint32_t before = table.numInterfaces;
	// The game's own threads may take some meanwhile.
	constexpr std::uint32_t kSpare = 32;
	const bool enough = before + a_threads + kSpare <= table.maxInterfaces;
	if (enough) {
		std::vector<std::jthread> threads;
		for (std::uint32_t i = 0; i < a_threads; ++i)
			threads.emplace_back([manager] {
				RE::NiPointer<RE::BSTask> task;
				manager->GetAt(kNoTask, task);
			});
	}
	logger::info("[TEST] io-threads: {} threads {}, slots taken {} -> {} of {}", a_threads, enough ? "ran" : "did not run", before, +table.numInterfaces,
		table.maxInterfaces);
	return enough;
}
