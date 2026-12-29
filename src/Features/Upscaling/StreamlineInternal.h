#pragma once

// Declarations shared by Streamline's source files: the resolved Streamline entry points and frame state (g_sl), the frame
// generation load flags, and the helpers that more than one file calls. Each helper is defined in the file its comment names.
// Only Streamline's own .cpp files include this header.

#include "Streamline.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <tuple>
#include <volk.h>

#define NV_WINDOWS
#pragma warning(push)
#pragma warning(disable: 4471 5103)
#include <sl.h>
#include <sl_consts.h>
#include <sl_core_api.h>
#include <sl_device_wrappers.h>
#include <sl_dlss.h>
#include <sl_dlss_g.h>
#include <sl_fsr.h>
#include <sl_fsr_g.h>
#include <sl_matrix_helpers.h>
#include <sl_pcl.h>
#include <sl_reflex.h>
#include <sl_version.h>
#include <sl_xess.h>
#pragma warning(pop)

namespace RenderGraph::Engine::Native
{
	struct ExternalImageInfo;
}

namespace StreamlineDetail
{
	struct SLState
	{
		HMODULE interposer = nullptr;

		PFun_slInit* slInit = nullptr;
		PFun_slIsFeatureSupported* slIsFeatureSupported = nullptr;
		PFun_slGetNewFrameToken* slGetNewFrameToken = nullptr;
		PFun_slSetTagForFrame* slSetTagForFrame = nullptr;
		PFun_slSetConstants* slSetConstants = nullptr;
		PFun_slEvaluateFeature* slEvaluateFeature = nullptr;
		PFun_slGetFeatureFunction* slGetFeatureFunction = nullptr;
		PFun_slSetFeatureLoaded* slSetFeatureLoaded = nullptr;
		PFun_slFreeResources* slFreeResources = nullptr;

		PFun_slDLSSSetOptions* slDLSSSetOptions = nullptr;
		PFun_slReflexSetOptions* slReflexSetOptions = nullptr;
		PFun_slReflexSleep* slReflexSleep = nullptr;
		PFun_slReflexGetState* slReflexGetState = nullptr;
		PFun_slPCLSetMarker* slPCLSetMarker = nullptr;
		PFun_slDLSSGSetOptions* slDLSSGSetOptions = nullptr;
		PFun_slDLSSGGetState* slDLSSGGetState = nullptr;
		PFun_slFSRSetOptions* slFSRSetOptions = nullptr;
		PFun_slFSRFrameGenerationSetOptions* slFSRFrameGenerationSetOptions = nullptr;
		PFun_slFSRGetFrameGenState* slFSRGetFrameGenState = nullptr;
		PFun_slFSRFrameGenerationCompleteSwapchainTeardown* slFSRFrameGenerationCompleteSwapchainTeardown = nullptr;
		PFun_slXeSSSetOptions* slXeSSSetOptions = nullptr;

		sl::ViewportHandle viewport{ 0 };

		// The render frame's Streamline frame id: its render identity (Snapshot::Render().frame). Tags, constants and the
		// render-thread PCL markers use it. See Streamline::BeginRenderFrame.
		std::atomic<uint32_t> renderFrameId = { 0 };
		// The simulation frame ids of the newest game updates, by update (snapshot id). The game thread writes them at its input poll
		// (SimFrameId); the render frame that first renders an update's snapshot reads its id (BeginRenderFrame).
		static constexpr std::size_t kSimFrames = 16;
		std::array<std::atomic<std::uint64_t>, kSimFrames> simFrameUpdate{};
		std::array<std::atomic<uint32_t>, kSimFrames> simFrameId{};
		// The render thread: the frame id its Reflex sleep used, taken by the render frame that follows (0: none).
		std::atomic<uint32_t> sleptRenderFrameId = { 0 };
		// Reflex sleeps each frame: low-latency mode or a frame limit is set (UpdateReflex).
		std::atomic<bool> reflexSleeps = { false };
		// PCL markers only feed Reflex and DLSS-G latency. With neither active, emitting them is pure
		// per-frame cross-DLL overhead: 7 slGetNewFrameToken+slPCLSetMarker pairs. Streamline is always
		// initialised for in-game switching, so this is gated on use rather than on initialisation.
		std::atomic<bool> latencyMarkersNeeded = { false };
		// Frame generation also needs them for sl.common to recycle its input copies, and sl.common goes on making those once a
		// plugin has asked for the tags, after the plugin is unloaded too. So they stay on from the first load (2.4 GB of copies otherwise).
		std::atomic<bool> frameGenerationHasLoaded = { false };

		// The options Reflex last accepted: mode, frame limit in microseconds, markers.
		std::optional<std::tuple<sl::ReflexMode, uint32_t, bool>> reflexOptions;

		// The mode DLSS-G last accepted. The render thread's alone.
		std::optional<Streamline::DLSSGMode> dlssgMode;
		bool DlssgOn() const { return dlssgMode && dlssgMode->on; }
		std::atomic<uint32_t> dlssgMaxFramesToGenerate = 0;
		std::atomic<bool> dlssgDynamicSupported = false;
		// SL-VSYNC-011 in the Streamline sample: DLSS-G reports whether vsync is usable while it is
		// generating, and the sample disables its VSync checkbox and forces the setting off when it
		// is not. Latched from DLSSGState every query.
		std::atomic<bool> dlssgVsyncSupported{ false };
		std::atomic<uint32_t> frameGenerationMultiplier = 1;
		// Running total of frames the FSR-FG swapchain has presented (real + generated). Differenced
		// over time this is the true post-FG frame rate; the per-present multiplier above reads 1 on
		// any present that had no prepared frame, so sampling it reports an un-doubled value.
		std::atomic<uint64_t> fsrTotalPresentedFrames = 0;

		// Present requires either a valid or passthrough tag every frame.
		bool dlssgTaggedThisFrame = false;
		std::atomic<bool> dlssgCloneTagsPrimed{ false };

		// Whether the render pass prepared an interpolation frame for FSR-FG this present.
		// Written from the render thread in EvaluateFSRFrameGen and read at present, so it is
		// atomic rather than a plain bool like the DLSS-G flag above.
		std::atomic<bool> fsrfgPreparedThisFrame{ false };
		// Why the frame prepared nothing for FSR-FG, for the log line when the inputs stop. Static strings only.
		std::atomic<const char*> fsrfgSkipReason{ "unknown" };
	};

	inline SLState g_sl;

	// Feature load changes are applied only while the swapchain is torn down.
	inline std::atomic<bool> g_dlssgDesiredLoaded{ false };
	inline std::atomic<bool> g_dlssgCurrentlyLoaded{ false };
	inline std::atomic<bool> g_fsrfgDesiredLoaded{ false };
	inline std::atomic<bool> g_fsrfgCurrentlyLoaded{ false };
	inline std::atomic<bool> g_fsrfgOwnsPresent{ false };

	// The last frame whose common constants were set on viewport 0. DLSS-G reads them, and Streamline wants them once a frame.
	inline std::atomic<uint32_t> g_viewport0ConstantsFrame{ UINT32_MAX };

	// Streamline.cpp

	/** @brief A Streamline frame token for a_frameId, or null when Streamline gives none. */
	sl::FrameToken* TokenForFrame(uint32_t a_frameId);
	/** @brief The token of the current render frame (g_sl.renderFrameId). */
	sl::FrameToken* RenderFrameToken();

	/** @brief Asks a plugin for one of its functions. False when it gives none. */
	template <class F>
	bool cs_FindFunction(sl::Feature a_feature, const char* a_name, F*& a_function)
	{
		g_sl.slGetFeatureFunction(a_feature, a_name, reinterpret_cast<void*&>(a_function));
		return a_function != nullptr;
	}

	// StreamlineReflex.cpp

	/** @brief The simulation frame id a_update took, or 0 when it took none. */
	uint32_t SimFrameIdOf(std::uint64_t a_update);

	// StreamlineFrameGen.cpp

	/** @brief Whether DLSS-G gave all its functions. They are asked for at each load. */
	bool cs_FindDLSSGFunctions();
	/** @brief FSR-FG's counterpart. */
	bool cs_FindFSRFrameGenFunctions();

	// StreamlineUpscalers.cpp

	/**
	 * @brief Fills the frame's Streamline constants from the camera. a_reset: the reader starts its history again. False when the camera
	 * data is not finite.
	 */
	bool cs_BuildConstants(sl::Constants& a_consts, bool a_reset);

	/** @brief What one of a pass's images is to the plugins, how long they may read it, and which of the frame's sizes it has. */
	struct ImageTag
	{
		sl::BufferType type;
		sl::ResourceLifecycle lifecycle;
		bool displaySized = false;
	};

	/** @brief A pass's images as Streamline's tags, a_tags in the pass's order. The tags point into this, so keep it until the evaluate is recorded. */
	class ImageTags
	{
	public:
		ImageTags(std::span<const RenderGraph::Engine::Native::ExternalImageInfo> a_infos, std::span<const ImageTag> a_tags, const Streamline::Sizes& a_sizes);
		ImageTags(const ImageTags&) = delete;
		ImageTags& operator=(const ImageTags&) = delete;

		/** @brief Tags them on a_list, the pass's native command list. */
		sl::Result Set(const sl::FrameToken& a_token, const sl::ViewportHandle& a_viewport, void* a_list) const;

	private:
		static constexpr std::size_t kMost = 6;
		std::array<sl::Resource, kMost> resources{};
		std::array<sl::SubresourceRange, kMost> ranges{};
		std::array<sl::ResourceTag, kMost> tags{};
		uint32_t count = 0;
	};
}  // namespace StreamlineDetail
