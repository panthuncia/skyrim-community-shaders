#pragma once

#include "RenderGraph/Port.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>

#include "Features/Effects11.h"

/**
* @brief Effects11's volumetric rays and sun rays on the render graph.
*
* Their passes run at the PostComposite anchor. A run gate holds each effect's draws, so an effect that is off this
* frame does no work and the recordings are kept. Effects11's Draw* functions decide the frame, then hand it here.
* The five half-size textures are declared on the display size and the rays' toggles, the programs on kMAIN's format and the
* shader cache clears, and the client on its inputs. So a new size, toggle or program switches in
* with a frame revision. Effects11 reads the adopted toggles (raysToggles.Adopted()), and the
* effects drawn are those of the registration the frame's schedule holds (DeclaredClientOf::Held).
* A failed setup or an input the graph cannot read is fatal. A frame kind with no stage for the rays draws none.
* Render thread throughout. Free of ORG/Vulkan includes.
*/
class SunRaysPasses : public RenderGraph::Port<SunRaysPasses>
{
public:
	static constexpr std::string_view kName = "Effects11 rays";

	/** @brief Effects11's SetupResources. Declares the textures, the programs and the client. A failure is fatal. */
	void Setup();

	/**
	* @brief Effects11's ClearShaderCache, before it counts the clear. Resolves the programs' defines again, so the build the clear
	* starts takes CS's common defines as they are now. Before Setup it does nothing.
	*/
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

	/** @brief Draws the volumetric rays this frame, when the registration the frame's schedule holds has them. */
	void VolumetricRays();

	/** @brief As VolumetricRays, with a_passes' constants. Their areas are filled in with the adopted revision's. */
	void SunRays(const std::array<Effects11::SunRaysData, kSunRaysPasses>& a_passes);
	~SunRaysPasses();

	struct Impl;

private:
	friend class RenderGraph::Port<SunRaysPasses>;
	SunRaysPasses();

	/** @brief Observes the frame's inputs, once per frame. A missing input is fatal. */
	void PrepareFrame();

	std::unique_ptr<Impl> impl;
};
