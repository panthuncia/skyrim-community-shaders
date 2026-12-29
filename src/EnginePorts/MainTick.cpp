#include "EnginePorts/MainTick.h"

#include "Scheduling/EngineTrace.h"
#include "Snapshot/Publication.h"
#include "StallProbe.h"

#include <chrono>
#include <optional>
#include <string>
#include <vector>

namespace RenderGraph::Engine::MainTick
{
	namespace Trace = Scheduling::EngineTrace;

	namespace
	{
		struct Callback
		{
			std::string name;
			std::function<void()> run;
			bool idle = false;  // AddIdle
		};

		struct Ticks
		{
			std::vector<Callback> callbacks;                   // added at plugin load only, so a callback's nested frame may walk it again
			std::size_t firstCount = 0;                        // the AddFirst callbacks at the front
			bool ranAtPassStart = false;                       // RunIdle ran in this update
			std::chrono::steady_clock::time_point lastIdle{};  // the last tick that ran the idle callbacks
		};

		WaitHook g_waitHook = nullptr;
		BusyTest g_busy = nullptr;
		IdleJoin g_idleJoin = nullptr;

		/** @brief Whether this tick runs the idle callbacks. It ends the jobs beside it when they are done or the callbacks were skipped too long. */
		bool IdleTick(Ticks& a_ticks)
		{
			const auto now = std::chrono::steady_clock::now();
			bool idle = !g_busy || !g_busy();
			if (!idle)
				idle = g_idleJoin && g_idleJoin(now - a_ticks.lastIdle >= std::chrono::milliseconds(kIdleStarvedMs));
			if (idle)
				a_ticks.lastIdle = now;
			return idle;
		}

		Ticks& Get()
		{
			static Ticks s_ticks;
			return s_ticks;
		}

		void Run(const Callback& a_callback)
		{
			const StallProbe::SlowScope slow(a_callback.name.c_str());
			const Trace::Scope traced(Trace::Part::Tick, a_callback.name.c_str());
			a_callback.run();
		}

		/** @brief Called only by Main::Update, on the main thread. */
		struct WaitForFrameJobs
		{
			static void thunk()
			{
				// A callback's nested frame reaches the wait again, inside the update that runs the callback.
				static int depth = 0;
				++depth;
				{
					const Trace::Scope traced(Trace::Part::FrameJobWait);
					if (!g_waitHook || !g_waitHook())
						func();
				}
				const StallProbe::Scope probe(StallProbe::CsPart::MainTick);
				auto& ticks = Get();
				// Decided at the first idle callback, after the callbacks before it (the lane's sync point among them).
				std::optional<bool> idle;
				for (const auto& callback : ticks.callbacks) {
					if (callback.idle) {
						if (!idle) {
							// The idle join can wait for the simulation lane's tail.
							const StallProbe::SlowScope slow("main tick: idle join", nullptr, 1000);
							idle = !ticks.ranAtPassStart && IdleTick(ticks);
						}
						if (!*idle)
							continue;
					}
					Run(callback);
				}
				ticks.ranAtPassStart = false;
				if (!--depth)
					Trace::UpdateEnds(::Snapshot::LastGameId());
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		bool Insert(std::string_view a_name, std::function<void()> a_callback, bool a_first, bool a_idle = false)
		{
			auto& ticks = Get();
			static const bool installed = [] {
				stl::detour_thunk<WaitForFrameJobs>(REL::RelocationID(34554, 35409));
				if (!WaitForFrameJobs::func.address())
					return false;
				logger::info("[Main tick] hooked the frame-job wait (Main::Update), the main thread's point after the frame's jobs");
				return true;
			}();
			if (!installed) {
				logger::error("[Main tick] the frame-job wait is not hooked; {} does not run", a_name);
				return false;
			}
			const auto at = a_first ? ticks.callbacks.begin() + static_cast<std::ptrdiff_t>(ticks.firstCount) : ticks.callbacks.end();
			if (a_first)
				++ticks.firstCount;
			ticks.callbacks.insert(at, { std::string(a_name), std::move(a_callback), a_idle });
			return true;
		}
	}

	bool Add(std::string_view a_name, std::function<void()> a_callback)
	{
		return Insert(a_name, std::move(a_callback), false);
	}

	bool AddFirst(std::string_view a_name, std::function<void()> a_callback)
	{
		return Insert(a_name, std::move(a_callback), true);
	}

	bool AddIdle(std::string_view a_name, std::function<void()> a_callback)
	{
		return Insert(a_name, std::move(a_callback), false, true);
	}

	void SetWaitHook(WaitHook a_hook, BusyTest a_busy, IdleJoin a_join)
	{
		g_waitHook = a_hook;
		g_busy = a_busy;
		g_idleJoin = a_join;
	}

	void RunIdle()
	{
		auto& ticks = Get();
		const StallProbe::Scope probe(StallProbe::CsPart::MainTick);
		ticks.lastIdle = std::chrono::steady_clock::now();
		ticks.ranAtPassStart = true;
		for (const auto& callback : ticks.callbacks)
			if (callback.idle)
				Run(callback);
	}

	void WaitForFrameJobsOriginal()
	{
		if (WaitForFrameJobs::func.address())
			WaitForFrameJobs::func();
	}
}
