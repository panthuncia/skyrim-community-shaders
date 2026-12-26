#pragma once

#include "Features/Upscaling/PresentationConfig.h"

#include <rhi.h>

#include <atomic>
#include <cstdint>
#include <optional>

namespace FrameGen
{
	// What the present writes into for this frame.
	struct SurfaceState
	{
		rhi::Format format = rhi::Format::Unknown;
		bool hdr10 = false;
		uint64_t serial = 0;
		bool ready = false;
		bool resizing = false;  // the game resized, and the swap chain has not followed yet
	};

	/** @brief How the presenter makes a frame revision's presentation change (FrameGen::PresentationRevision). */
	struct PresentationChange
	{
		uint64_t serial = 0;      // the replacement the revision waits for (AdoptedSerial reaches it). 0 only with atAdoption
		bool atAdoption = false;  // nothing before the adoption: the presenter makes the change inside the adoption point
	};

	/**
	 * @brief How frame generation and the present hook drive the native swap chain. A configuration change replaces the swap chain on
	 * the submission thread, and the render thread sees the result with the frame revision that waited for it
	 * (FrameGen::PresentationRevision). Implemented in RenderGraph/Native/NativeDevicePresenter.cpp, beside the swap chain it drives.
	 */
	class NativePresenter final
	{
	public:
		static NativePresenter& Get();

		/** @brief The native device is up and Streamline loaded a frame generation feature on its device. */
		bool Available() const;
		/** @brief The swap chain of the adopted frame revision. Not ready while a replacement is in flight. Render owner. */
		SurfaceState Surface() const;

		/**
		 * @brief Render thread, when a frame revision that changes the presentation from a_asked to a_wanted starts. A change between two
		 * presentations without a presentation layer is made at the adoption. Anything else asks for a replacement here, since a layer
		 * keeps the colour space and vsync its swap chain was made with.
		 */
		PresentationChange Prepare(const PresentationConfig& a_wanted, const PresentationConfig& a_asked, const char* a_reason);
		/**
		 * @brief Render owner, inside the adoption point of the revision that Prepare answered with a_change: takes the replacement as the
		 * frame's presentation. For a change made at the adoption, asks for it here, after the presents queued so far, and takes the
		 * request as the frame's presentation at once.
		 */
		void Adopt(const PresentationConfig& a_config, const PresentationChange& a_change);
		/**
		 * @brief Asks the submission thread to replace the swap chain with one for a_config, after the presents queued so far. The latest
		 * request wins. DLSS-G's mode goes off first. Any thread.
		 */
		void RequestConfig(const PresentationConfig& a_config, const char* a_reason);

		/** @brief The request the swap chain was last made for. Any thread. */
		uint64_t AdoptedSerial() const { return adopted.load(std::memory_order_acquire); }
		/** @brief The latest request. Any thread. */
		uint64_t RequestedSerial() const { return requested.load(std::memory_order_acquire); }

		/** @brief Sends the frame's work on and waits for the GPU as a present would, so per-frame resources outlive their reads. */
		void HoldPresent();
		/**
		 * @brief The vsync the adopted swap chain's presentation layer was made for, which its presents keep. Nothing without a layer, or
		 * while a replacement is in flight. Render owner.
		 */
		std::optional<bool> LayerVsync() const;
		/**
		 * @brief Whether the window's surface takes HDR10 (ST.2084, Rec. 2020), read when the swap chain is made and when the display
		 * changes. On Wine it is what the host's Vulkan surface offers. Nothing before there is a swap chain. Render thread.
		 */
		std::optional<bool> OutputTakesHdr10() const;
		/** @brief The window's thread: the window is on another monitor, or a display's mode changed. OutputTakesHdr10 follows with a present. */
		void NoteOutputChanged();
		/**
		 * @brief Whether the surface of a frame generation swap chain is lost, so nothing is shown until a replacement. False once one is
		 * made. Any thread.
		 */
		bool LayerSurfaceLost() const;

		/** @brief Whether the adopted frame revision composes its frames for HDR10. Any thread. */
		bool FramesComposeHdr10() const { return framesHdr10.load(std::memory_order_acquire); }
		/** @brief Inside the adoption point of a revision that changes PresentationConfig: the colour space its frames are composed for. */
		void SetFramesComposeHdr10(bool a_hdr10) { framesHdr10.store(a_hdr10, std::memory_order_release); }

		/** @brief The submission thread made the swap chain for request a_serial. Called by the native device only. */
		void Replaced(uint64_t a_serial) { adopted.store(a_serial, std::memory_order_release); }

	private:
		NativePresenter() = default;

		std::atomic<uint64_t> requested{ 0 };
		std::atomic<uint64_t> adopted{ 0 };
		std::atomic<bool> framesHdr10{ false };
	};
}
