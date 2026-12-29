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
* The five probe volumes are declared on Skylighting's reset count: a reset is a new version of each, born in the reset state. In an
* interior cell they are one texel (VolumesExist).
* DCLF's shadow epoch draws the sky occlusion map. Every ZENITH_INTERVAL-th map is the top-down zenith capture, which the update's run
* first copies into the zenith map. Render thread throughout.
*/
class SkylightingPasses : public RenderGraph::Port<SkylightingPasses>
{
public:
	static constexpr std::string_view kName = "Skylighting";

	// The published ids.
	static constexpr std::string_view kProbeArrayId = "Skylighting::ProbeArray";
	static constexpr std::string_view kShadowVisibilityId = "Skylighting::ShadowVisibility";
	static constexpr std::string_view kCoverageId = "Skylighting::ProbeCoverage";
	static constexpr std::string_view kZenithId = "Skylighting::ZenithOcclusion";
	static constexpr std::string_view kOcclusionId = "Skylighting::Occlusion";
	// Not published.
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
	* @brief a_map is the description the occlusion map and the zenith capture take, and a_dsvFormat the format the map's draws were
	* built for.
	*/
	void Setup(const Skylighting& a_feature, const D3D11_TEXTURE2D_DESC& a_map, DXGI_FORMAT a_dsvFormat);

	/** @brief Null before Setup. DCLF's shadow epoch names the target by its D3D11 texture and depth view. */
	const GraphResources::Texture2D* OcclusionMap() const;

	/** @brief Whether the adopted revision has the probe volumes at their size. */
	bool VolumesExist() const;

	/** @brief Whether this frame's capture may be the zenith one. */
	bool ZenithReady() const;

	/**
	* @brief At Prepass on an updating frame. The same run copies a zenith frame's map before the update, and clears the map after it for
	* DCLF's next draw.
	*/
	void Update(const Skylighting& a_feature);

	/**
	* @brief At Prepass on a frame that updates no probes. Clears the occlusion map if no run has yet, so the first update outside need not
	* wait for it.
	*/
	void ClearFirstMap();

	/** @brief Raises a_feature's reset count, so the next revision makes new versions of the volumes. */
	void QueueReset(Skylighting& a_feature);
	~SkylightingPasses();

private:
	friend class RenderGraph::Port<SkylightingPasses>;
	SkylightingPasses();

	struct Impl;
	std::unique_ptr<Impl> impl;
};
