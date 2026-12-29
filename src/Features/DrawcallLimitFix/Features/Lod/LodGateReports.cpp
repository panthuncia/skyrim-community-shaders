// The LOD gates' report lines. GateLines runs on the scene lane, ReleaseLines on the game thread, in the game half.

#include "Features/DrawcallLimitFix/Features/Lod/LodGateComponent.h"

#include "Features/DrawcallLimitFix/Features/Lod/LodGates.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Extensions/CoordinatorComponents.h"
#include "SceneRenderer/Observe/ReportSchedule.h"
#include "SceneRenderer/Observe/Spread.h"
#include "SceneRenderer/Scene/Model/Publication.h"
#include "Utils/AtomicStats.h"

#include <algorithm>
#include <array>
#include <string>

namespace DCLF::Features::Lod::Gates
{
	using Reports::Percentiles;

	void GateLines(const Api::CoordinatorComponentContext& a_context, std::string& a_text)
	{
		auto& state = a_context.State<GateState>();
		auto& s = state.gateStats;
		const auto& lodGates = state.lodGates;
		const std::uint32_t gateHeldOutCount = a_context.VetoCount(Api::kVetoHold);
		if (!s.opened && !s.retiredFlipped && !s.retiredForced && lodGates.empty() && !gateHeldOutCount && !s.unknownOutcomes && !s.keptNotices)
			return;
		// Count what each open gate's pending geometries are waiting for.
		const std::uint64_t now = Util::SteadyNowNs();
		std::uint64_t oldestNs = 0;
		std::uint32_t open = 0, flipped = 0, unmirrored = 0, noIncoming = 0;
		std::uint64_t unclassified = 0, noRecord = 0, unbound = 0, partial = 0;
		std::array<std::uint64_t, kSetWaitReasons> waitingBy{};
		for (const auto& [token, gate] : lodGates) {
			if (gate.state != LodGate::State::Open) {
				++flipped;
				continue;
			}
			++open;
			if (!oldestNs || gate.stampNs < oldestNs)
				oldestNs = gate.stampNs;
			unmirrored += gate.unmirrored;
			noIncoming += gate.incoming.empty() ? 1u : 0u;
			for (auto* geometry : gate.incomingGeometries) {
				const Api::TrackedState entry = a_context.TrackedStateOf(geometry);
				if (!entry.tracked || GeometryReady(geometry, entry, [&](std::uint32_t a_slot) { return a_context.ObservedSlot(a_slot); }))
					continue;
				const std::uint32_t slot = entry.slot != kNoObjectSlot ? entry.slot : entry.layerSlot;
				if (entry.leafWaiting || !entry.classified)
					++unclassified;
				else if (slot == kNoObjectSlot)
					++noRecord;
				else if (entry.waiting)
					++waitingBy[static_cast<std::size_t>(entry.waitWhy)];
				else if (!entry.resident)
					++unbound;
				else
					++partial;
			}
		}
		std::string waiting;
		for (std::size_t why = 0; why < waitingBy.size(); ++why)
			if (waitingBy[why])
				waiting += fmt::format("{}{} {}", waiting.empty() ? "" : ", ", kSetWaits[why].name, waitingBy[why]);
		auto text = fmt::format(
			"[DCLF] LOD gates: {} opened, {} flipped, {} retired flipped, {} forced ({} before their flip), {} outcomes for no gate, {} roots taken "
			"by a later gate, {} roots detached, {} with no incoming root; {} incoming and {} outgoing geometries tagged, {} held out at flips ({} held "
			"out now); request to flip: ms (p50/p95/max) {}, frames (p50/p95/max) {}; now {} open (oldest {:.1f} ms), {} flipped awaiting their "
			"release's outcome; blockers: unmirrored roots {}, unclassified {}, no record {}, not bound {}, waiting ({}), "
			"a phase short or its layer partner {}",
			s.opened, s.flipped, s.retiredFlipped, s.retiredForced, s.forcedOpen, s.unknownOutcomes, s.superseded, s.rootsDetached, s.emptyIncoming, s.taggedIncoming,
			s.taggedOutgoing, s.heldOut, gateHeldOutCount, Percentiles(s.requestToFlipMs), Percentiles(s.requestToFlipFrames), open, GateMs(oldestNs, now), flipped,
			unmirrored, unclassified, noRecord, unbound, waiting.empty() ? "-" : waiting, partial);
		if (noIncoming)
			text += fmt::format("; {} open gates lost every incoming root (waiting for a forced release)", noIncoming);
		text += fmt::format(
			"; reused blocks: {} kept notices, {} geometries released from their "
			"hold-out (committed again), {} outgoing tags dropped before their flip",
			s.keptNotices, s.keptCleared, s.keptUntagged);
		s = {};
		a_text += text;
	}

	void ReleaseLines([[maybe_unused]] std::uint32_t a_frame)
	{
		auto& rs = Releases();
		if (rs.any)
			logger::info(
				"[DCLF] LOD gate releases: {} released, {} refused (forced or unknown by then), {} in a frame before DCLF draws (no claims installed yet); flip to release: ms "
				"(p50/p95/max) {}, frames (p50/p95/max) {}; request to release ms (p50/p95/max) {}",
				rs.released, rs.refused, rs.beforeDrawing, Percentiles(rs.flipToReleaseMs), Percentiles(rs.flipToReleaseFrames),
				Percentiles(rs.requestToReleaseMs));
		logger::info("{}", LodGates::ReportLine(Reports::Interval()));
		rs = {};
	}
}
