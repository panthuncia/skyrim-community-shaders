#pragma once

// The engine's textures other plugins use on the side device (ForeignDraws). The side device shares no D3D11 objects with native, so
// each engine texture a plugin binds, views or copies from gets a mirror: a texture both devices use, into which native copies the
// engine texture at the present that runs the plugin's lists. Not the engine's own image, which moves between layouts and versions
// through the frame, and which a plugin's writes must not change.
//
// Engine render target views become the overlay target instead (ForeignDraws). A copy, update or map into an engine texture is dropped.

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
	/** @brief Lists that use a mirror hold it, so it outlives every list that reads it. */
	struct Mirror;
	using MirrorPtr = std::shared_ptr<Mirror>;

	/**
	 * @brief The view of the texture's mirror that matches a_handle. Null when the texture cannot be mirrored (logged once).
	 * a_used gets the mirror. Any thread.
	 */
	ID3D11ShaderResourceView* ShaderResource(SideDevice::Backend& a_side, ID3D11ShaderResourceView* a_handle, MirrorPtr& a_used);

	/** @brief The same for an engine depth stencil view handle. */
	ID3D11DepthStencilView* DepthStencil(SideDevice::Backend& a_side, ID3D11DepthStencilView* a_handle, MirrorPtr& a_used);

	/** @brief A plugin's create on the side device. For an engine texture handle the view is made on its mirror and remembered (UsedBy). */
	HRESULT CreateShaderResourceView(SideDevice::Backend& a_side, ID3D11Resource* a_resource, const D3D11_SHADER_RESOURCE_VIEW_DESC* a_desc,
		ID3D11ShaderResourceView** a_out);

	HRESULT CreateDepthStencilView(SideDevice::Backend& a_side, ID3D11Resource* a_resource, const D3D11_DEPTH_STENCIL_VIEW_DESC* a_desc,
		ID3D11DepthStencilView** a_out);

	/** @brief The mirror's texture for an engine texture a plugin copies from, as ShaderResource. */
	ID3D11Texture2D* Texture(SideDevice::Backend& a_side, ID3D11Resource* a_handle, MirrorPtr& a_used);

	/** @brief The mirror whose side-device texture this is, or null. Cheap when there are none. */
	MirrorPtr OfTexture(const ID3D11Resource* a_sideTexture);

	/** @brief A plugin's list uses a_mirror, so an engine texture made on demand needs its memory. Any thread. */
	void Want(const MirrorPtr& a_mirror);

	/** @brief The mirror that a side-device view belongs to, or null. Cheap when there are none. */
	MirrorPtr UsedBy(const void* a_sideView);

	/**
	 * @brief Native's present, render owner, before the side device runs lists that use a_mirrors: copies the engine textures' current
	 * versions into them after the frame's epochs, then waits until that is on the queue. Skips a texture whose shape changed.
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
