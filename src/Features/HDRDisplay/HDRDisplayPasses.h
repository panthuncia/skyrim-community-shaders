#pragma once

#include "Features/HDRDisplay.h"
#include "RenderGraph/AnchorPasses.h"
#include "RenderGraph/Port.h"

#include <d3d11.h>
#include <memory>
#include <string>

/**
* @brief HDR Display's output on the render graph.
*
* At the UI stage's HDROutput step, which only ApplyHDR taps: the composite, the copy into kFRAMEBUFFER's slot (the back buffer the
* present copies into the swap chain), and the UI texture's clear.
* A Bink frame's scene clear is a gated dispatch before the composite, since Bink draws into the UI texture and leaves the scene alone.
* For a screenshot asked for with Community Shaders' menu open, the step also composes the scene alone into the clean output, which
* the screenshot copies so it shows no menu.
* The scene, output and UI textures are persistent published twins, which passes name by their slots. They are declared on DisplaySize, so a new display size is a new version of each, adopted with its frame revision.
* The client is declared on DisplaySize, whatever the HDR state, and registered at setup's build. The back buffer is kFRAMEBUFFER's
* slot, which the engine target set holds from Engine::Setup on. The interface draws into the UI texture by its slot
* (Engine::UiTargets). Any failure is fatal. Render thread throughout.
*/
class HDRDisplayPasses : public RenderGraph::Port<HDRDisplayPasses>
{
public:
	static constexpr std::string_view kName = "HDR Display";

	/** @brief At SetupResources, after the textures are declared. A failure is fatal. */
	void Setup();

	/** @brief The textures the graph owns. */
	enum class Texture
	{
		Scene,        // ISHDR's float output
		Output,       // the composite, in the swap chain's format
		Ui,           // the interface, drawn apart
		CleanOutput,  // the scene alone, in the output's format: written only for a screenshot taken with the menu open
		Count
	};

	/**
	* @brief Declares a persistent, published twin on DisplaySize, once a session. A later call (a rebuild) keeps the twin; another
	* format is fatal, since its id is published once.
	*/
	void Declare(Texture a_texture, const D3D11_TEXTURE2D_DESC& a_desc, const char* a_name);

	/** @brief The UI texture's D3D11 export and its view, at the adopted version. Null before it is declared. Render thread. */
	ID3D11Texture2D* UiTexture() const;
	ID3D11RenderTargetView* UiTarget() const;

	/** @brief A declared twin's slot, stable for the session. Empty before it is declared. */
	FrameAnchors::Texture Slot(Texture a_texture) const;

	/**
	* @brief Taps the HDROutput step with this frame's constants: the composite, and its copy into kFRAMEBUFFER's slot. Composes nothing
	* while the UI stage's schedule lags behind the client. A composite that cannot run is fatal.
	* @param a_clearScene Clear the scene to black first, for a movie frame.
	* @param a_clean Also compose the scene without the UI into the clean output, for a screenshot taken with the menu open.
	*/
	void Compose(const HDRDisplay::HDRDataCB& a_constants, bool a_clearScene = false, bool a_clean = false);
	/** @brief The clean output when this frame's Compose wrote it, else empty. A screenshot's source. */
	FrameAnchors::Texture CleanOutputThisFrame() const;

	/**
	* @brief The composite of the scene without the UI, as a pass for another client: frame generation's colour, made before the frame's
	* composite. The client declares the shared constants (Builder::ReadsSharedConstants).
	* @param a_target Written at the display size, in a format that takes unordered access.
	* @param a_latchOffset Where in the client's latch it writes CleanConstants.
	*/
	RenderGraph::AnchorPasses::Dispatch CleanComposite(std::string a_name, FrameAnchors::Texture a_target, std::uint32_t a_latchOffset, std::uint32_t a_gate) const;
	/** @brief The constants of a composite without the UI, for this frame. Render thread. */
	static HDRDisplay::HDRDataCB CleanConstants();
	/** @brief The composite's dispatch size for a_extent pixels along an axis. */
	static std::uint32_t Groups(std::uint32_t a_extent);

	/** @brief Whether this frame's Compose cleared the UI texture, so ClearUIBuffer leaves it alone. Resets the answer. */
	bool TakeUIClear();

	~HDRDisplayPasses();

	struct Impl;

private:
	friend class RenderGraph::Port<HDRDisplayPasses>;
	HDRDisplayPasses();

	std::unique_ptr<Impl> impl;
	bool uiCleared = false;
	std::uint32_t cleanFrame = UINT32_MAX;  // the frame whose Compose wrote the clean output
};
