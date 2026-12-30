#include "Features/DrawcallLimitFix/Features/Portals/PortalViews.h"
#include "Features/DrawcallLimitFix/Features/Shadows/Engine/Engine.h"
#include "Features/DrawcallLimitFix/Features/Shadows/Local/FocusViews.h"
#include "Features/DrawcallLimitFix/Features/Shadows/Local/LightViews.h"
#include "Features/DrawcallLimitFix/Features/Shadows/Shadows.h"
#include "Features/DrawcallLimitFix/Features/Shadows/Sun/SunViews.h"
#include "SceneRenderer/Extensions/ShadowViews.h"

#include "Deferred.h"

namespace DCLF::Features::Shadows
{
	namespace
	{
		// t98: DirectionalShadowLights, one Deferred::DirectionalShadowLightData.
		constexpr std::uint32_t kShadowLightRegister = 98;

		std::span<const std::byte> ShadowLight()
		{
			return std::as_bytes(std::span(&Deferred::LastDirectionalShadowLightData(), 1));
		}

		/** @brief Main::Update ran the main portal walk before this step was taken. The light contexts carry the step too. */
		void PointFrameStart(std::uint32_t a_frame) { PortalViews::Get().StampMainStep(a_frame); }

		void Install(Api::InstallContext& a_context)
		{
			Engine::RegisterPasses(a_context);
			Engine::InstallCasterHooks();
			a_context.RegisterShadowSource({ .source = Api::ShadowSource::Sun, .camera = &Sun::SunCamera });
			a_context.RegisterShadowSource({ .source = Api::ShadowSource::Spot, .camera = &Local::LightCamera });
			a_context.RegisterShadowSource({ .source = Api::ShadowSource::Point, .camera = &Local::LightCamera, .frameStart = &PointFrameStart });
			a_context.RegisterShadowSource({ .source = Api::ShadowSource::Focus, .camera = &Local::FocusCamera, .focusTargets = &Local::FocusTargets });
			a_context.RegisterFrameData({ .name = "directional shadow light", .textureRegister = kShadowLightRegister, .stride = sizeof(Deferred::DirectionalShadowLightData), .elements = 1, .contents = &ShadowLight });
		}
	}

	Api::Feature Feature()
	{
		return { .name = "shadows", .install = &Install, .preflight = &Engine::PreflightCasterHooks };
	}
}
