#pragma once

#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/Port.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string_view>

namespace DirectX
{
	class ScratchImage;
}

/**
* @brief The Screenshot feature's readback on the render graph. One copy pass at the Capture anchor copies the source into a readback buffer, and
* the bytes come back at a later capture point, so the frame never waits.
*
* The clean scene, without the UI, is a copy of kFRAMEBUFFER at the UI stage's FrameGeneration step, which a capture of that frame reads.
* Its texture is one texel until WantCleanScene asks for it. Render thread throughout, except Crop.
*/
class ScreenshotPasses : public RenderGraph::Port<ScreenshotPasses>
{
public:
	static constexpr std::string_view kName = "Screenshot";

	struct Source
	{
		FrameAnchors::Texture texture;
		DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
		const char* description = "(none)";
		std::int32_t cubeFace = -1;  // the face to copy when texture is a cube
		bool frame = true;           // the frame as it is shown, so HDR when HDR is on; false for an engine target
	};

	/** @brief The frame a capture copied. */
	struct Frame
	{
		std::uint32_t present = 0;  // State::frameCount
		std::uint64_t renderFrame = 0;
		std::uint64_t snapshot = 0;
		std::uint32_t rendersOfSnapshot = 0;
		bool repeat = false;
	};

	/** @brief Rows rowPitch bytes apart, in the mapped buffer itself. The buffer is free once every copy of hold is gone. */
	struct Pixels
	{
		std::span<const std::byte> data;
		std::shared_ptr<const void> hold;
		std::uint32_t rowPitch = 0;
		std::uint32_t width = 0;
		std::uint32_t height = 0;
		Frame frame;

		/** @brief Copies the bytes, so the buffer is free at once: a burst's frames come faster than the lane saves them. */
		void Own();
	};

	/** @brief From Poll. Empty data means the capture was lost. */
	using OnPixels = std::function<void(Pixels&&)>;

	void Setup();

	enum class Taken : std::uint8_t
	{
		Yes,
		Busy,        // earlier captures hold the source or every buffer: ask again at a later capture point
		Unsupported  // there is no source to read
	};

	/** @brief At the capture point. a_onPixels runs only after Yes. A burst logs nothing. */
	Taken Capture(const Source& a_source, OnPixels a_onPixels, bool a_burst = false);

	/** @brief The readback buffers to keep from the next source change on, never fewer than before. */
	void SetRing(std::size_t a_buffers);

	/** @brief Whether a capture of a_source would copy at once. Sets the source, so its registration is made at the next revision. */
	bool Ready(const Source& a_source);

	/** @brief Every capture point: takes a waiting capture and delivers finished readbacks. */
	void Poll();

	/** @brief Every capture point: whether a capture or the crop preview wants the clean scene. */
	void WantCleanScene(bool a_wanted);

	/** @brief False until the revision that makes its texture is adopted. */
	bool CleanSceneReady() const;

	/** @brief After the ImageSpace chain, before the UI. Copies nothing before CleanSceneReady. */
	void SnapshotCleanScene();

	bool HasFreshCleanScene() const;

	FrameAnchors::Texture CleanSceneTexture() const;

	/** @brief Any thread. False when the readback does not hold the crop. */
	static bool Crop(const Pixels& a_pixels, std::uint32_t a_x, std::uint32_t a_y, std::uint32_t a_width, std::uint32_t a_height, DXGI_FORMAT a_format,
		DirectX::ScratchImage& a_image);
	~ScreenshotPasses();

private:
	friend class RenderGraph::Port<ScreenshotPasses>;
	ScreenshotPasses();

	/** @brief False without a source, or while captures in flight still use the old one. */
	bool SetSource(const Source& a_source);

	struct Impl;
	std::unique_ptr<Impl> impl;
};
