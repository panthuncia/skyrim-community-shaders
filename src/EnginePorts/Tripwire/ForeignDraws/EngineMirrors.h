#pragma once

// The engine's textures on the side device. A texture a plugin binds, views or copies from gets a mirror that both devices use. Native copies
// the engine texture into it at the present that runs the plugin's lists. The engine's own image can't be shared: it moves between layouts
// and versions through the frame, and plugins must not change it.

#include <d3d11.h>
#include <winrt/base.h>

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace RenderGraph::Engine::Tripwire::ForeignDraws::SideDevice
{
	class Backend;
}

namespace RenderGraph::Engine::Tripwire::ForeignDraws::EngineMirrors
{
	/** @brief Held by every list that reads it. */
	struct Mirror;
	using MirrorPtr = std::shared_ptr<Mirror>;

	/** @brief The view on the mirror that matches a_handle, with the mirror in a_used. Null when it cannot be mirrored (logged once). Any thread. */
	ID3D11ShaderResourceView* ShaderResource(SideDevice::Backend& a_side, ID3D11ShaderResourceView* a_handle, MirrorPtr& a_used);

	/** @brief The same for an engine depth stencil view handle. */
	ID3D11DepthStencilView* DepthStencil(SideDevice::Backend& a_side, ID3D11DepthStencilView* a_handle, MirrorPtr& a_used);

	/** @brief A plugin's create on the side device. For an engine texture handle the view is made on its mirror and remembered (UsedBy). */
	HRESULT CreateShaderResourceView(SideDevice::Backend& a_side, ID3D11Resource* a_resource, const D3D11_SHADER_RESOURCE_VIEW_DESC* a_desc,
		ID3D11ShaderResourceView** a_out);

	HRESULT CreateDepthStencilView(SideDevice::Backend& a_side, ID3D11Resource* a_resource, const D3D11_DEPTH_STENCIL_VIEW_DESC* a_desc,
		ID3D11DepthStencilView** a_out);

	/** @brief The mirror's texture for an engine texture a plugin copies from. */
	ID3D11Texture2D* Texture(SideDevice::Backend& a_side, ID3D11Resource* a_handle, MirrorPtr& a_used);

	/** @brief The mirror with this side-device texture, or null. Cheap when there are none. */
	MirrorPtr OfTexture(const ID3D11Resource* a_sideTexture);

	/** @brief The engine texture whose mirror a side-device view is on, or null. Any thread. */
	winrt::com_ptr<ID3D11Texture2D> EngineTextureOf(const ID3D11ShaderResourceView* a_sideView);

	/** @brief A plugin's list uses a_mirror, so an engine texture made on demand needs its memory. Any thread. */
	void Want(const MirrorPtr& a_mirror);

	/** @brief The mirror a side-device view is on, or null. Cheap when there are none. */
	MirrorPtr UsedBy(const void* a_sideView);

	/**
	 * @brief At the present, render owner, before lists that use a_mirrors run: copies the engine textures into them and waits until that is on the
	 * queue. Skips a texture whose shape changed.
	 */
	void Refresh(std::span<const MirrorPtr> a_mirrors);

	/** @brief The present: lets go of the views plugins made and released since. */
	void DropUnheldViews();

	/** @brief Around the side device's use on its immediate context (D3D11On12 acquires and releases them). */
	void BeginUse(SideDevice::Backend& a_side, std::span<const MirrorPtr> a_mirrors);
	void EndUse(SideDevice::Backend& a_side, std::span<const MirrorPtr> a_mirrors);

	/** @brief For the test harness. Any thread. */
	std::uint64_t Copies();

	void AddUnique(std::vector<MirrorPtr>& a_list, const MirrorPtr& a_mirror);
}
