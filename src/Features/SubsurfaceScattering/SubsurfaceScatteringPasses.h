#pragma once

#include "RenderGraph/Port.h"

#include <d3d11.h>
#include <functional>
#include <memory>

/**
* @brief Subsurface Scattering on the render graph at DeferredPasses.
*
* Separable mode extracts diffuse, then blurs horizontally into a temporary and vertically back into the main target.
* Burley mode clears, extracts masked pixels, and blurs them back. The engine targets are imported.
* The commit latches the constants and opens the gate only on frames with skin.
* The working textures are declared on the display size, the programs and the client on SSMode, so a change switches in with a
* frame revision. Any failure is fatal. Render thread throughout. Free of ORG/Vulkan includes.
*/
class SubsurfaceScatteringPasses : public RenderGraph::Port<SubsurfaceScatteringPasses>
{
public:
	static constexpr std::string_view kName = "Subsurface Scattering";

	/**
	* @brief At SetupResources, once a session. The client is registered at setup's build, so every frame has it.
	* A failure is fatal.
	*/
	void Setup(const D3D11_TEXTURE2D_DESC& a_desc);

	/**
	* @brief At DrawSSS, after the anchor ran. Logs the first frame that ran no passes.
	*/
	void AfterDeferredPasses();

	/** @brief The client's commit, on the render thread: this frame's DeferredPasses ran the passes. */
	void NoteRan();
	~SubsurfaceScatteringPasses();

private:
	friend class RenderGraph::Port<SubsurfaceScatteringPasses>;
	SubsurfaceScatteringPasses();

	struct Impl;
	std::unique_ptr<Impl> impl;
};
