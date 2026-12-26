#pragma once

#include "RenderGraph/Port.h"

#include <cstdint>
#include <d3d11.h>
#include <memory>
#include <string_view>

struct Skylighting;

namespace GraphResources
{
	class Texture2D;
}

/**
* @brief Skylighting's per-frame probe update as a compute pass at the Prepass anchor.
*
* The five probe volumes are History textures declared on Skylighting's reset count (Frame/Declare.h): a reset is a new version of
* each, born in the reset state. In an interior cell they are one texel (VolumesExist).
* Every ZENITH_INTERVAL-th map is the top-down zenith capture; the update's run copies it into the published zenith map first.
* The sky occlusion map is a persistent published depth texture that DCLF's shadow epoch draws.
* A run gate holds the group counts, so a frame without an update dispatches nothing.
* Every setup failure is fatal. Render thread throughout. Free of ORG/Vulkan includes.
*/
class SkylightingPasses : public RenderGraph::Port<SkylightingPasses>
{
public:
	static constexpr std::string_view kName = "Skylighting";

	/** @brief The published ids. */
	static constexpr std::string_view kProbeArrayId = "Skylighting::ProbeArray";
	static constexpr std::string_view kShadowVisibilityId = "Skylighting::ShadowVisibility";
	static constexpr std::string_view kCoverageId = "Skylighting::ProbeCoverage";
	static constexpr std::string_view kZenithId = "Skylighting::ZenithOcclusion";
	static constexpr std::string_view kOcclusionId = "Skylighting::Occlusion";
	/** @brief Not published. */
	static constexpr std::string_view kAccumFramesId = "Skylighting::AccumFramesArray";
	static constexpr std::string_view kShadowBitmaskId = "Skylighting::ShadowBitmask";

	/** @brief In UpdateProbesCS's UAV order. */
	enum class Volume : std::uint32_t
	{
		ProbeArray,
		AccumFrames,
		ShadowBitmask,
		ShadowVisibility,
		Coverage,
		Count
	};

	/**
	* @brief At SetupResources, once a session. a_map is the description the occlusion map and the zenith capture take, and
	* a_dsvFormat the format the map's draws were built for.
	*/
	void Setup(const Skylighting& a_feature, const D3D11_TEXTURE2D_DESC& a_map, DXGI_FORMAT a_dsvFormat);

	/** @brief The sky occlusion map. Null before Setup. Its D3D11 texture and depth view are what the shadow engine names a target by. */
	const GraphResources::Texture2D* OcclusionMap() const;

	/** @brief Render thread. Whether the adopted revision has the probe volumes at their size: not while it is an interior cell's. */
	bool VolumesExist() const;

	/** @brief Render thread. Whether this frame's capture may be the zenith one: the graph copies it before the next probe update. */
	bool ZenithReady() const;

	/**
	* @brief Render thread, at Prepass on an updating frame. Without an input the volumes hold this frame.
	* The same run clears the map after the update, for DCLF's next draw.
	* On a zenith frame the same run copies the map into the zenith map before the update.
	*/
	void Update(const Skylighting& a_feature);

	/**
	* @brief Render thread, at Prepass on a frame without a sky, which updates no probes. Clears the occlusion map if no run has yet, so
	* the first update outside need not wait for it.
	*/
	void ClearFirstMap();

	/**
	* @brief Any thread. Raises a_feature's reset count, so the next revision makes new versions of the volumes.
	*/
	void QueueReset(Skylighting& a_feature);
	~SkylightingPasses();

private:
	friend class RenderGraph::Port<SkylightingPasses>;
	SkylightingPasses();

	struct Impl;
	std::unique_ptr<Impl> impl;
};
