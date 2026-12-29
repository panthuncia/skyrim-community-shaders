#pragma once

#include "Features/HDRDisplay.h"
#include "RenderGraph/AnchorPasses.h"
#include "RenderGraph/Port.h"

#include <d3d11.h>
#include <memory>
#include <string>

/**
* @brief HDR Display's step of the UI stage (HDROutput), which only ApplyHDR taps: the composite, its copy into the back buffer, and the UI
* texture's clear. On a movie's frame the scene is cleared first, since Bink draws into the UI texture. For a screenshot asked for with the
* menu open, the scene is also composed alone. The client is registered whatever the HDR state. Render thread throughout.
*/
class HDRDisplayPasses : public RenderGraph::Port<HDRDisplayPasses>
{
public:
	static constexpr std::string_view kName = "HDR Display";

	/** @brief At SetupResources, after the textures are declared. A failure is fatal. */
	void Setup();

	enum class Texture
	{
		Scene,        // ISHDR's float output
		Output,       // the composite, in the swap chain's format
		Ui,
		CleanOutput,  // the scene alone, for a screenshot taken with the menu open
		Count
	};

	/** @brief Declares a persistent, published texture on DisplaySize, once a session. Another format later is fatal. */
	void Declare(Texture a_texture, const D3D11_TEXTURE2D_DESC& a_desc, const char* a_name);

	/** @brief The UI texture's D3D11 export and its view. Null before it is declared. */
	ID3D11Texture2D* UiTexture() const;
	ID3D11RenderTargetView* UiTarget() const;

	/** @brief A texture's slot, stable for the session. Empty before it is declared. */
	FrameAnchors::Texture Slot(Texture a_texture) const;

	/**
	* @brief Taps the step with this frame's constants. Composes nothing while the UI stage's schedule lags behind the client.
	* @param a_clearScene Clear the scene first, for a movie's frame.
	* @param a_clean Also compose the scene alone into the clean output.
	*/
	void Compose(const HDRDisplay::HDRDataCB& a_constants, bool a_clearScene = false, bool a_clean = false);
	/** @brief The clean output when this frame's Compose wrote it, else empty. */
	FrameAnchors::Texture CleanOutputThisFrame() const;

	/**
	* @brief The composite without the UI as a pass of another client: frame generation's colour. The client declares the shared constants
	* (Builder::ReadsSharedConstants) and writes CleanConstants at a_latchOffset of its latch.
	*/
	RenderGraph::AnchorPasses::Dispatch CleanComposite(std::string a_name, FrameAnchors::Texture a_target, std::uint32_t a_latchOffset, std::uint32_t a_gate) const;
	static HDRDisplay::HDRDataCB CleanConstants();
	/** @brief The composite's groups along an axis of a_extent pixels. */
	static std::uint32_t Groups(std::uint32_t a_extent);

	/** @brief Whether this frame's Compose cleared the UI texture. Resets the answer. */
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
