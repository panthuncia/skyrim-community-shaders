#include "HangWatchdog.h"
#include "Utils/Format.h"
#include "Utils/MenuState.h"
#include "Utils/Modules.h"
#include "Utils/Switches.h"

#include "CrashDump.h"
#include "Diagnostics/History/MemoryHistory.h"
#include "Globals.h"
#include "RenderGraph/Native/Native.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "ShaderCache.h"
#include "Testing/Testing.h"
#include <OpenRenderGraph/Host/GraphHostClass.h>
#include <Psapi.h>
#include <rhi_interop.h>
#include <rhi_interop_vulkan.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <thread>

namespace HangWatchdog
{
	namespace
	{
		constexpr std::uint64_t kDefaultSeconds = 15;
		constexpr int kMaxReports = 3;
		constexpr std::uint64_t kMainStopMs = 5000;         // a main thread without an update for this long has its stack logged
		constexpr std::uint64_t kProbeMs = 3000;            // a stall this long has its queues described, well before the report
		constexpr std::size_t kKeptReports = 6;             // older CommunityShaders-Hang-* pairs are deleted when a new one is written
		constexpr std::uint32_t kHelperTimeoutMs = 180000;  // a dump of a large process can take a while

		/** @brief Milliseconds since Windows started, without the time it slept: a sleep of the PC is not a stall. */
		std::uint64_t Now()
		{
			ULONGLONG ticks = 0;  // of 100 ns
			::QueryUnbiasedInterruptTime(&ticks);
			return ticks / 10'000;
		}

		std::atomic<bool> started{ false };            // Start ran
		std::atomic<bool> ignored{ false };            // Ignore ran: the process is ending
		std::atomic<bool> watching{ false };           // its settings are read: the beats count
		std::atomic<int> playerWaits{ 0 };             // the live PlayerWaitScopes
		std::atomic<std::uint64_t> lastBeat{ 0 };      // Now() at the last Present; 0 before the first after Start
		std::atomic<std::uint32_t> renderThread{ 0 };  // the thread of the last Present
		std::uint64_t thresholdMs = kDefaultSeconds * 1000;
		std::atomic<std::uint64_t> lastMainUpdate{ 0 };  // Now() at the last game update; 0 before the first after Start
		// The main thread and its stack's bounds, written by it before its first beat.
		std::uint32_t mainThread = 0;
		std::uintptr_t mainStackLow = 0, mainStackHigh = 0;
		std::atomic<std::uint64_t> progressEvents{ 0 };  // loading progress: cells attached

		/** @brief Cells attaching while a load runs: progress, even when nothing presents. */
		class CellAttachSink final : public RE::BSTEventSink<RE::TESCellAttachDetachEvent>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(const RE::TESCellAttachDetachEvent*, RE::BSTEventSource<RE::TESCellAttachDetachEvent>*) override
			{
				progressEvents.fetch_add(1, std::memory_order_relaxed);
				return RE::BSEventNotifyControl::kContinue;
			}
		};

		/** @brief The progress count: shaders compiled and loading events. A change is a beat. */
		std::uint64_t Progress()
		{
			auto* cache = globals::shaderCache;
			return progressEvents.load(std::memory_order_relaxed) + (cache ? cache->GetCompletedTasks() : 0);
		}

#if !defined(CS_RELEASE_PROFILE)
		// CS_TEST_HANG=<seconds> (a development switch, not in Release builds): the render thread sleeps past the threshold once, that
		// long after the watch starts, to exercise the watchdog and the helper end to end.
		std::uint64_t testHangAt = 0;
		// CS_TEST_MAIN_HANG=<seconds> (likewise): the main thread sleeps once, that long after the watch starts, to exercise its sample.
		std::uint64_t testMainHangAt = 0;
#endif

		/**
		 * @brief Main::SetActive(false), which a lost foreground causes unless bAlwaysActive is on: the engine's message loop then
		 * sleeps instead of updating and drawing. The foreground alone does not tell: the game draws without it under bAlwaysActive,
		 * and a loading screen draws on the serving thread either way.
		 */
		bool EngineDeactivated()
		{
			const auto* main = RE::Main::GetSingleton();
			return main && !main->GetRuntimeData().gameActive;
		}

		/** @brief Deletes all but the newest kKeptReports hang reports beside the log. */
		void PruneReports(const std::filesystem::path& a_dir)
		{
			std::vector<std::filesystem::directory_entry> reports;
			std::error_code error;
			for (const auto& entry : std::filesystem::directory_iterator(a_dir, error))
				if (entry.is_regular_file() && entry.path().filename().native().starts_with(L"CommunityShaders-Hang-"))
					reports.push_back(entry);
			std::ranges::sort(reports, [](const auto& a, const auto& b) { return a.path().filename() > b.path().filename(); });
			// Two files a report: the .dmp and the .txt.
			for (std::size_t i = kKeptReports * 2; i < reports.size(); ++i)
				std::filesystem::remove(reports[i].path(), error);
		}

		/** @brief A thread's name and whether it still runs, for a report. Windows reuses ids, so a dead owner's id can name another thread. */
		std::string DescribeThread(std::uint32_t a_thread)
		{
			const HANDLE thread = OpenThread(THREAD_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, a_thread);
			if (!thread)
				return GetLastError() == ERROR_INVALID_PARAMETER ? fmt::format("thread {}, which no longer exists", a_thread) :
				                                                   fmt::format("thread {} (it could not be opened)", a_thread);
			std::string name;
			if (wchar_t* wide = nullptr; SUCCEEDED(::GetThreadDescription(thread, &wide)) && wide) {
				char text[128]{};
				if (WideCharToMultiByte(CP_UTF8, 0, wide, -1, text, static_cast<int>(sizeof(text)) - 1, nullptr, nullptr))
					name = text;
				LocalFree(wide);
			}
			const bool ended = WaitForSingleObject(thread, 0) == WAIT_OBJECT_0;
			CloseHandle(thread);
			return fmt::format("thread {}{}{}", a_thread, name.empty() ? "" : fmt::format(" \"{}\"", name), ended ? ", which has ended" : "");
		}

		/**
		 * @brief Logs who holds the engine's global spin locks that cell changes and activation take. The minidump leaves out the game's
		 * globals, and a waiter's stack shows only that it waits. An owner whose stack is in none of the lock's functions left it locked.
		 */
		void LogEngineLocks()
		{
			struct EngineLock
			{
				const char* name;
				REL::RelocationID id;
			};
			// The names are ours, after the functions that take the lock. An entry is right while its owner names the thread that is inside such
			// a function: check that after a game update.
			const EngineLock locks[] = {
				{ "queued level checks", REL::RelocationID(517924, 404440) },
				{ "ActivateRef", REL::RelocationID(514940, 401080) },
				{ "terrain manager", REL::RelocationID(516179, 402330) },
			};
			for (const auto& lock : locks) {
				// BSSpinLock's words: the owning thread, then how many times it took the lock. Read without the lock, so they can be torn.
				const auto* words = reinterpret_cast<const volatile std::uint32_t*>(lock.id.address());
				const std::uint32_t owner = words[0], count = words[1];
				if (!owner && !count)
					logger::critical("[HANG] engine lock '{}': free", lock.name);
				else
					logger::critical("[HANG] engine lock '{}': held {} time(s) by {}", lock.name, count, owner ? DescribeThread(owner) : "no recorded thread");
			}
		}

		/** @brief The report itself: the state logs, then every thread's stack and a minidump. a_thread (0 for none) is written first. */
		void WriteFiles(std::string_view a_why, std::uint32_t a_thread)
		{
			const auto dir = logger::log_directory();
			if (!dir)
				return;
			const auto base = *dir / ("CommunityShaders-Hang-" + Util::FileStamp());
			const auto text = std::filesystem::path(base).concat(".txt"), dump = std::filesystem::path(base).concat(".dmp");
			logger::critical("[HANG] {}; writing every thread's stack to {}", a_why, text.filename().string());
			LogEngineLocks();
			// The render graph host's runs in flight and what each waits for (read racily): a stall waiting on the GPU names its points.
			if (auto* host = RenderGraphRuntime::Get().Host())
				logger::critical("[HANG] render graph host state: {}", host->DescribeAsyncState());
			// BasicRHI's crash markers (DXVK_DEBUG=hang): each command
			// list's last begun and finished marker. A begun marker is written at the top of the pipe, so a list "in flight" at a
			// pass's begin can still be draining the pass before it (Radeon GPU Detective tells the two apart). No lines on D3D12
			// (its timeline dump below logs them) or with the markers off.
			if (auto* host = RenderGraphRuntime::Get().Host()) {
				const auto lines = rhi::vulkan::DumpCrashDiagnostics(host->Device(), false);
				logger::critical("[HANG] render graph crash markers: {} lines logged above", lines);
				// D3D12: each timeline's recent signals and waits. A queue stuck on a GPU wait shows a wait past its timeline's completed value.
				if (const auto timelines = rhi::dx12::DumpTimelineHistories(host->Device()))
					logger::critical("[HANG] D3D12 timelines: {} logged above (a wait whose value is past its timeline's completed one blocks its queue)", timelines);
			}
			spdlog::default_logger()->flush();
			PruneReports(*dir);
			const auto begin = Now();
			std::uint32_t error = 0;
			switch (CrashDump::RequestHangDump(a_thread, dump, text, kHelperTimeoutMs, error)) {
			case CrashDump::HangDumpResult::Written:
				logger::critical("[HANG] wrote {} and {} in {:.1f} s", text.filename().string(), dump.filename().string(), (Now() - begin) / 1000.0);
				break;
			case CrashDump::HangDumpResult::Failed:
				logger::error("[HANG] the crash dump helper could not write {} (Win32 error {}); see {} for the stacks, if written", dump.filename().string(), error,
					text.filename().string());
				break;
			case CrashDump::HangDumpResult::NoHelper:
				logger::error("[HANG] the crash dump helper is not running: no report");
				break;
			case CrashDump::HangDumpResult::NoAnswer:
				logger::error("[HANG] the crash dump helper did not answer within {} s: no report", kHelperTimeoutMs / 1000);
				break;
			case CrashDump::HangDumpResult::Crashing:
				logger::error("[HANG] a crash dump is being written: no report");
				break;
			}
			spdlog::default_logger()->flush();
		}

		/**
		 * @brief Early in a stall, before the report: each D3D12 queue's first unfinished submission and the fences it waits for. A
		 * queue held although every fence it waits for has passed its value is held by something outside these fences, or lost its
		 * wake-up. The swap chain's present counts are logged beside them: counts that stay frozen while presents are queued mean presentation holds the frames.
		 */
		void ProbeQueues()
		{
			auto* host = RenderGraphRuntime::Get().Host();
			if (!host)
				return;
			const auto before = rhi::dx12::DescribeStalledQueues(host->Device(), false);
			if (before.empty())
				return;
			logger::warn("[HANG] presents stopped {} s ago; D3D12 queues: {}", kProbeMs / 1000, before);
			logger::warn("[HANG] presentation: {}", RenderGraph::Engine::Native::DescribePresentation());
		}

		/** @brief A copy of the main thread's stack, and the return addresses found in it. */
		struct StackCopy
		{
			CONTEXT context;
			std::uintptr_t low;
			std::size_t size;
			std::array<std::uintptr_t, 64> frames{};
			std::size_t count = 0;
		};

		/** @brief Unwinds a StackCopy. Nothing here has a destructor: a fault ends it. */
		__declspec(noinline) void WalkCopy(void* a_copy)
		{
			auto& walk = *static_cast<StackCopy*>(a_copy);
			auto& context = walk.context;
			// Stack addresses the thread saved point into its own stack, so each is moved into the copy before it is followed.
			const auto rebase = [&](DWORD64& a_register) {
				if (a_register >= mainStackLow && a_register < mainStackHigh)
					a_register = a_register - mainStackLow + walk.low;
			};
			while (walk.count < walk.frames.size() && context.Rip) {
				for (auto* saved : { &context.Rsp, &context.Rbp, &context.Rbx, &context.Rsi, &context.Rdi, &context.R12, &context.R13, &context.R14, &context.R15 })
					rebase(*saved);
				if (context.Rsp % 8 || context.Rsp < walk.low || context.Rsp + 8 > walk.low + walk.size)
					break;
				walk.frames[walk.count++] = context.Rip;
				DWORD64 imageBase = 0;
				if (auto* function = RtlLookupFunctionEntry(context.Rip, &imageBase, nullptr)) {
					void* handlerData = nullptr;
					DWORD64 establisher = 0;
					RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, context.Rip, function, &context, &handlerData, &establisher, nullptr);
				} else {
					context.Rip = *reinterpret_cast<const DWORD64*>(context.Rsp);
					context.Rsp += 8;
				}
			}
		}

		/**
		 * @brief The main thread's return addresses, innermost first. The thread is suspended only while its registers are read and the
		 * used part of its stack is copied. The walk runs on the copy after it was resumed: a walk takes loader locks, which the
		 * suspended thread could hold. a_error says why there are none.
		 */
		std::vector<std::uintptr_t> SampleMainThread(std::string& a_error)
		{
			constexpr std::size_t kTail = 256 * 1024;  // zeros after the copy, for a frame that claims to reach past the stack's end
			const std::size_t size = mainStackHigh - mainStackLow;
			const HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, mainThread);
			auto* const copy = static_cast<std::byte*>(VirtualAlloc(nullptr, size + kTail, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
			std::vector<std::uintptr_t> frames;
			if (thread && copy) {
				// Touched before the suspension, so the copy takes no page faults.
				std::memset(copy, 0, size + kTail);
				CONTEXT context{};
				context.ContextFlags = CONTEXT_FULL;
				bool read = false;
				// No heap, lock or log while the thread is suspended: it may hold any of them.
				if (SuspendThread(thread) != static_cast<DWORD>(-1)) {
					read = GetThreadContext(thread, &context) && context.Rsp >= mainStackLow && context.Rsp < mainStackHigh;
					if (read)
						std::memcpy(copy + (context.Rsp - mainStackLow), reinterpret_cast<const void*>(context.Rsp), mainStackHigh - context.Rsp);
					ResumeThread(thread);
				}
				if (!read)
					a_error = "its registers could not be read";
				if (read) {
					StackCopy walk{ .context = context, .low = reinterpret_cast<std::uintptr_t>(copy), .size = size };
					// A frame without unwind data makes the walk guess, and a wrong guess can fault. The frames before it are kept.
					(void)CrashDump::GuardedWalk(&WalkCopy, &walk);
					frames.assign(walk.frames.begin(), walk.frames.begin() + walk.count);
				}
			} else {
				a_error = thread ? "no memory for the copy of its stack" : fmt::format("it could not be opened (Win32 error {})", GetLastError());
			}
			if (copy)
				VirtualFree(copy, 0, MEM_RELEASE);
			if (thread)
				CloseHandle(thread);
			return frames;
		}

		/**
		* @brief The watchdog's own thread, once a second: logs when the memory Windows can still promise falls past a step. When it runs out,
		* allocations fail in every program and Windows can stop for as long as it takes to grow the page file. The lines show whether
		* this process or another one took it, and when.
		*/
		class MemoryWatch
		{
		public:
			void Check()
			{
				MEMORYSTATUSEX status{ .dwLength = sizeof(MEMORYSTATUSEX) };
				if (!GlobalMemoryStatusEx(&status))
					return;
				std::size_t passed = 0;
				while (passed < kSteps.size() && status.ullAvailPageFile < kSteps[passed])
					++passed;
				if (passed > lowest) {
					lowest = passed;
					logger::warn("[Memory] Windows is running out: {}", Describe());
				}
			}

			/** @brief What is left of RAM and of RAM with the page file, and what this process holds. */
			static std::string Describe()
			{
				constexpr auto mib = [](std::uint64_t a_bytes) { return a_bytes >> 20; };
				std::string text = "the system's memory is unknown";
				if (MEMORYSTATUSEX status{ .dwLength = sizeof(MEMORYSTATUSEX) }; GlobalMemoryStatusEx(&status))
					text = fmt::format("{} of {} MiB of RAM free, {} of {} MiB left with the page file", mib(status.ullAvailPhys), mib(status.ullTotalPhys),
						mib(status.ullAvailPageFile), mib(status.ullTotalPageFile));
				if (PROCESS_MEMORY_COUNTERS counters{ .cb = sizeof(PROCESS_MEMORY_COUNTERS) }; ::K32GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters)))
					text += fmt::format("; the game holds {} MiB (at most {}), {} of it in RAM", mib(counters.PagefileUsage), mib(counters.PeakPagefileUsage),
						mib(counters.WorkingSetSize));
				return text;
			}

		private:
			static constexpr std::array<std::uint64_t, 5> kSteps{ 8ull << 30, 4ull << 30, 2ull << 30, 1ull << 30, 512ull << 20 };
			std::size_t lowest = 0;  // the steps already logged
		};

		HANDLE wakeUp = nullptr;                      // set when a sampling session begins; made before the watchdog's thread
		std::atomic<std::uint32_t> slowSession{ 0 };  // the session that samples now, 0 for none
		std::atomic<std::uint32_t> slowSessions{ 0 };
		std::atomic<std::shared_ptr<const SlowSamples>> slowSamples;

		/** @brief The watchdog's own thread: the stacks of long updates. Every sample is published as a new list, so a reader takes no lock. */
		class SlowUpdateWatch
		{
		public:
			/** @brief Waits a second, and samples meanwhile while a session is on. */
			void WaitASecond()
			{
				const auto end = Now() + 1000;
				for (auto now = Now(); now < end; now = Now()) {
					const auto session = slowSession.load(std::memory_order_acquire);
					if (!session) {
						(void)WaitForSingleObject(wakeUp, static_cast<DWORD>(end - now));
						continue;
					}
					Sample(session);
					std::this_thread::sleep_for(std::chrono::milliseconds(5));
				}
			}

		private:
			void Sample(std::uint32_t a_session)
			{
				constexpr std::size_t kMostSamples = 2000;
				if (taken.session != a_session)
					taken = { .session = a_session };
				const auto update = lastMainUpdate.load(std::memory_order_acquire);
				const auto now = Now();
				if (!update || now < update + kSlowUpdateMs || taken.rows.size() >= kMostSamples || IsDebuggerPresent())
					return;
				LARGE_INTEGER at;
				QueryPerformanceCounter(&at);
				std::string error;
				const auto frames = SampleMainThread(error);
				if (frames.empty())
					return;
				auto& row = taken.rows.emplace_back();
				row.at = at.QuadPart;
				row.sinceBeatMs = now - update;
				row.count = (std::min)(frames.size(), row.frames.size());
				std::copy_n(frames.begin(), row.count, row.frames.begin());
				slowSamples.store(std::make_shared<const SlowSamples>(taken), std::memory_order_release);
			}

			SlowSamples taken;
		};

		/** @brief The watchdog's own thread, once a second: logs the main thread's stack once per stop, and the stop's end. */
		class MainThreadWatch
		{
		public:
			/** @brief a_excused: the last tick that counts as an update without one (loading progress, a deactivated game). */
			void Check(std::uint64_t a_now, std::uint64_t a_excused)
			{
				const auto update = lastMainUpdate.load(std::memory_order_acquire);
				if (!update)
					return;
				if (sampled && update != stoppedAt) {
					logger::warn("[HANG] the game updates again; it had stopped for {:.1f} s", (update - stoppedAt) / 1000.0);
					sampled = false;
				}
				// A load runs inside one update, so it is no stop.
				using Util::MenuState::Menu;
				if (Util::MenuState::Open(Menu::Loading) || Util::MenuState::Open(Menu::Main))
					excused = a_now;
				const auto since = (std::max)({ update, excused, a_excused });
				if (sampled || a_now < since + kMainStopMs || IsDebuggerPresent() || ignored.load(std::memory_order_relaxed))
					return;
				sampled = true;
				stoppedAt = update;
				std::string error;
				const auto frames = SampleMainThread(error);
				std::string stack;
				for (const auto frame : frames)
					stack += fmt::format("\n    {}", Util::ModuleOffset(frame));
				logger::warn("[HANG] the game has not updated for {:.1f} s; the main thread (thread {}) is at:{}", (a_now - update) / 1000.0,
					mainThread, frames.empty() ? " unknown, " + error : stack);
				logger::warn("[HANG] {}", MemoryWatch::Describe());
				spdlog::default_logger()->flush();
			}

		private:
			bool sampled = false;         // this stop's stack was logged
			std::uint64_t stoppedAt = 0;  // the last update before it
			std::uint64_t excused = 0;    // the last tick under a loading screen or the main menu
		};

		void Watch()
		{
			SetThreadDescription(GetCurrentThread(), L"CS hang watchdog");
			int reports = 0;
			bool probed = false;   // the current stall's queues were described
			bool stalled = false;  // the current stall was reported (or found, past the report limit)
			std::uint64_t lastMinuteLogged = 0;
			std::uint64_t lastProgress = Progress(), lastProgressTick = 0, lastExcusedTick = 0;
			MainThreadWatch mainWatch;
			MemoryWatch memoryWatch;
			SlowUpdateWatch slowWatch;
			for (;;) {
				slowWatch.WaitASecond();
				memoryWatch.Check();
				Diagnostics::History::Memory::Tick();
				// Shader compiles and loading progress count as beats: a cold shader cache or a long load is not a hang. A load that
				// makes no progress and does not present still is.
				if (const auto progress = Progress(); progress != lastProgress) {
					lastProgress = progress;
					lastProgressTick = Now();
				}
				// A deactivated game is not expected to present, and its first frames back can be slow: the stall counts from when
				// it is active again. A dialog holds the thread that draws, and the game thread too once it has to draw a frame itself.
				// A thread that waits for its crash dump can hold up both, and may go on after it.
				if (EngineDeactivated() || CrashDump::Writing() || playerWaits.load(std::memory_order_acquire) > 0)
					lastExcusedTick = Now();
				mainWatch.Check(Now(), (std::max)(lastProgressTick, lastExcusedTick));
				const auto beat = (std::max)({ lastBeat.load(std::memory_order_acquire), lastProgressTick, lastExcusedTick });
				if (lastBeat.load(std::memory_order_acquire) == 0)
					continue;
				const auto now = Now();
				const auto stalledMs = now > beat ? now - beat : 0;
				if (stalledMs < kProbeMs)
					probed = false;
				else if (!probed && !IsDebuggerPresent()) {
					probed = true;
					ProbeQueues();
				}
				if (stalledMs < thresholdMs) {
					if (stalled) {
						logger::warn("[HANG] the render thread presented again; it had stopped for over {:.1f} s", static_cast<double>(thresholdMs) / 1000.0);
						stalled = false;
					}
					continue;
				}
				if (IsDebuggerPresent() || ignored.load(std::memory_order_relaxed))
					continue;
				if (stalled) {
					// Still stuck: one line a minute, so the log shows how long.
					if (const auto minute = stalledMs / 60000; minute != lastMinuteLogged) {
						lastMinuteLogged = minute;
						logger::warn("[HANG] the render thread has still not presented after {} s", stalledMs / 1000);
						spdlog::default_logger()->flush();
					}
					continue;
				}
				stalled = true;
				lastMinuteLogged = stalledMs / 60000;
				if (reports >= kMaxReports) {
					logger::warn("[HANG] the render thread has not presented for {:.1f} s; no report ({} written this session already)", stalledMs / 1000.0,
						kMaxReports);
					continue;
				}
				++reports;
				logger::critical("[HANG] {}", MemoryWatch::Describe());
				const auto thread = renderThread.load(std::memory_order_relaxed);
				WriteFiles(fmt::format("the render thread (thread {}) has not presented for {:.1f} s", thread, stalledMs / 1000.0), thread);
				// A test run ends here with the outcome hang.
				Testing::ReportHang(stalledMs / 1000.0);
			}
		}
	}

	void Start()
	{
		if (started.exchange(true))
			return;
		const auto seconds = Switches::Number("CS_HANG_WATCHDOG", kDefaultSeconds);
		if (seconds == 0) {
			logger::info("[HANG] the render thread watchdog is off (CS_HANG_WATCHDOG=0)");
			return;
		}
		if (!CrashDump::Available()) {
			logger::warn("[HANG] the render thread watchdog is off: the crash dump helper is not running");
			return;
		}
		thresholdMs = seconds * 1000;
		if (auto* events = RE::ScriptEventSourceHolder::GetSingleton()) {
			static CellAttachSink sink;
			events->AddEventSink<RE::TESCellAttachDetachEvent>(&sink);
		}
		logger::info("[HANG] the render thread watchdog reports a Present stall of {} s or more", seconds);
#if !defined(CS_RELEASE_PROFILE)
		testHangAt = Switches::Number("CS_TEST_HANG", 0);
		if (testHangAt)
			logger::warn("[HANG] CS_TEST_HANG: the render thread stalls for {} s, {} s after the watch starts", seconds + 10, testHangAt);
		testMainHangAt = Switches::Number("CS_TEST_MAIN_HANG", 0);
		if (testMainHangAt)
			logger::warn("[HANG] CS_TEST_MAIN_HANG: the main thread stalls for {} s, {} s after its first update", kMainStopMs / 1000 + 4, testMainHangAt);
#endif
		wakeUp = CreateEventW(nullptr, FALSE, FALSE, nullptr);
		std::thread(Watch).detach();
		watching.store(true, std::memory_order_release);
	}

	void Ignore()
	{
		ignored.store(true, std::memory_order_relaxed);
	}

	PlayerWaitScope::PlayerWaitScope() noexcept { playerWaits.fetch_add(1, std::memory_order_acq_rel); }

	PlayerWaitScope::~PlayerWaitScope() { playerWaits.fetch_sub(1, std::memory_order_acq_rel); }

	void OnPresent()
	{
		if (!watching.load(std::memory_order_acquire))
			return;
		const auto now = Now();
#if !defined(CS_RELEASE_PROFILE)
		if (lastBeat.load(std::memory_order_relaxed) == 0 && testHangAt)
			testHangAt = now + testHangAt * 1000;
#endif
		// Every beat: a loading screen presents from one of the engine's job threads, the game from its main thread.
		renderThread.store(GetCurrentThreadId(), std::memory_order_relaxed);
		lastBeat.store(now, std::memory_order_release);
#if !defined(CS_RELEASE_PROFILE)
		if (testHangAt && now >= testHangAt) {
			testHangAt = 0;
			logger::warn("[HANG] CS_TEST_HANG: the render thread sleeps now");
			std::this_thread::sleep_for(std::chrono::milliseconds(thresholdMs + 10000));
		}
#endif
	}

	void OnMainUpdate()
	{
		if (!watching.load(std::memory_order_acquire))
			return;
		const auto now = Now();
		if (lastMainUpdate.load(std::memory_order_relaxed) == 0) {
			mainThread = GetCurrentThreadId();
			ULONG_PTR low = 0, high = 0;
			GetCurrentThreadStackLimits(&low, &high);
			mainStackLow = low;
			mainStackHigh = high;
#if !defined(CS_RELEASE_PROFILE)
			if (testMainHangAt)
				testMainHangAt = now + testMainHangAt * 1000;
#endif
		}
		lastMainUpdate.store(now, std::memory_order_release);
#if !defined(CS_RELEASE_PROFILE)
		if (testMainHangAt && now >= testMainHangAt) {
			testMainHangAt = 0;
			logger::warn("[HANG] CS_TEST_MAIN_HANG: the main thread sleeps now");
			std::this_thread::sleep_for(std::chrono::milliseconds(kMainStopMs + 4000));
		}
#endif
	}

	std::uint32_t BeginSlowSamples()
	{
		if (!watching.load(std::memory_order_acquire))
			return 0;
		const auto session = slowSessions.fetch_add(1, std::memory_order_relaxed) + 1;
		slowSession.store(session, std::memory_order_release);
		SetEvent(wakeUp);
		return session;
	}

	void EndSlowSamples() noexcept { slowSession.store(0, std::memory_order_release); }

	std::shared_ptr<const SlowSamples> TakenSlowSamples() { return slowSamples.load(std::memory_order_acquire); }

	void WriteReport(std::string_view a_why, std::uint32_t a_thread)
	{
		WriteFiles(a_why, a_thread);
	}
}
