#include "Features/DrawcallLimitFix/Features/Portals/PortalViews.h"
#include "Features/DrawcallLimitFix/Features/Shadows/Local/FocusViews.h"
#include "Features/DrawcallLimitFix/Features/Shadows/Local/LightViews.h"
#include "Features/DrawcallLimitFix/Features/Shadows/Local/Local.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Extensions/ShadowViews.h"

namespace DCLF::Features::Shadows::Local
{
	namespace
	{
		void LightKept(const Api::ShadowLightKept& a_light) { RecordLightViews(a_light.light); }

		/** @brief Main::Update ran the main portal walk before this step was taken. The light contexts carry the step too. */
		void PointFrameStart(std::uint32_t a_frame) { PortalViews::Get().StampMainStep(a_frame); }

		void Install(Api::InstallContext& a_context)
		{
			a_context.RegisterShadowSource({ .source = Api::ShadowSource::Spot, .camera = &LightCamera, .lightKept = &LightKept });
			a_context.RegisterShadowSource({ .source = Api::ShadowSource::Point, .camera = &LightCamera, .lightKept = &LightKept, .frameStart = &PointFrameStart });
			a_context.RegisterShadowSource({ .source = Api::ShadowSource::Focus, .camera = &FocusCamera, .focusTargets = &FocusTargets });
		}
	}

	Api::Feature Feature()
	{
		return { .name = "local shadows", .install = &Install };
	}
}
