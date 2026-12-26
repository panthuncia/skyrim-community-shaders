#pragma once

#include "RenderGraph/Native/Native.h"
#include "RenderGraph/Port.h"

#include <array>
#include <cstdint>
#include <d3d11.h>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

/**
* @brief Upscaling's own passes on the render graph.
*
* The Upscale anchor's first pass encodes the masks the upscalers take. Streamline's evaluate comes after it. It records the SDK's tags and evaluate on the pass's own command list and
* writes the display pair's colour. The display client then fills what the evaluate did not write: the colour in frames without it, and
* the depth.
* Frame generation's hudless colour is copied at the UI stage's FrameGeneration step, and its inputs (FSR-FG's prepare) are a pass
* of the same step after the copy.
*
* Its textures and clients are declared on variables, so they switch in with the revision that changes them. The hudless colour has
* one texture per format (kHudlessFormats): the one HdrEnabled and the presenter's format choose is at the display size, the others
* one texel. The hudless client follows the chosen format.
* Any setup or record failure is fatal. Render thread throughout. Free of ORG/Vulkan includes.
*/
class UpscalingPasses : public RenderGraph::Port<UpscalingPasses>
{
public:
	static constexpr std::string_view kName = "Upscaling";

	/** @brief The hudless colour's formats, each with its own texture. */
	static constexpr std::array<DXGI_FORMAT, 3> kHudlessFormats{ DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_R10G10B10A2_UNORM };

	/**
	* @brief Which of kHudlessFormats the hudless colour takes. HDR always lands in 10 bits, the HDR10 back buffer FFX subtracts it
	* from. SDR takes the presenter's format. None while the presenter is in the other encoding, or has no format FFX can use.
	*/
	static std::optional<std::uint32_t> HudlessFormatIndex(bool a_hdr, DXGI_FORMAT a_presenterFormat, bool a_presenterHdr10)
	{
		if (a_hdr)
			return 2u;
		if (a_presenterHdr10)
			return std::nullopt;
		for (std::uint32_t i = 0; i < kHudlessFormats.size(); ++i)
			if (kHudlessFormats[i] == a_presenterFormat)
				return i;
		return std::nullopt;
	}

	/**
	* @brief SetupResources. Declares the textures and clients: the first frame revision registers them. A failure is fatal.
	*/
	void Setup();

	/**
	* @brief Whether the frame can run the SDK upscaler: its schedule holds the evaluate pass. After a size or move ends,
	* the upscaler resumes before builds with it switch in. Render thread, from the frame's Begin.
	*/
	bool EvaluateScheduled() const;

	/** @brief The D3D11 handle of the display pair's colour, which the evaluate writes. Null before Setup. */
	ID3D11Texture2D* DisplayColour() const;

	/** @brief The adopted revision's hudless texture, as D3D11 code reads it. Null while that revision has none. */
	ID3D11Texture2D* Hudless() const;

	/**
	* @brief Records the SDK's commands on the native list, a VkCommandBuffer or ID3D12GraphicsCommandList.
	* Images in order: colour in (kMAIN), colour out, depth, motion vectors, the reactive mask, the transparency mask. False when the SDK refused, which is logged once a label.
	*/
	static constexpr std::size_t kEvaluateImages = 6;
	using EvaluateRecord = std::function<bool(void* a_nativeList, std::span<const RenderGraph::Engine::Native::ExternalImageInfo> a_images)>;

	/**
	* @brief a_record runs once, in the evaluate pass's Record, on whichever thread records it.
	* False when the port is not set up or the inputs cannot be imported.
	*/
	bool QueueEvaluate(std::string a_label, EvaluateRecord a_record);

	/** @brief Whether frame generation's inputs pass can be queued: the port is set up. */
	bool RecordsFrameGenInputs() const;

	/**
	* @brief Runs frame generation's inputs pass now, after the hudless copy. a_record runs once, in the pass's Record, on whichever
	* thread records the UI stage. Images in order: depth (kMAIN's, or kMAIN_COPY's when a_depthCopy), motion vectors, hudless.
	* False when the pass cannot run this frame: no graph hudless, an engine target missing, or its build not switched in yet.
	*/
	bool QueueFrameGenInputs(std::string a_label, EvaluateRecord a_record, bool a_depthCopy);

	/** @brief After an evaluate was queued: it writes the display pair's colour, which the display client then leaves alone. */
	bool NoteEvaluated();

	/** @brief The jitter the display client's depth pass samples kMAIN's depth with. */
	void QueueDisplayDepth(float2 a_jitter);

	/** @brief In PerformUpscaling. Runs the anchor when something was queued. */
	void RunUpscale();

	/**
	* @brief Render thread, in a world frame after the upscale's place. With the world smaller than the display or an SDK
	* upscaler: runs the Upscale anchor if RunUpscale did not this frame, so the display pair is filled from kMAIN and depth where
	* nothing upscaled. True when it ran. Otherwise the world has the display's size, and the anchor runs for the copies
	* (Targets::DisplayFill), without Upscaling too.
	*/
	bool RunDisplay();

	/** @brief The steps of one render frame's upscale, kept for the last 256 render frames (Trace, DescribeFrame). */
	enum TraceBit : std::uint32_t
	{
		kTracePostHook = 1u << 0,           // Upscaling::AroundEndOfFrame ran
		kTraceSdkMethod = 1u << 1,          // an SDK upscaler (DLSS, FSR, XeSS) is the frame's method
		kTraceSuspended = 1u << 2,          // the upscaler was suspended
		kTraceEvaluateScheduled = 1u << 3,  // EvaluateScheduled held
		kTracePerformed = 1u << 4,          // PerformUpscaling ran
		kTraceEvaluateReady = 1u << 5,      // the evaluate was queued (EvaluationResult::kReady)
		kTraceEvaluated = 1u << 6,          // NoteEvaluated took it
		kTraceRunUpscale = 1u << 7,         // RunUpscale found work queued
	};

	/** @brief Adds a_bits to the current render frame's trace. Render thread. */
	static void Trace(std::uint32_t a_bits);

	/** @brief One line describing a render frame's trace, for the flicker watch's events. "not traced" when the ring holds another frame. */
	static std::string DescribeFrame(std::uint64_t a_frame);

	/** @brief @return False when nothing was drawn. */
	bool CopyHudless(ID3D11ShaderResourceView* a_source);
	~UpscalingPasses();

	struct Impl;

private:
	friend class RenderGraph::Port<UpscalingPasses>;
	UpscalingPasses();

	std::shared_ptr<Impl> impl;
};
