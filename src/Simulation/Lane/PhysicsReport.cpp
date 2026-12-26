// The Havok world split's segment report: the counters of Stats, at each test mark and at exit.

#include "Simulation/Lane/Physics.h"
#include "Simulation/Lane/PhysicsInternal.h"

#include "Simulation/Lane/PhysicsCost.h"

#include <algorithm>
#include <chrono>

namespace Simulation::Physics::detail
{
	void Dump(std::string_view a_why)
	{
		const double seconds = g_segmentTimed ? (std::min)(g_segmentSeconds, kSegmentSeconds) :
		                                        std::chrono::duration<double>(std::chrono::steady_clock::now() - g_segmentStart).count();
		const auto& s = g_stats;
		const auto per = [](std::uint64_t a_ns, std::uint64_t a_n) { return a_n ? a_ns / 1e6 / a_n : 0.0; };
		const auto steps = s.steps.load();
		logger::info(
			"[Physics] segment '{}' ({}; {:.1f} s counted): {} steps ({:.1f}/s), step {:.3f} ms (max {:.3f}), {:.2f} psi steps a step, {} steps with a tail beside; "
			"Cell animations {:.3f} ms ({} jobs), Ragdoll post physics {:.3f} ms ({} jobs); warm starts {} ({:.3f} ms); now: psi step {:.5f} s, step advance {:.5f} s",
			g_segment, a_why, seconds, steps, seconds > 0 ? steps / seconds : 0.0, per(s.stepNs.load(), steps), s.stepMaxNs.load() / 1e6,
			steps ? static_cast<double>(s.psi.load()) / steps : 0.0, s.tailBesideSteps.load(), per(s.cellNs.load(), s.cellJobs.load()), s.cellJobs.load(),
			per(s.ragdollNs.load(), s.ragdollJobs.load()), s.ragdollJobs.load(), s.warm.load(), per(s.warmNs.load(), s.warm.load()), *g_stepSize, *g_frameDelta);
		logger::info(
			"[Physics] segment '{}' input set: {} drives queued, {} replaced, {} direct (no world), {} applied ({:.3f} ms a step), {} dropped, at most {} a step; "
			"{} applied with another step time than the call would have read; step time kept {} times, put back {}; body setters beside a step {}; collision damage entries drained {}; "
			"lane steps {:.3f} s, the steps advanced {:.3f} s, cap raised {} times",
			g_segment, s.queued.load(), s.replaced.load(), s.direct.load(), s.applied.load(), per(s.applyNs.load(), steps), s.dropped.load(), s.setMax.load(),
			s.driveTimeDiffers.load(), s.timeKept.load(), s.timeRestored.load(), s.settersBeside.load(), s.drainEntries.load(), s.laneUs.load() / 1e6,
			s.advanceUs.load() / 1e6, s.capRaised.load());
		logger::info(
			"[Physics] segment '{}' tail ({}): {} passes, {} main-only; {} steps in the tail; their start waited {} times ({:.3f} ms mean, {:.3f} ms max, "
			"{} opened by a join, {} by an idle main thread); player phases {} ({} waited, {:.4f} ms a pass, {:.3f} ms mean, {:.3f} ms max); main ticks {} ({} waited, {:.4f} ms a pass, "
			"{:.3f} ms mean, {:.3f} ms max); the step proper waited for a player phase or tick {} times ({:.3f} ms mean, {:.3f} ms max); Havok reads skipped beside a step {}",
			g_segment, g_tailStep.load() ? "on" : "off: an unchecked Havok plugin is loaded", s.passes.load(), s.mainOnly.load(), s.tailSteps.load(), s.gateWaits.load(),
			per(s.gateNs.load(), s.gateWaits.load()), s.gateMaxNs.load() / 1e6, s.gateAtJoin.load(), s.gateIdle.load(), s.fronts.load(), s.frontWaits.load(),
			per(s.frontWaitNs.load(), s.fronts.load()), per(s.frontWaitNs.load(), s.frontWaits.load()), s.frontWaitMaxNs.load() / 1e6, s.ticks.load(), s.tickWaits.load(),
			per(s.tickWaitNs.load(), s.ticks.load()), per(s.tickWaitNs.load(), s.tickWaits.load()), s.tickWaitMaxNs.load() / 1e6, s.stepStartWaits.load(),
			per(s.stepStartNs.load(), s.stepStartWaits.load()), s.stepStartMaxNs.load() / 1e6, s.quietMisses.load());
		PhysicsCost::Report(g_segment);
		g_segmentDumped = true;
	}
}
