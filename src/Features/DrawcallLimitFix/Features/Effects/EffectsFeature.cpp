// The Effects feature's entry. Registers its object classes, the Effect port, write hooks and diagnostics.

#include "Features/DrawcallLimitFix/Features/Effects/EffectDescriptors.h"
#include "Features/DrawcallLimitFix/Features/Effects/Effects.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Globals.h"
#include "Snapshot/EngineReads.h"

#include <cstring>

namespace DCLF::Features::Effects
{
	namespace
	{
		/**
		 * @brief The world scene node's "Weather" child, or null. The engine makes it once with the scene graph and keeps it for the
		 * session. It holds the precipitation geometries (Features/Precipitation draws them) and the 3D of the weathers' visual
		 * effects (Sky::currentReferenceEffect and lastReferenceEffect, art such as camera-attached fluff or ash), which the main
		 * cull draws as any effect. No other engine reference names the node, so it is found by name among the scene node's few
		 * children.
		 */
		RE::NiNode* WeatherNode()
		{
			const auto* state = CS_ENGINE_READ(ShaderManagerState, CapturePoint, globals::game::smState);
			auto* sceneNode = state ? state->shadowSceneNode[0] : nullptr;
			if (!sceneNode)
				return nullptr;
			for (const auto& child : sceneNode->GetChildren()) {
				auto* node = child ? child->AsNode() : nullptr;
				if (node && node->name.c_str() && std::strcmp(node->name.c_str(), "Weather") == 0)
					return node;
			}
			return nullptr;
		}

		/** @brief Game thread, every update and at each category capture: the effects' own category roots. */
		void GatherRoots(Api::CategoryRootSink& a_sink)
		{
			a_sink.Add(WeatherNode());
		}

		void Install(Api::InstallContext& a_context)
		{
			// Blended effects draw in the forward epoch. Opaque effects and decals draw in the G-buffer.
			// The Weather node's effects are tracked as a category's: its precipitation is refused there (an emitter) and drawn
			// by Features/Precipitation.
			a_context.RegisterObjectClass({ .objectClass = Api::ObjectClass::Effect, .categoryRoots = &GatherRoots });
			a_context.RegisterObjectClass({ .objectClass = Api::ObjectClass::OpaqueEffect });
			// Must register after the object class.
			RegisterPort(a_context);
			RegisterPrograms(a_context);
			RegisterFrame(a_context);
			RegisterReport(a_context);
			// Must install after Core's Lighting write hooks.
			InstallWrites();
		}
	}

	Api::Feature Feature()
	{
		return { "effects", &Install };
	}
}
