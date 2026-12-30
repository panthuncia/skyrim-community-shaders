#include "SceneRenderer/Extensions/ShadowViews.h"
#include "SceneRenderer/Extensions/Registry.h"
#include "SceneRenderer/Render/Internal.h"

namespace SceneRenderer::Extensions
{
	static_assert(kShadowEngineModes == Draws::kShadowModeCount && kOcclusionMaps == kOcclusionViews);
	static_assert(static_cast<std::size_t>(Api::OcclusionMap::Sky) == kOcclusionSky &&
				  static_cast<std::size_t>(Api::OcclusionMap::Precipitation) == kOcclusionPrecipitation);

	namespace
	{
		void FillRegistered(OcclusionMapEntry& a_entry, const Api::OcclusionMapContribution& a_map)
		{
			a_entry.registered = true;
			a_entry.technique = a_map.technique;
			a_entry.minRadius = a_map.minRadius;
			a_entry.floorHeight = a_map.floorHeight;
			a_entry.name = a_map.name;
			a_entry.importTarget = a_map.importTarget;
			a_entry.camera = a_map.camera;
		}

		void DeriveShadowOrders(ShadowViewSet& a_set)
		{
			for (std::uint32_t m = 0; m < Draws::kFirstOcclusionMode; ++m)
				a_set.phaseOfMode[m] = SetPhaseOfMode(m);
			a_set.readinessOrder[a_set.readinessCount++] = kSetCaster;
			a_set.readinessOrder[a_set.readinessCount++] = kSetCasterPoint;
			for (std::uint32_t v = 0; v < kOcclusionMaps; ++v) {
				const auto& map = a_set.maps[v];
				a_set.phaseOfMode[Draws::OcclusionModeOf(v)] = map.phase;
				if (!map.registered)
					continue;
				a_set.readinessOrder[a_set.readinessCount++] = map.phase;
			}
			// A focus view belongs to the focus source whatever its host. The others are directional, frustum and parabolic.
			using S = Api::ShadowSource;
			a_set.sourceOf = { { { S::Sun, S::Focus }, { S::Spot, S::Focus }, { S::Point, S::Focus }, { S::Count, S::Focus } } };
			a_set.importOrder = { Api::OcclusionMap::Precipitation, Api::OcclusionMap::Sky };
		}
	}

	void ResolveShadowViews(std::span<const Api::OcclusionMapContribution, kOcclusionMaps> a_maps,
		std::span<const Api::ShadowSourceContribution, kShadowSources> a_sources)
	{
		ShadowViewSet set;
		static_assert(kOcclusionSky == 0 && kOcclusionPrecipitation == 1);
		for (std::size_t v = 0; v < a_maps.size(); ++v) {
			set.maps[v].phase = static_cast<std::uint8_t>(kSetOccluderSky << v);
			set.maps[v].viewBit = Draws::kViewSkyOccluder << v;
			if (a_maps[v].map < Api::OcclusionMap::Count)
				FillRegistered(set.maps[v], a_maps[v]);
		}
		for (std::size_t s = 0; s < a_sources.size(); ++s) {
			if (a_sources[s].source < Api::ShadowSource::Count)
				set.sources[s] = { true, a_sources[s].camera, a_sources[s].lightKept, a_sources[s].frameStart, a_sources[s].focusTargets };
		}
		DeriveShadowOrders(set);
		Detail::resolvedShadowViews = std::move(set);
	}

	void ShadowSourcesFrameStart(std::uint32_t a_frame)
	{
		for (const auto& source : ShadowViewsSet().sources)
			if (source.frameStart)
				source.frameStart(a_frame);
	}
}
