#pragma once

#include "RenderGraph/Port.h"

#include <cstddef>
#include <cstdint>
#include <d3d11.h>
#include <memory>
#include <span>
#include <string_view>

/**
* @brief Light Limit Fix's local shadow cache at EarlyPrepass, on the render graph.
*
* Right after the shadow maps are drawn, one pass copies the fresh slices into the cache and another moves the slot data into its
* buffer. A cache with the engine map's resolution takes whole slices through the hardware's copy, where the device can copy depth
* into a colour texture. Otherwise a compute shader copies, taking the minimum of the texels under each of a smaller cache's. The slices are the ones its shadow epoch drew for the local lights' views, and Light Limit Fix
* names them (LightLimitFix::FollowDCLFShadowViews). Both are Persistent, published for DCLF (t102 and t103) and the fog.
* The shader's per-frame values go through the latch and each possible copy is gated, so its recordings stay the same. The whole
* copies are recorded at execution.
*
* The cache follows the frame revisions. It is declared once at setup on EnableLocalShadows,
* LocalShadowResolution, LocalShadowSlots and the engine's shadow map (EngineShadowMap): a new resolution is a new version, adopted
* with its revision (and with a new registration when the kind of copy changes), and it is one texel per slot while the cache is off. A new slot count is a new slice count, a version too (ORG
* array-size versions): its revision waits for graphs built for the new count, then switches them in with it, so it takes a few
* frames longer. The data buffer holds every slot the setting allows, so it never changes.
* Render thread only. Free of ORG/Vulkan includes.
*/
class ORGLocalShadows : public RenderGraph::Port<ORGLocalShadows>
{
public:
	static constexpr std::string_view kName = "LLF local shadows";

	/** @brief The published ids of the slot data (t102) and the cache (t103). */
	static constexpr std::string_view kDataId = "LightLimitFix::LocalShadowData";
	static constexpr std::string_view kCacheId = "LightLimitFix::LocalShadowCache";

	/** @brief LightLimitFix::ENGINE_SHADOW_MAP_SLICES. */
	static constexpr std::uint32_t kMaxCopies = 8;

	struct Copy
	{
		std::uint32_t sourceSlice;
		std::uint32_t targetSlot;
	};

	/** @brief The cache the frame binds. No slots while the cache is off. */
	struct Shape
	{
		std::uint32_t slots = 0;
		std::uint32_t resolution = 0;        // the cache's, square
		DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
		std::uint32_t engineResolution = 0;  // the engine's shadow maps', a power of two times the cache's
		std::uint32_t engineSlices = 0;
		explicit operator bool() const { return slots != 0; }
		friend bool operator==(const Shape&, const Shape&) = default;
	};

	/**
	* @brief Render thread, once at SetupResources. Declares the cache, its client and the data buffer, which follow Light Limit
	* Fix's settings from then on. a_dataStride is sizeof(LightLimitFix::LocalShadowData), a_capacity the most slots the setting
	* allows. A failure is fatal.
	*/
	void Setup(std::uint32_t a_dataStride, std::uint32_t a_capacity);

	/** @brief Render thread. The adopted revision's cache. Empty when inactive, off, or before its client switched in. */
	Shape Adopted() const;

	/**
	* @brief Written into the latch when the anchor runs, for the adopted cache. Copies past kMaxCopies are dropped. Without a call
	* nothing is copied and the slot data stays.
	*/
	void SetFrame(std::span<const Copy> a_copies, std::span<const std::byte> a_data);

	/** @brief t103. Null while Adopted() is empty. */
	ID3D11ShaderResourceView* GetCacheSRV() const;

	/** @brief t102. Null while Adopted() is empty. */
	ID3D11ShaderResourceView* GetDataSRV() const;
	~ORGLocalShadows();

private:
	friend class RenderGraph::Port<ORGLocalShadows>;
	ORGLocalShadows();

	struct Impl;
	std::unique_ptr<Impl> impl;
};
