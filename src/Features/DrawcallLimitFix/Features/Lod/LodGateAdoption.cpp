// Publishing flips on the scene lane, and releasing them on the game thread, in the game half, when a frame installs them.

#include "Features/DrawcallLimitFix/Features/Lod/LodGateComponent.h"
#include "Features/DrawcallLimitFix/Features/Lod/LodGates.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Extensions/CoordinatorComponents.h"
#include "SceneRenderer/Extensions/EngineEvents.h"

namespace DCLF::Features::Lod::Gates
{
	void Adopt(const Api::AdoptionContext& a_context)
	{
		if (a_context.deltas.empty())
			return;
		for (const auto& delta : a_context.deltas)
			LodGates::Flip(static_cast<const GateFlip*>(delta.get())->token);
		// The coordinator must pick up the outcomes the flips posted.
		Extensions::WakeChannel(channel);
	}
}
