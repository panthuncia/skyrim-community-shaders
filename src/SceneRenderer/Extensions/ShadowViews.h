#pragma once

#include "SceneRenderer/Api/ShadowViews.h"
#include "SceneRenderer/Settings/Toggles.h"

#include "RE/N/NiFrustum.h"
#include "RE/N/NiTransform.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <utility>

struct ID3D11Texture2D;
struct ID3D11DepthStencilView;

namespace org
{
	class ExternalTextureResource;
}

namespace RE
{
	class BSShadowLight;
	class NiAVObject;
	class NiCamera;
	class BSShaderAccumulator;
}

namespace DCLF::ShadowCameras
{
	struct Camera;
}

namespace SceneRenderer::Api
{
	// For an ImportedTexture map. A graph-owned target also gives its graph resource, which the shadow epoch declares instead of
	// importing again.
	class OcclusionTargetImport
	{
	public:
		bool supplied = false;
		ID3D11Texture2D* texture = nullptr;
		ID3D11DepthStencilView* view = nullptr;
		std::shared_ptr<org::ExternalTextureResource> graph;
	};

	// What a map's technique reads of the walked object. The nearest fade node's BSX flags are only walked when asked for.
	class OccluderLeaf
	{
	public:
		std::uint64_t flags = 0;    // BSShaderProperty::flags
		bool alphaTesting = false;  // NiAlphaProperty::GetAlphaTesting
		bool referenced = false;    // its node has a reference
									// Of the nearest fade node above the object, or -1.
		std::int32_t NearestFadeNodeBsx() const { return nearestFadeBsx(*this); }

		// What NearestFadeNodeBsx walks.
		const void* scene = nullptr;
		const void* records = nullptr;
		std::int32_t (*nearestFadeBsx)(const OccluderLeaf& a_leaf) = nullptr;
	};

	// Leave it invalid when the view is not set up.
	class OcclusionCamera
	{
	public:
		bool valid = false;
		RE::NiTransform world{};
		RE::NiFrustum frustum{};
		std::array<float, 4> port{};  // NiRect<float>: left, right, top, bottom
	};

	class ShadowLightKept
	{
	public:
		const RE::BSShadowLight* light = nullptr;
		std::uint32_t sceneFrame = 0;  // of the selection
	};

	// A view's light, descriptor and scene frame. The source answers with DCLF's camera, or null, and for a focus view the target's node.
	class ShadowSourceCamera
	{
	public:
		const RE::BSShadowLight* light = nullptr;
		std::uint32_t descriptor = 0;
		std::uint32_t sceneFrame = 0;
		const DCLF::ShadowCameras::Camera* camera = nullptr;
		const RE::NiAVObject* focusTarget = nullptr;
	};

	// Target i is marked with stencil i + 1.
	class ShadowFocusTargets
	{
	public:
		static constexpr std::uint32_t kMax = 4;  // the shadow mask's FocusShadowMapProj slots
		std::uint32_t sceneFrame = 0;
		std::uint32_t count = 0;
		std::array<const RE::NiAVObject*, kMax> targets{};
	};
}

namespace SceneRenderer::Extensions
{
	inline constexpr std::size_t kOcclusionMaps = static_cast<std::size_t>(Api::OcclusionMap::Count);
	inline constexpr std::size_t kShadowSources = static_cast<std::size_t>(Api::ShadowSource::Count);
	// Plain, clamped and paraboloid, then one per map. Both counts are checked where they are defined.
	inline constexpr std::size_t kShadowEngineModes = 3 + kOcclusionMaps;
	inline constexpr std::size_t kShadowViewKinds = 4;

	struct OcclusionMapEntry
	{
		bool registered = false;
		const bool* available = nullptr;  // read whenever the map is
		std::uint8_t phase = 0;
		std::uint32_t viewBit = 0;
		std::uint32_t (*technique)(const Api::OccluderLeaf&) = nullptr;  // per walked entry
		bool minRadius = false;                                          // kCullMinRadius
		float (*floorHeight)() = nullptr;                                // null means no floor
		Api::OcclusionTarget target = Api::OcclusionTarget::EngineMask;
		std::string list, report, targetName;  // owned here
		void (*importTarget)(Api::OcclusionTargetImport&) = nullptr;
		void (*camera)(Api::OcclusionCamera&) = nullptr;
	};
	struct ShadowSourceEntry
	{
		bool registered = false;
		void (*camera)(Api::ShadowSourceCamera&) = nullptr;
		void (*lightKept)(const Api::ShadowLightKept&) = nullptr;
		void (*frameStart)(std::uint32_t) = nullptr;
		void (*focusTargets)(Api::ShadowFocusTargets&) = nullptr;  // Focus only
	};
	struct ShadowViewSet
	{
		std::array<OcclusionMapEntry, kOcclusionMaps> maps;
		std::array<ShadowSourceEntry, kShadowSources> sources;
		// Each mode's set phase. 0 for a map nobody takes.
		std::array<std::uint8_t, kShadowEngineModes> phaseOfMode{};
		// The phases the set decision tests readiness for, in order: casters first, then the registered maps in slot order.
		std::array<std::uint8_t, 2 + kOcclusionMaps> readinessOrder{};
		std::uint32_t readinessCount = 0;
		// The source an engine view draws for, by kind and whether it is a focus view. Count means DCLF has no camera for it.
		std::array<std::array<Api::ShadowSource, 2>, kShadowViewKinds> sourceOf{};
		std::array<Api::OcclusionMap, kOcclusionMaps> importOrder{};  // of the map targets
	};

	namespace Detail
	{
		inline ShadowViewSet resolvedShadowViews;
	}

	inline const ShadowViewSet& ShadowViewsSet() { return Detail::resolvedShadowViews; }
	inline const OcclusionMapEntry& OcclusionMapOf(std::uint32_t a_map) { return ShadowViewsSet().maps[a_map]; }
	// Whether DCLF's pass clears a_map before it draws it. The engine's mask target needs it: RenderMask, which would clear it, does not
	// run. A map in a feature's own texture is cleared by its feature.
	inline bool ClearsOcclusionMap(std::uint32_t a_map)
	{
		return a_map < kOcclusionMaps && OcclusionMapOf(a_map).registered && OcclusionMapOf(a_map).target == Api::OcclusionTarget::EngineMask;
	}
	inline const ShadowSourceEntry& ShadowSourceOf(Api::ShadowSource a_source) { return ShadowViewsSet().sources[static_cast<std::size_t>(a_source)]; }
	// Render thread. Null for an unregistered source.
	inline const DCLF::ShadowCameras::Camera* SourceCamera(Api::ShadowSource a_source, Api::ShadowSourceCamera& a_request)
	{
		if (const auto& source = ShadowSourceOf(a_source); source.camera)
			source.camera(a_request);
		return a_request.camera;
	}
	// Render thread. None when the Focus source lists none.
	inline void FocusTargets(Api::ShadowFocusTargets& a_targets)
	{
		a_targets.count = 0;
		if (const auto& source = ShadowSourceOf(Api::ShadowSource::Focus); source.focusTargets)
			source.focusTargets(a_targets);
		a_targets.count = (std::min)(a_targets.count, Api::ShadowFocusTargets::kMax);
	}
	void ResolveShadowViews(std::span<const Api::OcclusionMapContribution, kOcclusionMaps> a_maps,
		std::span<const Api::ShadowSourceContribution, kShadowSources> a_sources);
	// Game half, once per frame, in source order.
	void ShadowSourcesFrameStart(std::uint32_t a_frame);

	// Whether DCLF draws occlusion map a_map. The available flag comes from Skylighting, whose hook drives both maps.
	inline bool OcclusionOn(std::uint32_t a_map)
	{
		if (a_map >= kOcclusionMaps)
			return false;
		const auto& map = OcclusionMapOf(a_map);
		return map.registered && *map.available;
	}
}
