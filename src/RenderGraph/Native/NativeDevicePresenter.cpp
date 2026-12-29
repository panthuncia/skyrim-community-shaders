// FrameGen::NativePresenter over the native device.

#include "RenderGraph/Native/NativeDeviceInternal.h"

namespace FrameGen
{
	namespace
	{
		namespace NativeDevice = RenderGraph::Engine::Native;

		/** @brief Any thread. */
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
		// Ready while no replacement is in flight, so the frame's inputs match what it presents into.
		surface.ready = state.serial == RequestedSerial();
		surface.resizing = device->resizesDone.load(std::memory_order_acquire) != device->resizesAsked.load(std::memory_order_acquire);
		return surface;
	}

	PresentationChange NativePresenter::Prepare(const PresentationConfig& a_wanted, const PresentationConfig& a_asked, const char* a_reason)
	{
		if (a_wanted.method == Method::kNone && a_asked.method == Method::kNone)
			return { 0, true };
		if (!NativeDevice::g_device)
			RenderGraph::Fatal("native device", "a frame revision changes the presentation before the native device exists");
		RequestConfig(a_wanted, a_reason);
		return { RequestedSerial(), false };
	}

	void NativePresenter::Adopt(const PresentationConfig& a_config, const PresentationChange& a_change)
	{
		auto* device = NativeDevice::g_device;
		if (!device)
			return;
		if (!a_change.atAdoption) {
			if (::FrameAnchors::IsRenderOwner())
				device->framePresentation = AdoptedPresentation(*device);
			return;
		}
		// The swap chain is replaced after the presents queued so far, so earlier frames still go into the old one.
		RequestConfig(a_config, "at the frame revision's adoption");
		if (!::FrameAnchors::IsRenderOwner())
			return;
		auto state = AdoptedPresentation(*device);
		// SDR when the output does not take HDR10.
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
		// The latest request wins.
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
		// So the CPU cannot free per-frame resources, such as the upscaler's views, while the GPU still reads them.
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
