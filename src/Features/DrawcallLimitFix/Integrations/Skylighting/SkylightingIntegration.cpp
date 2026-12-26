// Skylighting: its probe array (t50), roof coverage (t51, t52) and shadow visibility (t53), frame textures. The render thread's callbacks read the feature live, the sky from the adopted snapshot.

#include "Features/DrawcallLimitFix/Integrations/Skylighting/Skylighting.h"
#include "SceneRenderer/Extensions/IntegrationStatus.h"
#include "Snapshot/CoreFrame.h"
#include "Snapshot/Publication.h"

#include "State.h"

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Features/Skylighting.h"
#include "Features/Skylighting/SkylightingPasses.h"

#include <Render/Runtime/NullViews.h>

namespace DCLF::Integrations::Skylighting
{
	namespace
	{
		// Whether this frame's Prepass updates the volumes: outside the map menu under the full sky.
		bool Updates()
		{
			if (!globals::features::skylighting.loaded || globals::state->isMapMenuOpen)
				return false;
			// The sky's mode as the update's capture took it.
			return Snapshot::Core().fullSky;
		}

		template <const std::string_view& Id>
		std::string_view UpdatedId()
		{
			return Updates() ? Id : std::string_view{};
		}

		// A frame without an update leaves the main view the volumes as the last update left them. The map menu shows another place,
		// so it reads null.
		template <const std::string_view& Id>
		std::string_view StandingId()
		{
			const auto& skylighting = globals::features::skylighting;
			return skylighting.loaded && !globals::state->isMapMenuOpen && skylighting.ProbeVolumesStand() ? Id : std::string_view{};
		}

		// Commits read the published volumes ordered after the update at the Prepass anchor.
		void Install(Api::InstallContext& a_context)
		{
			const auto add = [&]<const std::string_view & Id>(std::string_view a_name, std::uint32_t a_register, org::runtime::NullViewKind a_declared) {
				a_context.RegisterFrameTexture({ .name = a_name, .textureRegister = a_register, .faces = true, .graphResources = { Id }, .graphId = &UpdatedId<Id>, .standingGraphId = &StandingId<Id>, .declared = a_declared });
			};
			add.operator()<SkylightingPasses::kProbeArrayId>("skylighting probes", kProbeArrayRegister, org::runtime::NullViewKind::Texture3D);
			add.operator()<SkylightingPasses::kShadowVisibilityId>("skylighting shadow visibility", kShadowVisibilityRegister, org::runtime::NullViewKind::Texture3D);
			add.operator()<SkylightingPasses::kCoverageId>("skylighting coverage", kCoverageRegister, org::runtime::NullViewKind::Texture3D);
			add.operator()<SkylightingPasses::kZenithId>("skylighting zenith", kZenithRegister, org::runtime::NullViewKind::Texture2D);
		}
	}

	Api::Feature Integration()
	{
		return { .name = "skylighting", .install = &Install, .status = [] { return FeatureStatus(globals::features::skylighting); } };
	}
}
