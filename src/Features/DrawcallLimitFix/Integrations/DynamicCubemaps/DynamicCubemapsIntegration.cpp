// Dynamic Cubemaps: its reflections and environment cubemaps (t30, t31) as frame textures. Their callbacks read the feature live.

#include "Features/DrawcallLimitFix/Integrations/DynamicCubemaps/DynamicCubemaps.h"
#include "SceneRenderer/Extensions/IntegrationStatus.h"

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Features/DynamicCubemaps.h"
#include "Features/DynamicCubemaps/DynamicCubemapsPasses.h"

#include <Render/Runtime/NullViews.h>

namespace DCLF::Integrations::DynamicCubemaps
{
	namespace
	{
		// Which of the two BC6H cubemaps the last frame's PostDeferred picked. Empty when it picked none.
		std::string_view ReflectionsId()
		{
			const auto& dynamicCubemaps = globals::features::dynamicCubemaps;
			return dynamicCubemaps.loaded ? dynamicCubemaps.boundReflectionsId : std::string_view{};
		}

		// The environment cubemap, once it holds a capture.
		std::string_view EnvironmentId()
		{
			const auto& dynamicCubemaps = globals::features::dynamicCubemaps;
			return dynamicCubemaps.loaded && dynamicCubemaps.cubemapValid[0] ? DynamicCubemapsPasses::kEnvBC6HId : std::string_view{};
		}

		void Install(Api::InstallContext& a_context)
		{
			// t30 holds the reflections cubemap while water reflections were active, else the environment one.
			a_context.RegisterFrameTexture({ .name = "dynamic cubemaps reflections", .textureRegister = kReflectionsRegister, .faces = true, .graphResources = { DynamicCubemapsPasses::kEnvReflectionsBC6HId, DynamicCubemapsPasses::kEnvBC6HId }, .graphId = &ReflectionsId, .declared = org::runtime::NullViewKind::TextureCube });
			a_context.RegisterFrameTexture({ .name = "dynamic cubemaps environment", .textureRegister = kEnvironmentRegister, .faces = true, .graphResources = { DynamicCubemapsPasses::kEnvBC6HId }, .graphId = &EnvironmentId, .declared = org::runtime::NullViewKind::TextureCube });
		}
	}

	Api::Feature Integration()
	{
		return { .name = "dynamic cubemaps", .install = &Install, .status = [] { return FeatureStatus(globals::features::dynamicCubemaps); } };
	}
}
