// Declarations shared by the simulation lane's files. Internal to src/Simulation.

#pragma once

#include "Simulation/Lane/Lane.h"
#include "Simulation/Step.h"
#include "Utils/AtomicStats.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

namespace Simulation::Lane
{
	namespace detail
	{
		extern bool g_installed;
		using Simulation::detail::g_delta;
		using Simulation::detail::g_realDelta;

		/** @brief The current pass. Main thread. */
		struct Pass
		{
			bool active = false;  // unpaused
			bool lane = false;    // runs the lane step
			float mainGame = 0.0f, mainReal = 0.0f;
			float laneGame = 0.0f, laneReal = 0.0f;
			RE::Main* main = nullptr;
		};
		extern Pass g_pass;
		extern std::atomic<bool> g_chainDecoupled;
		extern bool g_mainOnly;
		extern bool g_overlapPass;
		extern thread_local bool t_inline3D;
		/**
		 * @brief Main thread, at a lane step's end. The texture transforms' index flips here, not in Main::Update, so none flips beside a running step,
		 * whose controllers pick their buffer from it.
		 */
		void TexturesWritten();

		extern std::atomic<std::uint64_t> g_totalPasses, g_totalLane, g_totalMainOnly;

		extern float* g_frameAnimTime;
		extern std::uint32_t* g_complex;
		extern float* g_havokFrameDelta;

		template <class T>
		T Fn(int a_se, int a_ae)
		{
			return reinterpret_cast<T>(REL::RelocationID(a_se, a_ae).address());
		}

		std::uintptr_t At(int a_seFn, std::ptrdiff_t a_seOff, int a_aeFn, std::ptrdiff_t a_aeOff);
		std::uintptr_t InMainUpdate(std::ptrdiff_t a_se, std::ptrdiff_t a_ae, std::ptrdiff_t a_ae17);

		namespace Tail
		{
			extern std::atomic<bool> g_step;
			extern std::atomic<bool> g_outstanding;
			extern std::atomic<std::uint64_t> g_joins;  // stepped after g_outstanding clears
			extern void* g_stages;
			extern bool g_resetSkipped;
			extern float g_laneGame, g_laneReal;
			extern std::uint32_t g_entryWindow;

			enum Job : std::uint32_t
			{
				kGarbage,
				kRefMovement,
				kHavokReset,
				kPollControls,
				kPostProcess,
				kFaceMorphing,
				kPostReset,
				kVmRenderSafe,
				kIo,
				kJobs
			};

			// Bit 31 is the open window, bits 16-30 its number, bits 0-15 the writers in flight. A close names the window it ends, so a copy group that
			// ends on a worker does not close the main thread's next window.
			constexpr std::uint32_t kOpen = 0x80000000u;
			constexpr std::uint32_t kNumberMask = 0x7FFF0000u, kNumberOne = 0x00010000u, kCountMask = 0x0000FFFFu;
			constexpr std::uint32_t kIdMask = kOpen | kNumberMask;
			extern std::atomic<std::uint32_t> g_gate;
			extern thread_local std::uint32_t t_writerDepth;
			extern thread_local bool t_counted;
			extern void (*g_afterWriter)();

			extern std::atomic<int> g_cellScope;
			extern std::uint32_t g_playerHandle;
			extern std::atomic<void (*)(void*)> g_afterRagdolls;
			extern std::atomic<void*> g_afterRagdollsArg;

			/** @brief For the capture and the exit line. */
			struct Stats
			{
				std::atomic<std::uint64_t> steps{ 0 }, joins{ 0 }, joinsWaited{ 0 }, joinWaitNs{ 0 };
				std::atomic<std::uint64_t> longestNs{ 0 };  // a tail's time after the lane pass released it
				std::atomic<std::uint64_t> windows{ 0 }, windowsWaited{ 0 };
				// Writers that entered while a window was open. Must stay 0.
				std::atomic<std::uint64_t> windowBreaches{ 0 };
			};
			extern Stats g_stats;
			extern std::atomic<std::uint64_t> g_releaseNs, g_lastWriterEndNs;

			bool OnMainThread();
			bool InstallBatchQueues();
			bool Finished();

			/** @brief A tail writer's span: it waits while a read window is open, and the window waits for it. */
			class WriterScope
			{
			public:
				WriterScope()
				{
					if (t_writerDepth++ != 0 || !g_outstanding.load(std::memory_order_acquire) || OnMainThread())
						return;
					for (auto s = g_gate.load(std::memory_order_acquire);;) {
						if (s & kOpen) {
							g_gate.wait(s, std::memory_order_acquire);
							s = g_gate.load(std::memory_order_acquire);
							continue;
						}
						if (g_gate.compare_exchange_weak(s, s + 1, std::memory_order_acq_rel, std::memory_order_acquire))
							break;
					}
					t_counted = true;
				}
				~WriterScope()
				{
					if (--t_writerDepth != 0)
						return;
					if (t_counted) {
						t_counted = false;
						g_lastWriterEndNs.store(Util::SteadyNowNs(), std::memory_order_relaxed);
						const auto s = g_gate.fetch_sub(1, std::memory_order_acq_rel) - 1;
						if ((s & kOpen) && (s & kCountMask) == 0)
							g_gate.notify_all();
					}
					// Outside the span, so a reader of what the writer wrote does not hold the read window.
					if (g_afterWriter)
						g_afterWriter();
				}
				WriterScope(const WriterScope&) = delete;
				WriterScope& operator=(const WriterScope&) = delete;
			};

			/** @brief Where the main thread opens a read window, because another plugin writes engine state there that the tail reads. */
			enum class WindowSite : std::uint32_t
			{
				Entry,        // Main::Update's entry to its stage reset, for CBPC's bone writes
				TempEffects,  // the temp effects call (AE +0x8E6) to the capture, for HDT-SMP's bone writes at +0x9DC
				Epilogue      // Main::Update's last call to its return, for IED's and SDS's actor 3D writes
			};

			std::uint32_t OpenWindow(WindowSite a_site);
			void CloseWindow(std::uint32_t a_id = 0);
			void ResumeCellWriter();

			enum Copy : std::uint32_t
			{
				kDeltaCopy,
				kAnimCopy,
				kHavokCopy,
				kStepCopy,
				kStepSizeCopy,
				kCopies
			};
			struct CaveState
			{
				std::uint32_t mainThread = 0;  // +0
				std::uint32_t laneOn = 0;      // +4
				float copies[kCopies]{};       // +8: delta, QFrameAnimTime, the Havok frame delta, the Havok step time, its step size
			};
			static_assert(offsetof(CaveState, mainThread) == 0 && offsetof(CaveState, laneOn) == 4 && offsetof(CaveState, copies) == 8 && sizeof(CaveState) == 8 + 4 * kCopies,
				"CaveCode (LaneTailReads.cpp) writes these offsets into machine code");
			extern CaveState g_cave;
			extern std::uint32_t g_cavesPatched;
			void PatchReads(const void* a_delta, const void* a_anim, const void* a_havok, const void* a_step, const void* a_stepSize);

			bool SpecialPass();

			enum class JoinReason
			{
				LanePass,  // a lane pass's start
				Done,      // a pass's start found the tail done
				Special,   // work that needs the engine to itself: a save, a load, a queued move, a pause, the game's reset or end
				Idle,      // MainTick's idle callbacks found the tail done
				Other      // a test command, a mounted player
			};

			void Join(JoinReason a_reason);

			/**
			 * @brief Main::Update's stage event reset, its first call. It must not clear events a running tail still waits on. The function is detoured,
			 * since plugins replace the call (.NET Script Framework's frame event).
			 */
			struct StageReset
			{
				static void thunk(void* a_stages)
				{
					// The plugins' work at the entry is done.
					if (const auto id = std::exchange(g_entryWindow, 0u))
						CloseWindow(id);
					g_stages = a_stages;
					g_resetSkipped = false;
					if (g_outstanding.load(std::memory_order_acquire)) {
						if (Finished())
							Join(JoinReason::Done);
						else if (SpecialPass())
							Join(JoinReason::Special);
						else {
							g_resetSkipped = true;
							return;
						}
					}
					func(a_stages);
				}
				static inline REL::Relocation<decltype(thunk)> func;
			};

			/** @brief Main thread, in Main::Update. The reset is the one this pass's start left out. */
			inline void JoinAndReset(JoinReason a_reason)
			{
				Join(a_reason);
				if (g_resetSkipped && g_stages) {
					StageReset::func(g_stages);
					g_resetSkipped = false;
				}
			}

			/** @brief At plugin load. Fatal when a hook can't go in. */
			void Install();
		}

		namespace FootIk
		{
			std::uint8_t* PlayerFlag();
		}

		void PlayerMovementAndAnimation();
		void Player3D();
		void EnterLaneTime();
		void LeaveLaneTime();
		void BeginPass();
	}
}
