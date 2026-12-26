#pragma once

#include "Features/HDRDisplay.h"
#include "RenderGraph/Port.h"

#include <d3d11.h>
#include <functional>
#include <memory>

namespace FrameAnchors
{
	class Texture;
}

/**
* @brief HDR Display's output on the render graph.
*
* At the UI stage's HDROutput step, which only ApplyHDR taps: the composite, the copy into kFRAMEBUFFER's slot (the back buffer the
* present copies into the swap chain), and the UI texture's clear.
* A Bink frame's scene clear is a gated dispatch before the composite, since Bink draws into the UI texture and leaves the scene alone.
* While Community Shaders' menu is open, the step also composes the scene alone into the clean output, which a screenshot copies
* so it shows no menu.
* The scene, output and UI textures are persistent published twins exported to D3D11, where HDR Display makes its views. They are
* declared on DisplaySize, so a new display size is a new version of each, adopted with its frame revision.
* The client is declared on DisplaySize, whatever the HDR state, and registered at setup's build. The back buffer is kFRAMEBUFFER's
* slot, which the engine target set holds from Engine::Setup on. The interface draws into the UI texture by its slot
* (Engine::UiTargets). Any failure is fatal. Render thread throughout. Free of ORG/Vulkan includes.
*/
class HDRDisplayPasses : public RenderGraph::Port<HDRDisplayPasses>
{
public:
	static constexpr std::string_view kName = "HDR Display";

	/** @brief At SetupResources. @return Whether the graph path runs. A failure is fatal. */
	bool Setup();

	/** @brief The textures the graph owns. */
	enum class Texture
	{
		Scene,        // ISHDR's float output
		Output,       // the composite, in the swap chain's format
		Ui,           // the interface, drawn apart
		CleanOutput,  // the scene alone, in the output's format: declared with Output, written while the menu is open
		Count
	};

	/**
	* @brief Declares a persistent, exported, published twin on DisplaySize, once a session. A later call (a rebuild) wraps the same
	* twin; another format is fatal, since its id is published once.
	* @return A wrapper of the export's texture only, since HDR Display makes the views. A failure is fatal.
	*/
	Texture2D* MakeTexture(Texture a_texture, const D3D11_TEXTURE2D_DESC& a_desc, const char* a_name);

	/**
	* @brief Render thread, at the frame's start. The adopted version's D3D11 texture when it is not a_current, else null.
	* The caller wraps it and makes its views again. Its reference is the caller's to take (AddRef'd).
	*/
	ID3D11Texture2D* NewExport(Texture a_texture, ID3D11Texture2D* a_current);

	/** @brief Call after the wrappers are gone. The twins stay for the session; the next SetupResources wraps them again. */
	void ReleaseTextures();

	/**
	* @brief The twin's slot, as passes declare it, for its current or its last wrapped D3D11 texture. Empty for any other
	* texture, which must then be imported.
	*/
	FrameAnchors::Texture GraphOf(ID3D11Texture2D* a_texture) const;

	/** @brief A declared twin's slot, stable for the session. Empty before it is declared. */
	FrameAnchors::Texture Slot(Texture a_texture) const;

	/**
	* @brief Taps the HDROutput step with this frame's constants: the composite, and its copy into kFRAMEBUFFER's slot. Composes nothing
	* while the UI stage's schedule lags behind the client. A composite that cannot run is fatal.
	* @param a_clearScene Clear the scene to black first, for a movie frame.
	* @param a_clean Also compose the scene without the UI into the clean output, for a screenshot taken with the menu open.
	*/
	void Compose(const HDRDisplay::HDRDataCB& a_constants, bool a_clearScene = false, bool a_clean = false);
	/**
	* @brief The clean output's D3D11 texture when this frame's Compose wrote it, else null. A screenshot's source: ImportOf gives
	* its graph import.
	*/
	ID3D11Texture2D* CleanOutputThisFrame() const;

	/** @brief Whether this frame's Compose cleared the UI texture, so ClearUIBuffer leaves it alone. Resets the answer. */
	bool TakeUIClear();

	/**
	* @brief The import the registered passes write a_texture through, or null. Readers in other anchors must use it, because a
	* second import of the same image would be a separate graph resource with no ordering after these writes.
	*/
	FrameAnchors::Texture ImportOf(ID3D11Texture2D* a_texture) const;
	~HDRDisplayPasses();

	struct Impl;

private:
	friend class RenderGraph::Port<HDRDisplayPasses>;
	HDRDisplayPasses();

	std::unique_ptr<Impl> impl;
	bool uiCleared = false;
	std::uint32_t cleanFrame = UINT32_MAX;  // the frame whose Compose wrote the clean output
};
