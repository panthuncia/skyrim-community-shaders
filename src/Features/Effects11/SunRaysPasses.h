#pragma once

#include "RenderGraph/Port.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string_view>

#include "Features/Effects11.h"

/**
* @brief Effects11's volumetric rays and sun rays on the render graph, at the PostComposite anchor.
*
* A run gate holds each effect's draws, so an effect that is off this frame does no work and the recordings are kept. The effects drawn
* are those of the registration the frame's schedule holds. A failed setup or an input the graph cannot read is fatal. A frame kind with
* no stage for the rays draws none. Render thread throughout.
*/
class SunRaysPasses : public RenderGraph::Port<SunRaysPasses>
{
public:
	static constexpr std::string_view kName = "Effects11 rays";

	/** @brief At Effects11's SetupResources. */
	void Setup();

	/** @brief At Effects11's ClearShaderCache, before it counts the clear: the build that starts takes CS's common defines as they are now. */
	void ResolveDefines();

	/** @brief kMAIN's half-res texture size, and the half-res and full dynamic resolution areas. */
	struct Sizes
	{
		std::uint32_t halfTexWidth = 0, halfTexHeight = 0;
		std::uint32_t halfWidth = 0, halfHeight = 0;
		std::uint32_t width = 0, height = 0;

		bool operator==(const Sizes&) const = default;
	};

	static constexpr std::uint32_t kSunRaysPasses = 5;

	void VolumetricRays();

	/** @brief a_passes' areas are filled in with the adopted revision's. */
	void SunRays(const std::array<Effects11::SunRaysData, kSunRaysPasses>& a_passes);
	~SunRaysPasses();

	struct Impl;

private:
	friend class RenderGraph::Port<SunRaysPasses>;
	SunRaysPasses();

	/** @brief Observes the frame's inputs, once per frame. */
	void PrepareFrame();

	std::unique_ptr<Impl> impl;
};
