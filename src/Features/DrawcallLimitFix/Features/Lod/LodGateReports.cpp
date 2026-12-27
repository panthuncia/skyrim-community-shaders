// The LOD gates' report line, on the scene lane.

#include "Features/DrawcallLimitFix/Features/Lod/LodGateComponent.h"

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Extensions/CoordinatorComponents.h"
#include "Utils/AtomicStats.h"

#include <string>
#include <utility>

namespace DCLF::Features::Lod::Gates
{
	void GateLines(const Api::CoordinatorComponentContext& a_context, std::string& a_text)
	{
		auto& state = a_context.State<GateState>();
		const LodGate* oldest = nullptr;
		std::uint32_t open = 0;
		for (const auto& [token, gate] : state.lodGates) {
			if (gate.state != LodGate::State::Open)
				continue;
			++open;
			if (!oldest || gate.stampNs < oldest->stampNs)
				oldest = &gate;
		}
		const auto stats = std::exchange(state.gateStats, {});
		if (!open && !stats.opened && !stats.flipped && !stats.forced)
			return;
		a_text += fmt::format("[DCLF] LOD gates: {} opened, {} flipped, {} forced; now {} open", stats.opened, stats.flipped, stats.forced, open);
		if (oldest)
			a_text += fmt::format(", the oldest for {:.1f} ms: it waits for {} geometries, {} roots or nodes without a record{}",
				GateMs(oldest->stampNs, Util::SteadyNowNs()), oldest->pending, oldest->unmirrored,
				oldest->incoming.empty() ? ", and has lost every incoming root" : "");
	}
}
