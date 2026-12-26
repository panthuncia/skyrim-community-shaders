// The simulation lane's 10 s window line.

#include "Simulation/Lane/Lane.h"
#include "Simulation/Lane/LaneInternal.h"

#include <algorithm>
#include <chrono>

namespace Simulation::Lane
{
	using namespace detail;

	namespace detail
	{
		void LogWindow()
		{
			const auto now = std::chrono::steady_clock::now();
			const double seconds = std::chrono::duration<double>(now - g_window.start).count();
			if (seconds < 10.0)
				return;
			const auto& w = g_window;
			const double lane = (std::max<double>)(static_cast<double>(w.lanePasses), 1.0);
			const double mainOnly = (std::max<double>)(static_cast<double>(w.mainOnly), 1.0);
			logger::info(
				"[Lane] window: {} Hz; {:.1f} passes/s, {:.1f} lane steps/s, {:.1f} main-only/s; lane step {:.2f} ms game, {:.2f} ms real; pass {:.2f} ms; "
				"lane pass {:.2f} ms, main-only pass {:.2f} ms, longest {:.2f} ms; lane pass CPU {:.2f}, present wait {:.2f}, frame-job wait {:.2f}, player first {:.2f} + {:.2f} ms; "
				"main-only pass CPU {:.2f}, present wait {:.2f}, frame-job wait {:.2f} ms",
				GetRate(), w.passes / seconds, w.lanePasses / seconds, w.mainOnly / seconds,
				1000.0 * w.laneGame / lane, 1000.0 * w.laneReal / lane, 1000.0 * w.mainReal / (std::max<double>)(static_cast<double>(w.passes), 1.0),
				w.lanePassMs / lane, w.mainPassMs / mainOnly, w.longestMs, w.laneCpuMs / lane, w.lanePresentMs / lane, w.laneJobWaitMs / lane, w.lanePlayerMs / lane, w.laneMoveAnimMs / lane,
				w.mainCpuMs / mainOnly, w.mainPresentMs / mainOnly, w.mainJobWaitMs / mainOnly);
			g_window = {};
			g_window.start = now;
		}
	}
}
