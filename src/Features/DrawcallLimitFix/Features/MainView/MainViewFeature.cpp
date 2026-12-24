// MainView: the main view's draw passes and the main pass's points (see MainView.h).

#include "Features/DrawcallLimitFix/Features/MainView/MainView.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "RenderGraph/Fatal.h"
#include "SceneRenderer/Extensions/FrameBindings.h"
#include "VanillaBinding.h"

#include <fmt/format.h>

namespace DCLF::Features::MainView
{
	namespace
	{
		std::string_view SceneDepthId()
		{
			const auto id = VanillaBinding::LastSceneDepthId();
			if (auto* view = VanillaBinding::LastSceneDepth(); view && id.empty())
				::RenderGraph::Fatal("DCLF frame textures", fmt::format("t{}, the scene depth, is {}, which is none of its published textures", kSceneDepthRegister, Extensions::DescribeView(view)));
			return id;
		}

		void Install(Api::InstallContext& a_context)
		{
			// The draws the schedule names (no setup, so their place among the registrations changes no order), then the main pass's points.
			RegisterPasses(a_context);
			RegisterPrimaryView(a_context);
			// No view: it is the main view's depth, so the reflection's faces read null.
			const auto ids = VanillaBinding::SceneDepthIds();
			a_context.RegisterFrameTexture({ .name = "scene depth", .textureRegister = kSceneDepthRegister, .graphResources = { ids[0], ids[1], ids[2] }, .graphId = &SceneDepthId });
		}
	}

	Api::Feature Feature()
	{
		return { "main-view", &Install };
	}
}
