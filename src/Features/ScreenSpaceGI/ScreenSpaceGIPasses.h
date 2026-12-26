#pragma once

#include "RenderGraph/Port.h"

#include <memory>
#include <string_view>

/**
* @brief Screen Space GI on the render graph.
*
* The chain runs as compute passes at the DeferredPasses anchor. Each dispatch goes through its run gate entry, which the
* commit opens with this frame's group counts, so a kept recording follows the render size.
* Its textures, programs and client follow the frame revisions: the textures the next frame reads
* are declared on the display size and the settings that make them exist, one texel while they do not; the programs on the
* define settings; the client on the shape settings, with the transients made at each registration. The composite's inputs
* are four published slots, which read zero while SSGI is off. A history reset is a gated clear the commit
* opens: on a loading screen, a new version, a new configuration or size, or opening a flat world map (which turns SSGI off).
* Any failure is fatal. Render thread throughout. Free of ORG/Vulkan includes.
*/
class ScreenSpaceGIPasses : public RenderGraph::Port<ScreenSpaceGIPasses>
{
public:
	static constexpr std::string_view kName = "Screen Space GI";

	/** @brief The composite's inputs (t10-t13), published once at setup. */
	static constexpr std::string_view kAoId = "SSGI::CompositeAO";
	static constexpr std::string_view kYId = "SSGI::CompositeIlY";
	static constexpr std::string_view kCoCgId = "SSGI::CompositeIlCoCg";
	static constexpr std::string_view kSpecularId = "SSGI::CompositeSpecular";

	/**
	* @brief Call at SetupResources, once a session. Declares the textures, programs and client. A failure is fatal.
	*/
	void Setup();

	/** @brief Before the frame's DeferredPasses anchor. Takes a queued history reset and notes the engine inputs the client is made for. */
	void Prepass();

	~ScreenSpaceGIPasses();

private:
	friend class RenderGraph::Port<ScreenSpaceGIPasses>;
	ScreenSpaceGIPasses();

	struct Impl;
	std::unique_ptr<Impl> impl;
};
