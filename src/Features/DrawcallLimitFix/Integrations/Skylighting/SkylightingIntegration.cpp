// Skylighting: its probe array (t50), roof coverage (t51, t52) and shadow visibility (t53), frame textures. The render thread's callbacks read the feature live, the sky from the adopted snapshot.

#include "Features/DrawcallLimitFix/Integrations/Skylighting/Skylighting.h"
#include "SceneRenderer/Extensions/IntegrationStatus.h"
#include "Snapshot/CoreFrame.h"
#include "Snapshot/Publication.h"

#include "State.h"

#include "Features/Skylighting.h"
#include "Features/Skylighting/ORGSkylighting.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"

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

		// Persistent textures that Prepass updates: D3D11 ones, or the graph's exports in graph mode.
		template <ID3D11ShaderResourceView* (::Skylighting::*View)() const>
		void* UpdatedView()
		{
			return Updates() ? (globals::features::skylighting.*View)() : nullptr;
		}

		// A frame without an update leaves the main view the volumes as the last update left them. The map menu shows another place,
		// so it reads null.
		template <ID3D11ShaderResourceView* (::Skylighting::*View)() const>
		void* StandingView()
		{
			const auto& skylighting = globals::features::skylighting;
			return skylighting.loaded && !globals::state->isMapMenuOpen && skylighting.ProbeVolumesBound() ? (skylighting.*View)() : nullptr;
		}

		// While the probe update runs on the graph, commits read the published volumes ordered after the update at the Prepass anchor.
		void Install(Api::InstallContext& a_context)
		{
			const auto add = [&]<ID3D11ShaderResourceView* (::Skylighting::*View)() const>(std::string_view a_name, std::uint32_t a_register, std::string_view a_id) {
				a_context.RegisterFrameTexture(
					{ .name = a_name, .textureRegister = a_register, .view = &UpdatedView<View>, .standingView = &StandingView<View>, .graphResources = { a_id } });
			};
			add.operator()<&::Skylighting::ProbeArraySRV>("skylighting probes", kProbeArrayRegister, ORGSkylighting::kProbeArrayId);
			add.operator()<&::Skylighting::ShadowVisibilitySRV>("skylighting shadow visibility", kShadowVisibilityRegister, ORGSkylighting::kShadowVisibilityId);
			add.operator()<&::Skylighting::ProbeCoverageSRV>("skylighting coverage", kCoverageRegister, ORGSkylighting::kCoverageId);
			add.operator()<&::Skylighting::ZenithSRV>("skylighting zenith", kZenithRegister, ORGSkylighting::kZenithId);
		}
	}

	Api::Feature Integration()
	{
		return { .name = "skylighting", .install = &Install, .status = [] { return FeatureStatus(globals::features::skylighting); } };
	}
}
