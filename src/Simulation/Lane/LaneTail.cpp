// The simulation lane's overlapped tail: its state, the hooks that defer or gate its work, the join and the install.

#include "Simulation/Lane/Lane.h"
#include "Simulation/Lane/LaneInternal.h"
#include "Simulation/Lane/Physics.h"

#include "EnginePorts/CodeCheck.h"
#include "EnginePorts/MainTick.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/FrameAnchors.h"
#include "Scheduling/EngineTrace.h"
#include "Snapshot/SideEffects.h"
#include "Testing/Testing.h"
#include "Utils/AtomicStats.h"
#include "Utils/VersionedRelocation.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstring>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

namespace Simulation::Lane
{
	namespace detail
	{
		// A lane pass returns from its frame-job wait once list 4's rows before Cell animations are done. The rest of list 4 (the Havok step,
		// ragdolls) and lists 5-7 then run on the host threads beside the main passes that follow, and the next lane pass joins them.
		//
		// Only NPC work may run beside the main thread. Jobs with engine-wide effects run on the main thread instead: the head jobs (Garbage, Ref
		// movement, Havok reset) at list 4's end, the others at the join, as do the flush of the Havok world's queued adds and removes
		// (EntryBatchEnd) and the water collision update (WaterCollisions).
		//
		// The tail's writers of actor nodes wait only while a plugin's read window is open (LaneWindows.cpp), and the window waits for the writers in
		// flight. The tail reads the lane step's copies of the frame-delta globals (LaneTailReads.cpp).
		namespace Tail
		{
			bool g_available = false;                  // the hooks are in, and Main::Update's TexcoordOffset flip is CS's (TexturesWritten)
			std::atomic<bool> g_step{ false };         // the running lane step is overlapped
			std::atomic<bool> g_outstanding{ false };  // the tail runs beside the main thread
			std::atomic<std::uint64_t> g_joins{ 0 };
			void* g_stages = nullptr;                    // BSThreadStagesManager, from the reset call
			bool g_resetSkipped = false;                 // main thread: this pass did not reset the stage events
			float g_laneGame = 0.0f, g_laneReal = 0.0f;  // the overlapped step's time, for the join's work
			std::uint32_t g_entryWindow = 0;             // main thread: the window from Main::Update's entry to the stage reset
			std::uint32_t g_epilogueWindow = 0;          // main thread: the window from Main::Update's epilogue to its return
			std::array<std::atomic<std::uint64_t>, kJobs> g_skipped{};

			// Cell animations' writer span: 1 holds a count, 2 let it go for the step proper.
			std::atomic<int> g_cellScope{ 0 };
			std::uint32_t g_playerHandle = 0;
			// Set by DeferAfterRagdolls.
			std::atomic<void (*)(void*)> g_afterRagdolls{ nullptr };
			std::atomic<void*> g_afterRagdollsArg{ nullptr };

			Stats g_stats;
			std::atomic<std::uint64_t> g_releaseNs{ 0 }, g_lastWriterEndNs{ 0 };

			bool OnMainThread() { return ::FrameAnchors::IsMainThread(); }
		}
	}

	namespace detail::Tail
	{
		namespace
		{
			std::atomic<std::uint32_t> g_list4Done{ 0 }, g_headDone{ 0 };
			std::array<std::atomic<std::uint32_t>, kJobs> g_deferred{};
			// Non render-safe AI's two calls after its actor list.
			std::atomic<bool> g_aiPending{ false }, g_postAiPending{ false };
			float g_aiDelta = 0.0f;
			std::atomic<std::uint32_t> g_preStep{ 0 };  // Cell animations was reached: list 4's rows before it are done
			bool g_headRun = false;                     // main thread: this step's head jobs ran
			std::atomic<std::uint64_t> g_list4DoneNs{ 0 };
			std::atomic<bool> g_playerRagdollPending{ false };  // the player's Ragdoll post physics waits for the join

			/** @brief The main thread runs a job's body as a job thread would. TLS +0x880 is the thread's stage event set: 1 on the main thread, 0 on job threads. */
			class AsJobThread
			{
			public:
				AsJobThread()
				{
					if (auto* tls = Snapshot::SideEffects::EngineTls()) {
						set = reinterpret_cast<std::uint32_t*>(tls + 0x880);
						saved = std::exchange(*set, 0u);
					}
				}
				~AsJobThread()
				{
					if (set)
						*set = saved;
				}
				AsJobThread(const AsJobThread&) = delete;
				AsJobThread& operator=(const AsJobThread&) = delete;

			private:
				std::uint32_t* set = nullptr;
				std::uint32_t saved = 0;
			};

			/** @brief The lane step's time in the engine's globals, for a job that runs outside the lane pass. */
			class LaneTimeScope
			{
			public:
				LaneTimeScope()
				{
					*g_delta = g_laneGame;
					*g_realDelta = g_laneReal;
					*g_frameAnimTime = g_laneGame;
				}
				~LaneTimeScope()
				{
					*g_delta = game;
					*g_realDelta = real;
					*g_frameAnimTime = anim;
				}
				LaneTimeScope(const LaneTimeScope&) = delete;
				LaneTimeScope& operator=(const LaneTimeScope&) = delete;

			private:
				const float game = *g_delta, real = *g_realDelta, anim = *g_frameAnimTime;
			};
		}
	}

	namespace detail
	{
		namespace Tail
		{
			/** @brief Whether the serving thread's work-done event (+0x60) is set. */
			bool Finished()
			{
				auto* serving = RE::JobListManager::ServingThread::GetSingleton();
				if (!serving)
					return true;
				const auto done = *reinterpret_cast<HANDLE*>(reinterpret_cast<std::uintptr_t>(serving) + 0x60);
				return ::WaitForSingleObject(done, 0) == WAIT_OBJECT_0;
			}
		}
	}

	namespace detail::Tail
	{
		namespace
		{
			/**
			 * @brief A job of lists 4-7 that does not run beside the main thread. Host threads.
			 *
			 * Post process, IO and (on AE 1.7.104) Garbage set the calling thread's render-unsafe bit (TLS +0x688) around their body, then put it back.
			 * Run on the main thread, that is the main thread's bit, which only the main thread clears (SideEffects::AfterGroup), so the put-back never
			 * races a clear. Meanwhile other threads queue their scene changes, as beside a job thread in vanilla.
			 */
			template <Job J>
			struct JobStub
			{
				static void thunk(void* a_data)
				{
					if (g_step.load(std::memory_order_acquire)) {
						g_deferred[J].fetch_add(1, std::memory_order_acq_rel);
						g_skipped[J].fetch_add(1, std::memory_order_relaxed);
						return;
					}
					func(a_data);
				}
				static inline REL::Relocation<decltype(thunk)> func;
			};

			/** @brief List 4's end, on the serving thread. It waits until the main thread has run the head jobs, at its next tick or join. */
			struct ListFourEnd
			{
				static void thunk(void* a_data)
				{
					if (g_step.load(std::memory_order_acquire)) {
						g_list4DoneNs.store(Util::SteadyNowNs(), std::memory_order_relaxed);
						g_list4Done.store(1, std::memory_order_release);
						g_list4Done.notify_all();
						g_headDone.wait(0, std::memory_order_acquire);
					}
					func(a_data);
				}
				static inline REL::Relocation<decltype(thunk)> func;
			};

			/** @brief Non render-safe AI's ProcessLists call after its actor list. */
			struct NrsProcessLists
			{
				static void thunk(RE::ProcessLists* a_lists, float a_delta)
				{
					if (g_step.load(std::memory_order_acquire)) {
						g_aiDelta = a_delta;
						g_aiPending.store(true, std::memory_order_release);
						return;
					}
					func(a_lists, a_delta);
				}
				static inline REL::Relocation<decltype(thunk)> func;
			};

			/** @brief Non render-safe AI's Main::PostAIJobUpdate: queued 3D attaches, grass, the task queue. */
			struct NrsPostAi
			{
				static void thunk(RE::Main* a_main)
				{
					if (g_step.load(std::memory_order_acquire)) {
						g_postAiPending.store(true, std::memory_order_release);
						return;
					}
					func(a_main);
				}
				static inline REL::Relocation<decltype(thunk)> func;
			};

			/** @brief The tail's writers that CS's capture reads. */
			enum class Writer
			{
				Particles,
				AnimatedCellObjects
			};
			template <Writer W>
			struct WriterJob
			{
				static void thunk(void* a_data)
				{
					const WriterScope scope;
					func(a_data);
				}
				static inline REL::Relocation<decltype(thunk)> func;
			};

			/** @brief Non render-safe AI's job for one actor: its world pass, bodies, face and lights. */
			struct ActorJob
			{
				static void thunk(std::uint32_t a_handle)
				{
					const WriterScope scope;
					func(a_handle);
				}
				static inline REL::Relocation<decltype(thunk)> func;
			};

			/**
			 * @brief List 4's first row after its sync. Reaching it releases the lane pass, whose rows are done, and starts the tail. The writer span lets
			 * go during the step proper, which writes only Havok state.
			 */
			struct CellAnimations
			{
				static void thunk(void* a_data)
				{
					if (!g_step.load(std::memory_order_acquire)) {
						func(a_data);
						return;
					}
					g_releaseNs.store(Util::SteadyNowNs(), std::memory_order_relaxed);
					g_lastWriterEndNs.store(0, std::memory_order_relaxed);
					// Before the release: this job's writer span and the main thread's next pass must see the tail outstanding.
					g_outstanding.store(true, std::memory_order_release);
					if (g_watch.armed) {
						g_watch.windows.fetch_add(1, std::memory_order_relaxed);
						g_watch.window.store(true, std::memory_order_release);
					}
					g_preStep.store(1, std::memory_order_release);
					g_preStep.notify_all();
					Physics::StepWindowOpen();
					{
						const WriterScope scope;
						g_cellScope.store(t_counted ? 1 : 0, std::memory_order_release);
						func(a_data);
						// The step proper ended inside the job, or no step ran. The span's count must be held again before it ends.
						if (g_cellScope.exchange(0, std::memory_order_acq_rel) == 2)
							ResumeCellWriter();
					}
					Physics::StepWindowClose();
				}
				static inline REL::Relocation<decltype(thunk)> func;
			};

			/** @brief One actor's Ragdoll post physics. The player's waits for the join, since the main thread's Player3D writes the player's 3D beside the tail. */
			struct RagdollActor
			{
				static std::uintptr_t thunk(std::uintptr_t a_handle, std::uintptr_t a_b, std::uintptr_t a_c, std::uintptr_t a_d)
				{
					if (!g_step.load(std::memory_order_acquire))
						return func(a_handle, a_b, a_c, a_d);
					if (g_playerHandle && static_cast<std::uint32_t>(a_handle) == g_playerHandle) {
						g_playerRagdollPending.store(true, std::memory_order_release);
						return 0;
					}
					const WriterScope scope;
					return func(a_handle, a_b, a_c, a_d);
				}
				static inline REL::Relocation<decltype(thunk)> func;
			};

			/** @brief Reads the entry count (+0x50) of BGSSaveLoadManager's save queue (+0x370 SE, +0x3B8 AE). */
			bool SaveOrLoadQueued()
			{
				auto* manager = RE::BGSSaveLoadManager::GetSingleton();
				if (!manager)
					return false;
				return *reinterpret_cast<const std::uint32_t*>(reinterpret_cast<std::uintptr_t>(manager) + REL::Relocate(0x3C0, 0x408)) != 0;
			}

			/** @brief What ProcessQueuedMove (AE 40438) acts on: queuedTargetLoc.isValid and the go-to-jail flag. Both moved by 8 bytes on AE 1.7.104. */
			bool MoveQueued()
			{
				const auto* player = RE::PlayerCharacter::GetSingleton();
				if (!player)
					return false;
				const auto base = reinterpret_cast<std::uintptr_t>(player);
				return *reinterpret_cast<const std::uint8_t*>(base + Util::VersionedRelocation::Select(0x682, 0x68A, 0x692)) != 0 ||
				       (*reinterpret_cast<const std::uint8_t*>(base + Util::VersionedRelocation::Select(0xBDC, 0xBE4, 0xBEC)) & 0x40) != 0;
			}
		}
	}

	namespace detail
	{
		namespace Tail
		{
			/**
			 * @brief Whether the pass starts with work that needs the engine to itself: a save, a load or a queued move (a cell change) reads or replaces
			 * what the tail writes. A pause that begins later in the pass joins in UpdatePlayer.
			 */
			bool SpecialPass()
			{
				static const auto* loading = reinterpret_cast<const std::uint8_t*>(REL::RelocationID(514186, 400336).address());
				return *loading != 0 || SaveOrLoadQueued() || MoveQueued();
			}
		}
	}

	namespace detail::Tail
	{
		namespace
		{
			/** @brief Main thread: list 4 ended and the serving thread waits. Runs the head jobs with the lane step's time, then lets list 5 start. */
			void RunHead(bool a_atJoin)
			{
				if (g_headRun || !g_list4Done.load(std::memory_order_acquire))
					return;
				g_headRun = true;
				const auto start = Util::SteadyNowNs();
				{
					const AsJobThread asJob;
					const LaneTimeScope laneTime;
					JobStub<kGarbage>::func(nullptr);
					JobStub<kRefMovement>::func(nullptr);
					JobStub<kHavokReset>::func(nullptr);
				}
				const auto end = Util::SteadyNowNs();
				g_stats.headNs.fetch_add(end - start, std::memory_order_relaxed);
				(a_atJoin ? g_stats.headsAtJoin : g_stats.headsAtTick).fetch_add(1, std::memory_order_relaxed);
				if (const auto done = g_list4DoneNs.load(std::memory_order_relaxed); done && start > done) {
					g_stats.headDelayNs.fetch_add(start - done, std::memory_order_relaxed);
					Util::AtomicMax(g_stats.headDelayMaxNs, start - done);
				}
				g_headDone.store(1, std::memory_order_release);
				g_headDone.notify_all();
			}

			void RunOwedFaceGen();
			void RunOwedBatchEnds();
			void RunOwedWaterCollisions();
		}
	}

	namespace detail
	{
		namespace Tail
		{
			/** @brief Main thread: waits for the tail, runs the deferred jobs in the lists' order with the step's time, then the sync point. */
			void Join(JoinReason a_reason)
			{
				if (!g_outstanding.load(std::memory_order_acquire) || !OnMainThread())
					return;
				namespace Trace = Scheduling::EngineTrace;
				static_assert(Trace::kJoinReasons.size() == static_cast<std::size_t>(JoinReason::Other) + 1);
				const Trace::Scope work(Trace::Part::JoinWork, nullptr, static_cast<std::uint8_t>(a_reason));
				// Names the parts of the join in the trace.
				const auto run = [&](const char* a_name, auto&& a_call) {
					const Trace::Scope part(Trace::Part::JoinWork, a_name, static_cast<std::uint8_t>(a_reason));
					a_call();
				};
				std::optional<Trace::Scope> waiting;
				waiting.emplace(Trace::Part::JoinWait, nullptr, static_cast<std::uint8_t>(a_reason));
				const auto start = Util::SteadyNowNs();
				const bool waited = !Finished();
				// The writers wait while a read window is open, and the step for a player phase. Neither may hold the join.
				CloseWindow();
				Physics::JoinBegin();
				if (!g_list4Done.load(std::memory_order_acquire)) {
					const auto list4 = Util::SteadyNowNs();
					g_list4Done.wait(0, std::memory_order_acquire);
					g_stats.joinList4Waits.fetch_add(1, std::memory_order_relaxed);
					g_stats.joinList4Ns.fetch_add(Util::SteadyNowNs() - list4, std::memory_order_relaxed);
				}
				RunHead(true);
				RenderGraph::Engine::MainTick::WaitForFrameJobsOriginal();
				Physics::JoinEnd();
				const auto joined = Util::SteadyNowNs();
				waiting.reset();
				if (const auto release = g_releaseNs.load(std::memory_order_relaxed)) {
					const auto end = std::max(g_lastWriterEndNs.load(std::memory_order_relaxed), release);
					g_stats.tailNs.fetch_add(end - release, std::memory_order_relaxed);
					Util::AtomicMax(g_stats.tailMaxNs, end - release);
				}
				CloseWindow();
				g_outstanding.store(false, std::memory_order_release);
				g_joins.fetch_add(1, std::memory_order_release);
				g_step.store(false, std::memory_order_release);
				g_list4Done.store(0, std::memory_order_relaxed);
				g_headDone.store(0, std::memory_order_relaxed);
				g_preStep.store(0, std::memory_order_relaxed);
				g_headRun = false;
				g_cave.laneOn = 0;
				g_watch.window.store(false, std::memory_order_release);
				// Before the deferred jobs, since vanilla ends the batch before that pass's frame jobs run. The engine takes an open batch for a load in
				// progress and then does not move a body that a death turns dynamic to its world (bhkBlendCollisionObject::Func43, AE 78910). A kill in
				// Post process would leave shields and other loose bodies frozen where the actor stood.
				RunOwedBatchEnds();
				{
					const AsJobThread asJob;
					const LaneTimeScope laneTime;
					// What waited from list 4, in its order.
					run("collision damage", [] { Physics::AtJoin(); });
					if (g_playerRagdollPending.exchange(false, std::memory_order_acq_rel)) {
						run("player ragdoll", [] { RagdollActor::func(g_playerHandle, 0, 0, 0); });
						g_stats.playerRagdolls.fetch_add(1, std::memory_order_relaxed);
					}
					if (const auto call = g_afterRagdolls.exchange(nullptr, std::memory_order_acq_rel))
						run("a plugin's work after the ragdolls", [&] { call(g_afterRagdollsArg.load(std::memory_order_relaxed)); });
					for (auto n = g_deferred[kVmRenderSafe].exchange(0); n; --n)
						run("VM render-safe", [] { JobStub<kVmRenderSafe>::func(nullptr); });
					for (auto n = g_deferred[kIo].exchange(0); n; --n)
						run("IO", [] { JobStub<kIo>::func(nullptr); });
					if (g_aiPending.exchange(false, std::memory_order_acq_rel)) {
						using Counter = void (*)(RE::ProcessLists*, bool);
						static const auto counter = Fn<Counter>(40365, 41379);
						auto* lists = RE::ProcessLists::GetSingleton();
						counter(lists, true);
						// The delta the job passed is wrong: it read the global after the lane pass put the main pass's back.
						run("process lists", [&] { NrsProcessLists::func(lists, g_laneGame); });
						counter(lists, false);
					}
					if (g_postAiPending.exchange(false, std::memory_order_acq_rel))
						run("Main::PostAIJobUpdate", [] { NrsPostAi::func(RE::Main::GetSingleton()); });
					for (auto n = g_deferred[kPostProcess].exchange(0); n; --n)
						run("Post process", [] { JobStub<kPostProcess>::func(nullptr); });
					g_deferred[kPollControls].store(0);
					for (auto n = g_deferred[kFaceMorphing].exchange(0); n; --n)
						run("Face morphing", [] { JobStub<kFaceMorphing>::func(nullptr); });
				}
				RunOwedFaceGen();
				// Sky, Shared particles, Update grass.
				Snapshot::SideEffects::AtFrameJobsJoined();
				{
					const AsJobThread asJob;
					for (auto n = g_deferred[kPostReset].exchange(0); n; --n)
						JobStub<kPostReset>::func(nullptr);
				}
				for (auto& count : g_deferred)
					count.store(0, std::memory_order_relaxed);
				// After the batch ends, so no phantom it lists holds freed zones.
				RunOwedWaterCollisions();
				// The tail's texture transform controllers are done.
				TexturesWritten();
				g_stats.flipsAtJoin.fetch_add(1, std::memory_order_relaxed);
				Simulation::detail::SyncPoint(g_laneGame, g_laneReal);
				const auto end = Util::SteadyNowNs();
				g_stats.joins.fetch_add(1, std::memory_order_relaxed);
				(a_reason == JoinReason::LanePass   ? g_stats.joinsAtLane :
					a_reason == JoinReason::Done    ? g_stats.joinsDone :
					a_reason == JoinReason::Special ? g_stats.joinsSpecial :
					a_reason == JoinReason::Idle    ? g_stats.joinsIdle :
													  g_stats.joinsOther)
					.fetch_add(1, std::memory_order_relaxed);
				if (waited)
					g_stats.joinsWaited.fetch_add(1, std::memory_order_relaxed);
				g_stats.joinWaitNs.fetch_add(joined - start, std::memory_order_relaxed);
				g_stats.joinWorkNs.fetch_add(end - joined, std::memory_order_relaxed);
				if (!g_pass.active)
					g_chainDecoupled.store(false, std::memory_order_release);
			}
		}
	}

	namespace detail::Tail
	{
		namespace
		{
			/** @brief The frame-job wait (MainTick). An overlapped lane pass waits for list 4's rows before Cell animations, a pass beside a tail for nothing. True skips the engine's wait. */
			bool WaitHook()
			{
				if (g_overlapPass && g_step.load(std::memory_order_acquire)) {
					const auto start = Util::SteadyNowNs();
					g_preStep.wait(0, std::memory_order_acquire);
					g_stats.list4WaitNs.fetch_add(Util::SteadyNowNs() - start, std::memory_order_relaxed);
					g_stats.steps.fetch_add(1, std::memory_order_relaxed);
					// At a capped rate list 4 may already have ended.
					RunHead(false);
					return true;
				}
				if (g_outstanding.load(std::memory_order_acquire)) {
					if (!g_pass.active)
						::RenderGraph::Fatal("simulation lane", "a paused pass reached its frame-job wait beside a running step");
					RunHead(false);
					return true;
				}
				return false;
			}

			bool Busy() { return g_outstanding.load(std::memory_order_acquire); }

			/** @brief MainTick's idle join. When every pass steps the lane, every tick has a tail beside it and the idle callbacks would never run. */
			bool IdleJoin(bool a_wait)
			{
				if (!g_outstanding.load(std::memory_order_acquire))
					return true;
				if (!a_wait && !Finished())
					return false;
				Join(JoinReason::Idle);
				return !g_outstanding.load(std::memory_order_acquire);
			}

			/**
			 * @brief Main::Update, with a read window from its entry to its stage reset: plugins that detour the entry write to the engine there (CBPC its
			 * NPC physics bones, which the tail's world pass reads and writes).
			 */
			struct MainUpdate
			{
				static void thunk(RE::Main* a_main)
				{
					const Scheduling::EngineTrace::Scope traced(Scheduling::EngineTrace::Part::Update);
					// Start list 5 now if list 4 has ended, not at the next tick or join.
					if (g_step.load(std::memory_order_acquire))
						RunHead(false);
					g_entryWindow = OpenWindow(WindowSite::Entry);
					func(a_main);
					if (const auto id = std::exchange(g_epilogueWindow, 0u))
						CloseWindow(id);
				}
				static inline REL::Relocation<decltype(thunk)> func;
			};

			/**
			 * @brief The message loop calls Main::ResetGame after Main::Update for a quit to the main menu. It unloads the world, whose portal graphs the
			 * tail reads. A quit from an unpaused menu, a script or the console finds the tail outstanding.
			 */
			struct ResetGame
			{
				static void thunk(RE::Main* a_main)
				{
					Join(JoinReason::Special);
					func(a_main);
				}
				static inline REL::Relocation<decltype(thunk)> func;
			};

			/**
			 * @brief Main::Update's last call. IED and SDS jump from the epilogue behind it to code that writes actor 3D (display, sheath and weapon nodes),
			 * so the tail's writers wait from here until Main::Update returns.
			 */
			struct LastCall
			{
				static void thunk(void* a_this)
				{
					func(a_this);
					g_epilogueWindow = OpenWindow(WindowSite::Epilogue);
				}
				static inline REL::Relocation<decltype(thunk)> func;
			};

			/** @brief Main::Update's "frame jobs running" test before its own UI pump. The tail has no UI job, so the main thread pumps beside it. */
			struct UiPumpGate
			{
				static bool thunk(std::uint32_t a_state)
				{
					if (a_state == 0 && g_outstanding.load(std::memory_order_acquire) && OnMainThread()) {
						g_stats.uiPumps.fetch_add(1, std::memory_order_relaxed);
						return false;
					}
					return func(a_state);
				}
				static inline REL::Relocation<decltype(thunk)> func;
			};

			// Main::UpdateHousekeeping runs one of seven cases per update, by this counter (AE 403534, SE 517026).
			std::int32_t* g_housekeepingCase = nullptr;
			constexpr std::int32_t kFaceGenCase = 2;
			bool g_faceGenOwed = false;  // main thread

			/**
			 * @brief The housekeeping round robin. Its FaceGen case (BSFaceGenManager, AE 26826) races the tail's BSFaceGenNiNode updates (SE 26417,
			 * AE 26998), so beside a tail it waits for the join and this update runs no case.
			 */
			struct Housekeeping
			{
				static void thunk(RE::Main* a_main)
				{
					if (*g_housekeepingCase == kFaceGenCase && g_outstanding.load(std::memory_order_acquire) && OnMainThread()) {
						g_faceGenOwed = true;
						*g_housekeepingCase = kFaceGenCase + 1;
						g_stats.faceGenDeferred.fetch_add(1, std::memory_order_relaxed);
						return;
					}
					func(a_main);
				}
				static inline REL::Relocation<decltype(thunk)> func;
			};

			void RunOwedFaceGen()
			{
				if (!std::exchange(g_faceGenOwed, false))
					return;
				const auto next = *g_housekeepingCase;
				*g_housekeepingCase = kFaceGenCase;
				Housekeeping::func(RE::Main::GetSingleton());
				*g_housekeepingCase = next;
				g_stats.faceGenAtJoin.fetch_add(1, std::memory_order_relaxed);
			}

			std::uint32_t g_batchEndsOwed = 0;  // main thread
			void* g_batchWorld = nullptr;       // main thread: the world those batches were begun on

			/**
			 * @brief Main::Update's add and remove batch end at its entry (bhkWorld SE 76072, AE 77906). It flushes the world's queued adds and removes
			 * under the world's write lock, but Cell animations reads bodies and the water phantoms' overlap lists outside that lock. So a pass beside
			 * the tail leaves the batch open and the join ends it. Meanwhile the tail's step flushes the queued removes at its own start (AE 77851
			 * +0x97), before Cell animations goes on. InstallBatchQueues keeps those flushes from dropping the constraints and actions that wait for the
			 * join.
			 */
			struct EntryBatchEnd
			{
				static void thunk(void* a_world, bool a_flag)
				{
					if (a_world && !a_flag && g_outstanding.load(std::memory_order_acquire) && OnMainThread() && (!g_batchWorld || g_batchWorld == a_world)) {
						g_batchWorld = a_world;
						++g_batchEndsOwed;
						g_stats.batchEndsDeferred.fetch_add(1, std::memory_order_relaxed);
						return;
					}
					func(a_world, a_flag);
				}
				static inline REL::Relocation<decltype(thunk)> func;
			};

			void RunOwedBatchEnds()
			{
				if (!g_batchEndsOwed)
					return;
				g_stats.batchEndsAtJoin.fetch_add(1, std::memory_order_relaxed);
				for (; g_batchEndsOwed; --g_batchEndsOwed)
					EntryBatchEnd::func(g_batchWorld, false);
				g_batchWorld = nullptr;
			}

			/**
			 * @brief The water collision update at the end of Cell animations. It walks the water phantoms and reads their current zones
			 * (ExtraWaterData) and the bodies in them outside the world's lock, while the main thread adds and removes phantoms and bodies and frees the
			 * zones of a detached cell. So the tail leaves it to the join. Lists 5-7 then see the water state of the step before.
			 */
			struct WaterCollisions
			{
				static void thunk(float a_delta)
				{
					if (g_step.load(std::memory_order_acquire) && !OnMainThread() && g_outstanding.load(std::memory_order_acquire)) {
						g_waterDelta.store(a_delta, std::memory_order_relaxed);
						g_waterOwed.store(true, std::memory_order_release);
						g_stats.waterDeferred.fetch_add(1, std::memory_order_relaxed);
						return;
					}
					func(a_delta);
				}
				static inline REL::Relocation<decltype(thunk)> func;
				static inline std::atomic<float> g_waterDelta{ 0.0f };
				static inline std::atomic<bool> g_waterOwed{ false };
			};

			void RunOwedWaterCollisions()
			{
				if (!WaterCollisions::g_waterOwed.exchange(false, std::memory_order_acq_rel))
					return;
				const LaneTimeScope laneTime;
				WaterCollisions::func(WaterCollisions::g_waterDelta.load(std::memory_order_relaxed));
				g_stats.waterAtJoin.fetch_add(1, std::memory_order_relaxed);
			}

			/** @brief From the round robin's switch (`mov eax, [rip+d]; cmp eax, 6`), or null. */
			std::int32_t* FindHousekeepingCase(std::uintptr_t a_roundRobin)
			{
				const auto* b = reinterpret_cast<const std::uint8_t*>(a_roundRobin);
				for (std::uint32_t i = 0; i + 9 <= 0x100; ++i)
					if (b[i] == 0x8B && b[i + 1] == 0x05 && b[i + 6] == 0x83 && b[i + 7] == 0xF8 && b[i + 8] == 0x06)
						return reinterpret_cast<std::int32_t*>(a_roundRobin + i + 6 + *reinterpret_cast<const std::int32_t*>(a_roundRobin + i + 2));
				return nullptr;
			}
		}
	}

	namespace detail
	{
		namespace Tail
		{
			constexpr int kMinCpus = 8;

			/** @brief At plugin load, after the lane's sites were checked. False joins every lane step inside its pass. */
			bool Install(std::uintptr_t a_mainUpdate)
			{
				// The caves compare thread ids. Install runs on the main thread.
				g_cave.mainThread = ::GetCurrentThreadId();
				// With few CPUs the tail takes them from the main, render and copy group threads, and the main rate falls (by about a quarter at 4 CPUs).
				DWORD_PTR processMask = 0, systemMask = 0;
				// 0 for a process with threads in several processor groups, which has more than 64 CPUs.
				(void)::GetProcessAffinityMask(::GetCurrentProcess(), &processMask, &systemMask);
				const int cpus = processMask ? std::popcount(static_cast<std::uint64_t>(processMask)) : static_cast<int>(::GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));
				if (cpus < kMinCpus) {
					logger::info("[Lane] tail: {} CPUs (fewer than {}); the lane step is joined inside the lane pass", cpus, kMinCpus);
					return false;
				}
				namespace Check = RenderGraph::Engine::CodeCheck;
				// The global SetFrameDelta stores first. Its code starts movaps xmm3,xmm0; xorps xmm2,xmm2; movss [rip+d],xmm3.
				const auto setFrameDelta = REL::RelocationID(76017, 77850).address();
				static constexpr std::uint8_t kHead[] = { 0x0F, 0x28, 0xD8, 0x0F, 0x57, 0xD2, 0xF3, 0x0F, 0x11, 0x1D };
				if (std::memcmp(reinterpret_cast<const void*>(setFrameDelta), kHead, sizeof(kHead)) != 0 && Check::StartsWithHook(setFrameDelta))
					RenderGraph::Fatal("simulation lane", fmt::format("bhkWorld::SetFrameDelta is hooked by {}, so the Havok world's time can't be followed", Check::ModuleName(setFrameDelta)));
				Check::RequireBytes("simulation lane", "bhkWorld::SetFrameDelta", setFrameDelta, kHead);
				g_havokFrameDelta = reinterpret_cast<float*>(setFrameDelta + 14 + *reinterpret_cast<const std::int32_t*>(setFrameDelta + 10));
				// Every check comes before the first patch. Each thunk calls whatever its call held, which may be another plugin's hook.
				const auto at = [](int a_seFn, std::ptrdiff_t a_seOff, int a_aeFn, std::ptrdiff_t a_aeOff) { return At(a_seFn, a_seOff, a_aeFn, a_aeOff); };
				const auto uiGate = InMainUpdate(0x5BA, 0xA7A, 0xA8C);
				const auto nrsLists = at(38133, 0x177, 39089, 0x18F);
				const auto nrsPostAi = at(38133, 0x1C5, 39089, 0x1DD);
				const auto housekeeping = InMainUpdate(0x44E, 0x7F6, 0x808);
				const auto entryBatchEnd = InMainUpdate(0x90, 0xAB, 0xAB);
				Check::RequireChainedCall("simulation lane", "Main::Update's UI gate", uiGate, REL::RelocationID(34551, 35406).address());
				Check::RequireChainedCall("simulation lane", "Non render-safe AI's lists", nrsLists, REL::RelocationID(40370, 41384).address());
				Check::RequireChainedCall("simulation lane", "Non render-safe AI's post AI", nrsPostAi, REL::RelocationID(35586, 36592).address());
				Check::RequireChainedCall("simulation lane", "Main::Update's housekeeping", housekeeping, REL::RelocationID(35568, 36567).address());
				Check::RequireChainedCall("simulation lane", "Main::Update's entry batch end", entryBatchEnd, REL::RelocationID(76072, 77906).address());
				const auto lastCall = InMainUpdate(0x754, 0xC37, 0xC49);
				Check::RequireChainedCall("simulation lane", "Main::Update's last call", lastCall, REL::RelocationID(100571, 107306).address());
				// Main::Update's TexcoordOffset flip (`xor dword [rip+d], 1`) becomes CS's, since the tail's controllers pick the buffer to write by the index.
				const auto flip = a_mainUpdate + REL::Relocate(0x210, 0x227);
				{
					const auto* b = reinterpret_cast<const std::uint8_t*>(flip);
					const auto target = flip + 7 + *reinterpret_cast<const std::int32_t*>(flip + 2);
					if (b[0] != 0x83 || b[1] != 0x35 || b[6] != 0x01 ||
						target != reinterpret_cast<std::uintptr_t>(&RE::BSShaderManager::State::GetSingleton().textureTransformCurrentBuffer)) {
						const auto patch = Check::ForeignBranchIn(flip - 4, flip + 7);
						RenderGraph::Fatal("simulation lane", fmt::format("Main::Update's texture transform flip at {:#x} is {}", Check::Offset(flip),
																  patch ? fmt::format("patched by {}", Check::ModuleName(Check::BranchTarget(patch))) : "not the engine's code, and no plugin's hook covers it"));
					}
				}
				// SetFrameDelta's other store, the step time, is just below the frame delta (AE 389089, SE 512261), the psi-step size just above it (AE 389091, SE 512263).
				PatchReads(g_delta, g_frameAnimTime, g_havokFrameDelta, g_havokFrameDelta - 1, g_havokFrameDelta + 1);
				stl::write_thunk_call<UiPumpGate>(uiGate);
				stl::write_thunk_call<NrsProcessLists>(nrsLists);
				stl::write_thunk_call<NrsPostAi>(nrsPostAi);
				// The engine's own function, whatever a plugin put at the call site.
				g_housekeepingCase = FindHousekeepingCase(REL::RelocationID(35568, 36567).address());
				// Without the counter the FaceGen case would free what the tail's jobs read.
				if (!g_housekeepingCase)
					RenderGraph::Fatal("simulation lane", "the housekeeping round robin's case counter was not found");
				stl::write_thunk_call<Housekeeping>(housekeeping);
				stl::write_thunk_call<EntryBatchEnd>(entryBatchEnd);
				stl::write_thunk_call<LastCall>(lastCall);
				bool ok = true;
				const auto detour = [&]<class T>(T*, REL::RelocationID a_id) {
					stl::detour_thunk<T>(a_id);
					ok = ok && T::func.address() != 0;
				};
				detour(static_cast<ListFourEnd*>(nullptr), REL::RelocationID(38120, 39076));
				detour(static_cast<JobStub<kGarbage>*>(nullptr), REL::RelocationID(38121, 39077));
				detour(static_cast<JobStub<kRefMovement>*>(nullptr), REL::RelocationID(38122, 39078));
				detour(static_cast<JobStub<kHavokReset>*>(nullptr), REL::RelocationID(38129, 39085));
				detour(static_cast<JobStub<kPollControls>*>(nullptr), REL::RelocationID(38135, 39091));
				detour(static_cast<JobStub<kPostProcess>*>(nullptr), REL::RelocationID(38136, 39092));
				detour(static_cast<JobStub<kFaceMorphing>*>(nullptr), REL::RelocationID(38139, 39096));
				detour(static_cast<JobStub<kPostReset>*>(nullptr), REL::RelocationID(38142, 39099));
				detour(static_cast<WriterJob<Writer::Particles>*>(nullptr), REL::RelocationID(38132, 39088));
				detour(static_cast<WriterJob<Writer::AnimatedCellObjects>*>(nullptr), REL::RelocationID(38143, 39100));
				detour(static_cast<ActorJob*>(nullptr), REL::RelocationID(40430, 41446));
				detour(static_cast<MainUpdate*>(nullptr), REL::RelocationID(35565, 36564));
				detour(static_cast<ResetGame*>(nullptr), REL::RelocationID(35593, 36601));
				detour(static_cast<StageReset*>(nullptr), REL::RelocationID(68163, 69510));
				detour(static_cast<CellAnimations*>(nullptr), REL::RelocationID(38111, 39067));
				detour(static_cast<RagdollActor*>(nullptr), REL::RelocationID(40431, 41447));
				detour(static_cast<JobStub<kVmRenderSafe>*>(nullptr), REL::RelocationID(38117, 39073));
				detour(static_cast<JobStub<kIo>*>(nullptr), REL::RelocationID(38128, 39084));
				detour(static_cast<WaterCollisions*>(nullptr), REL::RelocationID(31305, 32089));
				ok = ok && InstallBatchQueues();
				if (!ok)
					RenderGraph::Fatal("simulation lane", "a job of the overlapped tail could not be detoured after its call sites were patched");
				static constexpr std::uint8_t kNops[7] = { 0x0F, 0x1F, 0x80, 0x00, 0x00, 0x00, 0x00 };
				REL::safe_write(flip, kNops, sizeof(kNops));
				RenderGraph::Engine::MainTick::SetWaitHook(&WaitHook, &Busy, &IdleJoin);
				::Testing::RegisterExitReport([] { logger::info("{}", StatsLine()); });
				logger::info("[Lane] tail: the Havok step, Ragdoll post physics and lists 5-7 of a lane step run beside the main passes that follow; {} frame-delta reads patched", g_cavesPatched);
				return true;
			}
		}
	}
}
