// The LOD gates' report line, on the scene lane.

#include "Features/DrawcallLimitFix/Features/Lod/LodGateComponent.h"

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Scene/Model/Publication.h"
#include "Utils/AtomicStats.h"

#include <string>
#include <utility>

namespace DCLF::Features::Lod::Gates
{
	void GateLines(const Api::CoordinatorComponentContext& a_context, std::string& a_text)
	{
		auto& state = a_context.State<GateState>();
		std::uint64_t oldestNs = 0;
		std::uint32_t open = 0;
		for (const auto& [token, gate] : state.lodGates) {
			if (gate.state != LodGate::State::Open)
				continue;
			++open;
			if (!oldestNs || gate.stampNs < oldestNs)
				oldestNs = gate.stampNs;
		}
		const auto stats = std::exchange(state.gateStats, {});
		if (!open && !stats.opened && !stats.flipped && !stats.forced)
			return;
		a_text += fmt::format("[DCLF] LOD gates: {} opened, {} flipped, {} forced; now {} open, the oldest {:.1f} ms",
			stats.opened, stats.flipped, stats.forced, open, GateMs(oldestNs, Util::SteadyNowNs()));
	}
}
