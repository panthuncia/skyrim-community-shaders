// Cloud Shadows: its occlusion cubemap (t25) and self-shadowing input (t26) as frame textures. Callbacks read the feature live.

#include "Features/DrawcallLimitFix/Integrations/CloudShadows/CloudShadows.h"
#include "SceneRenderer/Extensions/IntegrationStatus.h"
#include "Snapshot/CoreFrame.h"
#include "Snapshot/Publication.h"

#include "State.h"

#include "Features/CloudShadows.h"
#include "Features/CloudShadows/CloudShadowsPasses.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"

#include <Render/Runtime/NullViews.h>

namespace DCLF::Integrations::CloudShadows
{
	namespace
	{
		// The occlusion on a frame whose water reflection ran ReflectionsPrepass with the full sky and a climate, while the capture window
		// is current. The faces read only this.
		std::string_view OcclusionId()
		{
			auto& cloudShadows = globals::features::cloudShadows;
			if (!cloudShadows.loaded || !globals::state->activeReflections || !cloudShadows.OcclusionCurrent())
				return {};
			// The sky's mode and climate as the update's capture took them.
			const auto& snapshot = Snapshot::Current();
			const auto* frame = snapshot ? snapshot->Block<::CloudShadows::Block>() : nullptr;
			return frame && Snapshot::Core().fullSky && frame->climate ? CloudShadowsPasses::kOcclusionId : std::string_view{};
		}

		// The main view reads the last copy on any frame while the capture window is current.
		std::string_view StandingOcclusionId()
		{
			auto& cloudShadows = globals::features::cloudShadows;
			return cloudShadows.loaded && cloudShadows.OcclusionCurrent() ? CloudShadowsPasses::kOcclusionId : std::string_view{};
		}

		void Install(Api::InstallContext& a_context)
		{
			a_context.RegisterFrameTexture({ .name = "cloud shadows occlusion", .textureRegister = kCloudOcclusionRegister, .faces = true, .graphResources = { CloudShadowsPasses::kOcclusionId }, .graphId = &OcclusionId, .standingGraphId = &StandingOcclusionId, .declared = org::runtime::NullViewKind::TextureCube });
			// Only the sky's own cloud draws read a self shadow (SkyNative.cpp). The scene renderer's draws read the null cubemap.
			a_context.RegisterFrameTexture({ .name = "cloud shadows self shadow", .textureRegister = kSelfShadowRegister, .faces = true, .declared = org::runtime::NullViewKind::TextureCube });
		}
	}

	Api::Feature Integration()
	{
		return { .name = "cloud shadows", .install = &Install, .status = [] { return FeatureStatus(globals::features::cloudShadows); } };
	}
}
