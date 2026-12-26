// Tree LOD: the tree LOD instances DCLF draws in the engine's place.

#include "Features/DrawcallLimitFix/Features/TreeLod/TreeLod.h"
#include "SceneRenderer/Settings/Switches.h"
#include "SceneRenderer/Shading/FrameGlobals.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Globals.h"
#include "Snapshot/EngineReads.h"

#include <cstring>

namespace DCLF::Features::TreeLod
{
	namespace
	{
		Api::FrameGlobalsSlot sunAmbientSlot;  // install

		/**
		 * @brief AmbientColor as BSDistantTreeShader::SetupTechnique (AE 0x1414eca50) writes it: the ambient colour of the sun's NiLight, which
		 * is the fog's original colour on tree LOD in reflections. DCLF's frame start, game side.
		 */
		void CaptureSunAmbient(float* a_out)
		{
			const auto* state = CS_ENGINE_READ(ShaderManagerState, CapturePoint, globals::game::smState);
			auto* sceneNode = state ? state->shadowSceneNode[0] : nullptr;
			const auto* sun = sceneNode ? sceneNode->GetRuntimeData().sunLight : nullptr;
			if (!sun || !sun->light)
				return;
			const auto& ambient = sun->light->GetLightRuntimeData().ambient;
			a_out[0] = ambient.red;
			a_out[1] = ambient.green;
			a_out[2] = ambient.blue;
		}

		void SampleSunAmbient(float (&a_out)[4])
		{
			if (sunAmbientSlot)
				std::memcpy(a_out, &FrameGlobals::Current().features[sunAmbientSlot.first], sizeof(a_out));
		}

		void Install(Api::InstallContext& a_context)
		{
			const auto tint = a_context.RegisterSwitch({ .name = "CS_DCLF_TREE_LOD_TINT", .kind = Api::SwitchKind::Diagnostic, .reduced = Api::SwitchReduced::Never,
				.description = "1: DCLF's tree LOD colour draws write solid magenta, so screen captures find its pixels",
				.after = "CS_DCLF_STAGE_DUMP" });
			debugTint = SwitchEnabled(tint);
			const auto stages = a_context.RegisterSwitch({ .name = "CS_DCLF_TREE_LOD_STAGES", .kind = Api::SwitchKind::Diagnostic, .reduced = Api::SwitchReduced::Never,
				.description = "1: each stage of the main tree LOD draws (depth and colour vertex and pixel stages) stamps the frame; frames a stage missed are logged",
				.after = "CS_DCLF_TREE_LOD_TINT" });
			debugStages = SwitchEnabled(stages);
			a_context.RegisterObjectClass({ .objectClass = Api::ObjectClass::TreeLod });
			sunAmbientSlot = a_context.RegisterFrameGlobals({ .name = "tree LOD sun ambient", .floats = 4, .capture = &CaptureSunAmbient });
			a_context.RegisterFrameConstantRow({ "tree LOD sun ambient", kSunAmbientFrameRow, &SampleSunAmbient });
			RegisterTables(a_context);
			RegisterPasses(a_context);
			RegisterFacesCull(a_context);
			RegisterFamily(a_context);
			RegisterReport(a_context);
		}
	}

	Api::Feature Feature()
	{
		// After Core's scene events, before Core's engine side and observers.
		return { .name = "tree-lod", .install = &Install, .earlyHooks = &InstallHooks, .preflight = &PreflightHooks };
	}
}
