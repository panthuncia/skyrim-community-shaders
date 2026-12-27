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
* @brief The Screenshot feature's GPU readback on the render graph.
*
* One copy pass at the Capture anchor copies the source into a readback buffer. It is recorded at execution from the capture its
* run stored, so a kept recording needs nothing new. The bytes come back at a later capture point and the frame never waits.
* A capture the graph cannot take yet is asked for again at a later capture point.
* The pre-UI clean scene is a graph copy too: at the UI stage's FrameGeneration step, after the post chain and before the UI, kFRAMEBUFFER
* is copied into a graph texture that a capture of that frame then reads.
* The texture and its client are declared once, at setup. Both follow DisplaySize and HdrEnabled, and the texture is one texel until
* WantCleanScene asks for it.
* Render thread throughout, except Crop.
*/
class ScreenshotPasses : public RenderGraph::Port<ScreenshotPasses>
{
public:
	static constexpr std::string_view kName = "Screenshot";

	/** @brief What a capture copies, at its adopted version's size. Empty for no source. */
	struct Source
	{
		FrameAnchors::Texture texture;
		DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
		const char* description = "(none)";
		std::int32_t cubeFace = -1;  // the face to copy when texture is a cube
		bool frame = true;           // the frame as it is shown, so HDR when HDR is on. False for an engine target asked for by number.
	};

	/** @brief The frame a capture copied: its Present (State::frameCount), render frame and snapshot. */
	struct Frame
	{
		std::uint32_t present = 0;
		std::uint64_t renderFrame = 0;
		std::uint64_t snapshot = 0;
		std::uint32_t rendersOfSnapshot = 0;
		bool repeat = false;
	};

	/** @brief Rows rowPitch bytes apart, in the mapped readback buffer itself. The buffer is taken again once every copy of hold is gone. */
	struct Pixels
	{
		std::span<const std::byte> data;
		std::shared_ptr<const void> hold;
		std::uint32_t rowPitch = 0;
		std::uint32_t width = 0;
		std::uint32_t height = 0;
		Frame frame;

		/** @brief Copies the bytes, so the buffer is free at once. For a burst, whose frames come faster than the lane saves them. */
		void Own();
	};

	/** @brief Called on the render thread from Poll. Empty data means the capture was lost: its copy never ran or its readback failed. */
	using OnPixels = std::function<void(Pixels&&)>;

	/** @brief At SetupResources. A failure is fatal. */
	void Setup();

	enum class Taken : std::uint8_t
	{
		Yes,
		Busy,        // earlier captures still hold the source or every buffer: ask again at a later capture point
		Unsupported  // there is no source to read
	};

	/** @brief At the capture point. a_onPixels runs from a later Poll once the GPU copy is done, only after Yes. A burst (a_burst) logs nothing. */
	Taken Capture(const Source& a_source, OnPixels a_onPixels, bool a_burst = false);

	/** @brief The readback buffers to keep from the next source change on (never fewer than before). A burst asks for one per frame in flight. */
	void SetRing(std::size_t a_buffers);

	/**
	* @brief Whether a capture of a_source would copy at once into a free buffer, with the ring SetRing asked for. It sets the source,
	* so the registration for it is made at the next revision. A burst starts only when it is.
	*/
	bool Ready(const Source& a_source);

	/** @brief Every capture point. Takes a waiting capture and hands finished readbacks to their callbacks. */
	void Poll();

	/** @brief Every capture point: whether a capture or the crop preview wants the clean scene. Its texture comes and goes with a revision. */
	void WantCleanScene(bool a_wanted);

	/** @brief Whether the adopted revision can copy the clean scene: false until the one that makes its texture is adopted. */
	bool CleanSceneReady() const;

	/** @brief After the ImageSpace chain, before the UI: copies kFRAMEBUFFER into the clean scene on the graph, once CleanSceneReady. */
	void SnapshotCleanScene();

	/** @brief Whether SnapshotCleanScene copied this frame. */
	bool HasFreshCleanScene() const;

	/** @brief The clean scene, for a pass that reads it. */
	FrameAnchors::Texture CleanSceneTexture() const;

	/** @brief Any thread, since the encoding worker calls it. @return False when the readback does not hold the crop. */
	static bool Crop(const Pixels& a_pixels, std::uint32_t a_x, std::uint32_t a_y, std::uint32_t a_width, std::uint32_t a_height, DXGI_FORMAT a_format,
		DirectX::ScratchImage& a_image);
	~ScreenshotPasses();

private:
	friend class RenderGraph::Port<ScreenshotPasses>;
	ScreenshotPasses();

	/** @brief The copy pass reads it from its next build. */
	bool SetSource(const Source& a_source);

	struct Impl;
	std::unique_ptr<Impl> impl;
};
