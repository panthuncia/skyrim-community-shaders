// FrameGen::NativePresenter over the native device: the presentation it adopts, frame generation's requests to replace
// the swap chain, and present pacing while frame generation holds presents.

#include "RenderGraph/Native/NativeDeviceInternal.h"

namespace FrameGen
{
	namespace
	{
		namespace NativeDevice = RenderGraph::Engine::Native;

		/** @brief What the swap chain is now. Any thread. */
		NativeDevice::PresentationState AdoptedPresentation(NativeDevice::NativeState& a_device)
		{
			std::lock_guard guard(a_device.presentationLock);
			return a_device.adoptedPresentation;
		}
	}

	NativePresenter& NativePresenter::Get()
	{
		static NativePresenter presenter;
		return presenter;
	}

	bool NativePresenter::Available() const
	{
		const auto* streamline = Streamline::GetSingleton();
		return streamline->IsFSRFGSupported() || streamline->IsDLSSGSupported();
	}

	SurfaceState NativePresenter::Surface() const
	{
		const auto* device = NativeDevice::g_device;
		if (!device)
			return {};
		const auto& state = device->framePresentation;
		SurfaceState surface;
		surface.format = static_cast<rhi::Format>(state.format);
		surface.hdr10 = state.hdr10;
		surface.serial = state.serial;
		// Ready while no replacement is in flight, so the frame's inputs match what it presents into. A revision asks for one at
		// a frame's Begin and is adopted with its result.
		surface.ready = state.serial == RequestedSerial();
		surface.resizing = device->resizesDone.load(std::memory_order_acquire) != device->resizesAsked.load(std::memory_order_acquire);
		return surface;
	}

	PresentationChange NativePresenter::Prepare(const PresentationConfig& a_wanted, const PresentationConfig& a_asked, const char* a_reason)
	{
		if (a_wanted.method == Method::kNone && a_asked.method == Method::kNone)
			return { 0, true };
		if (!NativeDevice::g_device)
			stl::report_and_fail("Community Shaders: a frame revision changes the presentation before the native device exists");
		RequestConfig(a_wanted, a_reason);
		return { RequestedSerial(), false };
	}

	void NativePresenter::Adopt(const PresentationConfig& a_config, const PresentationChange& a_change)
	{
		auto* device = NativeDevice::g_device;
		if (!device)
			return;
		// Frames see a new presentation only with the revision made for it.
		if (!a_change.atAdoption) {
			if (::FrameAnchors::IsRenderOwner())
				device->framePresentation = AdoptedPresentation(*device);
			return;
		}
		// A change without a presentation layer asked for inside the adoption point: the submission thread replaces the swap chain after the presents
		// queued so far, so earlier frames present into the old swap chain and the frames of the adopted revision into the new one.
		RequestConfig(a_config, "at the frame revision's adoption");
		if (!::FrameAnchors::IsRenderOwner())
			return;
		auto state = AdoptedPresentation(*device);
		// ReplacePresentation presents SDR when the output does not take HDR10.
		const bool hdr10 = a_config.hdr && device->hdr10Supported.load(std::memory_order_relaxed);
		state.serial = RequestedSerial();
		state.hdr10 = hdr10;
		state.format = static_cast<std::uint32_t>(hdr10 ? rhi::Format::R10G10B10A2_UNorm : device->swapchainFormat);
		device->framePresentation = state;
	}

	void NativePresenter::RequestConfig(const PresentationConfig& a_config, const char* a_reason)
	{
		logger::info("[FrameGen] native presentation requested ({})", a_reason ? a_reason : "no reason given");
		if (!NativeDevice::g_device)
			return;
		Streamline::GetSingleton()->TurnDLSSGOffBeforeSwapchainChange();
		const uint64_t serial = requested.fetch_add(1, std::memory_order_acq_rel) + 1;
		logger::info("[ORG native] presentation request {}: {}; the submission thread replaces the swap chain", serial, std::format("{}", a_config));
		// After the presents queued so far. The latest request wins, so a superseded one does nothing.
		RenderGraphRuntime::Get().QueueOnSubmitThread([a_config, serial] {
			auto* device = NativeDevice::g_device;
			if (!device || Get().RequestedSerial() != serial)
				return;
			std::lock_guard guard(device->presentLock);
			device->ReplacePresentation(a_config, serial);
		});
	}

	void NativePresenter::HoldPresent()
	{
		globals::d3d::context->Flush();
		auto* device = NativeDevice::g_device;
		if (!device || !device->graphics)
			return;
		// The CPU cannot run ahead and free per-frame resources, such as the upscaler's views, while the GPU still reads them.
		static std::deque<rhi::QueueProgress> frames;
		const auto progress = device->graphics.Progress();
		if (!progress.timeline || !progress.submitted)
			return;
		frames.push_back(progress);
		while (frames.size() > device->frameLatency) {
			auto oldest = frames.front();
			frames.pop_front();
			ZoneScopedN("CS.Native.HeldPresentPace");
			(void)oldest.timeline.HostWait(oldest.submitted, 250);
		}
	}

	std::optional<bool> NativePresenter::LayerVsync() const
	{
		auto* device = NativeDevice::g_device;
		if (!device)
			return std::nullopt;
		const auto adopted = AdoptedPresentation(*device);
		if (adopted.serial != RequestedSerial() || !adopted.presentationLayer)
			return std::nullopt;
		return adopted.vsync;
	}

	std::optional<bool> NativePresenter::OutputTakesHdr10() const
	{
		const auto* device = NativeDevice::g_device;
		if (!device)
			return std::nullopt;
		return device->hdr10Supported.load(std::memory_order_relaxed);
	}

	void NativePresenter::NoteOutputChanged()
	{
		if (auto* device = NativeDevice::g_device)
			device->outputChanged.store(true, std::memory_order_release);
	}

	bool NativePresenter::LayerSurfaceLost() const
	{
		const auto* device = NativeDevice::g_device;
		return device && device->layerSurfaceLost.load(std::memory_order_acquire);
	}
}
