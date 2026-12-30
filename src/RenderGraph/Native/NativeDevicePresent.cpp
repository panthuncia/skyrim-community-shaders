// Presentation: the swap chain and its handle's methods, kFRAMEBUFFER's slot, and the queued, paced present. Also EmitCommands.

#include "I18n/I18n.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/Native/FrameLimiter.h"
#include "RenderGraph/Native/FreeSlice.h"
#include "RenderGraph/Native/NativeDeviceInternal.h"
#include "RenderGraph/Native/PresentTrace.h"
#include "StallProbe.h"
#include "Utils/Clocks.h"
#include "Utils/SystemInfo.h"
#include <Render/Capture/Journal.h>

namespace RenderGraph::Engine::Native
{
	namespace
	{
		/** @brief For the error when no swap chain can be made: Discord's capture can keep the replaced one alive, and it still holds the window. */
		std::string_view DiscordOverlayNote()
		{
			return ::GetModuleHandleW(L"DiscordHook64.dll") ? "Discord overlay: RUNNING (DiscordHook64.dll is loaded), a known cause of this error; quit Discord and try again" :
			                                                  "Discord overlay: not running";
		}
	}

	namespace detail
	{
		/** @brief Crash markers name the work by it. */
		void BeginLabel(rhi::CommandList& a_list, const std::string& a_label)
		{
			static constexpr float kColor[4] = { 0.4f, 0.7f, 1.0f, 1.0f };
			if (a_list.SupportsDebugLabels())
				a_list.vt->beginDebugLabel(&a_list, kColor, a_label.c_str());
		}

		void EndLabel(rhi::CommandList& a_list)
		{
			if (a_list.SupportsDebugLabels())
				a_list.vt->endDebugLabel(&a_list);
		}

		bool NativeState::MakeBackBuffer()
		{
			TextureRequest request;
			request.width = width;
			request.height = height;
			request.format = format;
			request.bindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
			request.name = "Native::BackBuffer";
			request.beforeGraph = true;
			std::shared_ptr<NativeResource> record;
			if (FAILED(MakeTexture(request, record)))
				return false;
			if (!record->graphOwned)
				RenderGraph::Fatal("native device", "the back buffer is not graph-owned, so it cannot be a version of kFRAMEBUFFER's slot");
			auto image = std::static_pointer_cast<org::GloballyIndexedResource>(record->graphOwned);
			try {
				if (!backBufferSlot) {
					backBufferSlot = org::VersionedTexture::CreateImage(std::move(image));
				} else {
					const ::RenderGraph::Frame::Boundary::Caller caller("native back buffer");
					backBufferSlot->PublishImage(std::move(image));
				}
			} catch (const std::exception& e) {
				RenderGraph::Fatal("native device", fmt::format("the back buffer could not be a version of kFRAMEBUFFER's slot: {}", e.what()));
			}
			D3D11_TEXTURE2D_DESC desc{ width, height, 1, 1, format, { 1, 0 }, D3D11_USAGE_DEFAULT, request.bindFlags, 0, 0 };
			Tripwire::Options options;
			options.name = request.name;
			options.owner = std::move(record);
			backBuffer = Tripwire::CreateTexture2D(desc, std::move(options));
			return backBuffer != nullptr;
		}

		bool NativeState::MakePresenter(rhi::SwapchainPtr a_swapchain, uint32_t a_width, uint32_t a_height, uint32_t a_bufferCount)
		{
			org::services::Presenter::Desc desc;
			desc.device = Rhi();
			desc.queue = graphics;
			desc.window = window;
			desc.swapchain = std::move(a_swapchain);
			desc.width = a_width;
			desc.height = a_height;
			desc.bufferCount = a_bufferCount;
			desc.format = swapchainFormat;
			desc.frameLatencyWait = OnD3D12();
			desc.timeCopies = GpuTimingSource::Collecting();
			desc.name = "CS native present";
			// False once the client shut down at the window's close.
			desc.submit = [](std::span<const org::ExternalClient::Access> a_accesses, const std::function<void(rhi::CommandList&)>& a_record,
							  std::shared_ptr<const void> a_keepAlive, std::span<const rhi::TimelinePoint> a_signals) {
				return ::RenderGraph::ExternalWork::Submit("native present copy", a_accesses, a_record, std::move(a_keepAlive), a_signals);
			};
			auto& hooks = desc.hooks;
			hooks.log = [](org::services::Presenter::LogLevel a_level, const std::string& a_text) {
				switch (a_level) {
				case org::services::Presenter::LogLevel::Info:
					logger::info("[ORG native] {}", a_text);
					break;
				case org::services::Presenter::LogLevel::Warning:
					logger::warn("[ORG native] {}", a_text);
					break;
				default:
					logger::error("[ORG native] {}", a_text);
					break;
				}
			};
			hooks.fatal = [](const std::string& a_text) { RenderGraph::Fatal("native device", a_text); };
			hooks.waitsDone = [this] { LeaveWaiting(); };
			hooks.afterPresent = [this](const org::services::Presenter::Presented& a_presented) {
				presentCallStats.Add(a_presented.call);
				const auto ms = [](std::chrono::steady_clock::duration a_time) { return std::chrono::duration<double, std::milli>(a_time).count(); };
				lastPresent = { Util::ClockNs(), ms(a_presented.acquire), ms(a_presented.call) };
				// The overlay's present interval and the submission thread's CPU time.
				FrameTiming::RegisterThread(FrameTiming::Thread::Submit);
				FrameTiming::OnPresented();
				if (a_presented.presents == 1)
					Stage("first present", fmt::format("{}x{}, result {}", width, height, static_cast<int>(a_presented.result)));
				// BasicRHI only queues validation messages.
				if (validation)
					Rhi().CheckDebugMessages();
			};
			hooks.copyTimed = [](uint64_t a_beginTick, uint64_t a_endTick, double a_ms) {
				GpuTimingSource::Range range;
				range.name = "native present copy";
				range.queue = GpuTimingSource::Queue::Graphics;
				// A sub-range adds a row without changing another range's self time.
				range.kind = GpuTimingSource::RangeKind::Sub;
				range.beginTick = a_beginTick;
				range.endTick = a_endTick;
				range.ms = a_ms;
				GpuTimingSource::AddExternalRange(std::move(range));
			};
			presenter = org::services::Presenter::Create(std::move(desc));
			if (!presenter)
				return false;
			if (presenter->CopiesTimed())
				logger::info("[ORG native] the present copy is timed on the GPU (\"native present copy\" in the [GpuEvents] lines)");
			return true;
		}

		NativeState::PresentSource NativeState::CurrentSource() const
		{
			PresentSource source;
			source.graph = backBufferSlot->CurrentResource();
			rhi::ResourceDesc desc{};
			if (!source.graph || !source.graph->TryGetRHIResourceDesc(desc))
				return {};
			source.width = desc.texture.width;
			source.height = desc.texture.height;
			source.hdr10 = FrameGen::NativePresenter::Get().FramesComposeHdr10();
			return source;
		}

		void NativeState::AdoptBackBufferSlot(const std::shared_ptr<org::VersionedTexture>& a_slot, winrt::com_ptr<ID3D11Texture2D> a_field)
		{
			std::lock_guard guard(presentLock);
			if (setAdopted)
				RenderGraph::Fatal("native device", "the engine target set adopted the back buffer slot twice");
			if (!a_slot || a_slot != backBufferSlot)
				RenderGraph::Fatal("native device", "the engine target set's kFRAMEBUFFER is not the slot native made with the swap chain");
			if (!a_field)
				RenderGraph::Fatal("native device", "the engine target set adopted the back buffer slot without a field");
			setAdopted = true;
			// The engine released its views at DeclareSet. A queued present still holds the startup version.
			backBuffer = std::move(a_field);
			logger::info("[ORG native] the engine target set adopted kFRAMEBUFFER's slot; it makes the slot's versions from now on");
		}

		HRESULT NativeState::Resize(uint32_t a_count, uint32_t a_width, uint32_t a_height, DXGI_FORMAT a_format, ResizeRequest& a_request)
		{
			if (!a_width || !a_height) {
				RECT client{};
				::GetClientRect(window, &client);
				a_width = (std::max)(static_cast<uint32_t>(client.right - client.left), 1u);
				a_height = (std::max)(static_cast<uint32_t>(client.bottom - client.top), 1u);
			}
			if (a_count)
				bufferCount = (std::max)(a_count, 2u);
			const DXGI_FORMAT previousFormat = format;
			if (a_format != DXGI_FORMAT_UNKNOWN)
				format = a_format == substitutedFormat ? previousFormat : a_format;
			if (format != previousFormat)
				RenderGraph::Fatal("native device", fmt::format("the swap chain was resized to DXGI format {} from {}; kFRAMEBUFFER cannot change its format",
														static_cast<int>(format), static_cast<int>(previousFormat)));
			const bool keepBackBuffer = backBuffer && a_width == width && a_height == height;
			width = a_width;
			height = a_height;
			a_request = { width, height, resizesAsked.fetch_add(1, std::memory_order_acq_rel) + 1 };
			// The engine target set makes kFRAMEBUFFER's next version and writes DisplaySize.
			if (setAdopted) {
				logger::info("[ORG native] the engine resized to {}x{}; the swap chain follows after the queued presents, kFRAMEBUFFER with the engine target set",
					width, height);
				return S_OK;
			}
			// The engine takes the same back buffer again.
			if (keepBackBuffer) {
				logger::info("[ORG native] the engine resized at its size {}x{}; the back buffer is kept", width, height);
				return S_OK;
			}
			// The engine released its views before ResizeBuffers. A queued present still holds the old version.
			backBuffer = nullptr;
			if (!MakeBackBuffer()) {
				logger::error("[ORG native] kFRAMEBUFFER's next version could not be made at {}x{}", width, height);
				return E_OUTOFMEMORY;
			}
			logger::info("[ORG native] kFRAMEBUFFER's next version is made at {}x{}; the swap chain follows after the queued presents", width, height);
			return S_OK;
		}

		uint32_t NativeState::ImagesFor(bool a_vsync, bool a_layer) const
		{
			static const auto s_least = static_cast<uint32_t>((std::min)(Switches::Number("CS_SWAPCHAIN_IMAGES", 4), std::uint64_t{ 8 }));
			const uint32_t engine = bufferCount.load(std::memory_order_relaxed);
			if (a_vsync || a_layer || ::RenderGraph::Backend::IsD3D12())
				return engine;
			return (std::max)(engine, s_least);
		}

		void NativeState::KeepImageCount(bool a_vsync)
		{
			auto& chain = presenter->Swapchain();
			if (!chain || waitingReplacement)
				return;
			if (const uint32_t wanted = ImagesFor(a_vsync, chain->Caps().presentationLayer); wanted != presenter->BufferCount())
				NotePresenterOutcome(presenter->Resize(wanted, presenter->Width(), presenter->Height()));
		}

		void NativeState::LogPacing()
		{
			auto& chain = presenter->Swapchain();
			if (!chain)
				return;
			const auto caps = chain->Caps();
			const std::tuple now{ chain->ImageCount(), std::string_view(caps.presentMode), caps.lateAcquire, caps.presentationLayer };
			static std::optional<std::tuple<uint32_t, std::string_view, bool, bool>> s_logged;
			if (s_logged == now)
				return;
			s_logged = now;
			logger::info("[Pacing] {} images (the game asked for {}), present mode {}, image acquired {}, presentation layer {}, CS's limiter {}", chain->ImageCount(),
				bufferCount.load(), caps.presentMode, caps.lateAcquire ? "at its first use" : "after the present before", caps.presentationLayer,
				FrameLimiter::On() ? "on" : "off");
		}

		void NativeState::QueueSwapchainResize(const ResizeRequest& a_request)
		{
			RenderGraphRuntime::Get().QueueOnSubmitThread([this, a_request] {
				std::lock_guard guard(presentLock);
				if (resizesAsked.load(std::memory_order_acquire) != a_request.serial)
					return;
				const bool layer = presenter->Swapchain() && presenter->Swapchain()->Caps().presentationLayer;
				NotePresenterOutcome(presenter->Resize(ImagesFor(globals::features::upscaling.EffectiveVsync(), layer), a_request.width, a_request.height));
				resizesDone.store(a_request.serial, std::memory_order_release);
			});
		}

		void NativeState::NotePresenterOutcome(org::services::Presenter::Outcome a_outcome)
		{
			using Outcome = org::services::Presenter::Outcome;
			if (a_outcome == Outcome::ColorSpaceLost) {
				// HDR Display then writes SDR, and one frame revision switches the composite and the swap chain.
				hdr10Refused = true;
				if (hdr10Supported.exchange(false, std::memory_order_relaxed))
					logger::warn("[ORG native] the display no longer takes HDR10: nothing is shown until a frame revision switches to SDR");
				return;
			}
			if (a_outcome == Outcome::SurfaceLost) {
				if (madeFor.config.method == FrameGen::Method::kNone) {
					logger::warn("[ORG native] the window's surface is lost; the next present makes the swap chain again");
					waitingReplacement = madeFor;
				} else if (!layerSurfaceLost.exchange(true, std::memory_order_acq_rel)) {
					logger::warn("[ORG native] the window's surface is lost; frame generation's swap chain has to be made again");
				}
				return;
			}
			if (!presenter->Swapchain() || !presenter->WindowDrawable())
				return;
			const bool changed = outputChanged.exchange(false, std::memory_order_acq_rel);
			if (!changed && presenter->Remakes() == outputReadAt)
				return;
			if (changed)
				hdr10Refused = false;
			ReadHdr10Support();
		}

		void NativeState::ReadHdr10Support()
		{
			outputReadAt = presenter->Remakes();
			if (presenter->Swapchain()->ColorSpace() == rhi::SwapchainColorSpace::Hdr10St2084)
				hdr10Refused = false;
			// HDR10's images are 10-bit, and the present copies kFRAMEBUFFER bit for bit.
			const bool hdr10 = !hdr10Refused && presenter->Hdr10Usable(format == DXGI_FORMAT_R10G10B10A2_UNORM);
			if (hdr10Supported.exchange(hdr10, std::memory_order_relaxed) != hdr10)
				logger::info("[ORG native] the display {} HDR10 now", hdr10 ? "takes" : "does not take");
		}

		void NativeState::LeaveWaiting()
		{
			const uint64_t waiting = waitingPresent.load(std::memory_order_relaxed);
			if (!waiting)
				return;
			leftWaitingNs[(waiting - 1) % kPacedPresents].store(Util::ClockNs(), std::memory_order_relaxed);
			waitingPresent.store(0, std::memory_order_release);
		}

		void NativeState::PublishPresentation(uint64_t a_serial, bool a_vsync)
		{
			// The render thread's waits before a frame change length.
			FreeSlice::ResetHistory();
			auto& swapchain = presenter->Swapchain();
			const bool hdr10 = swapchain->ColorSpace() == rhi::SwapchainColorSpace::Hdr10St2084;
			const bool layer = swapchain->Caps().presentationLayer;
			ReadHdr10Support();
			std::lock_guard guard(presentationLock);
			adoptedPresentation = {
				.serial = a_serial,
				.format = static_cast<std::uint32_t>(hdr10 ? rhi::Format::R10G10B10A2_UNorm : swapchainFormat),
				.hdr10 = hdr10,
				.presentationLayer = layer,
				.vsync = a_vsync
			};
		}

		void NativeState::ReplacePresentation(const FrameGen::PresentationConfig& a_config, uint64_t a_serial)
		{
			ZoneScopedN("CS.Native.ReplacePresentation");
			const auto describe = [&] {
				return fmt::format("frame generation {}, {}, vsync {}", static_cast<int>(a_config.method), a_config.hdr ? "HDR10" : "SDR",
					a_config.vsync);
			};
			if (Lost())
				return;
			waitingReplacement.reset();
			const auto start = std::chrono::steady_clock::now();
			(void)presenter->WaitPresents();
			if (Lost())
				return;
			// HDR10 needs an output that takes it (it may have changed since HDR Display asked) and a 10-bit kFRAMEBUFFER, else this presents SDR.
			// The frames composed for HDR10 are not shown, and hdr10Supported makes HDR Display ask for SDR. Without a swap chain to ask,
			// making one tells.
			const bool tenBit = format == DXGI_FORMAT_R10G10B10A2_UNORM;
			bool hdr = a_config.hdr && (presenter->Swapchain() ? presenter->Hdr10Usable(tenBit) : tenBit);
			rhi::SwapchainDesc desc{};
			desc.presentationLayer = a_config.method != FrameGen::Method::kNone;
			// BasicRHI picks the first present mode from allowTearing, and FidelityFX's layer bakes that mode in. Otherwise tearing stays allowed: a
			// present with vsync does not tear, and the player can switch vsync without a new swap chain.
			desc.allowTearing = !(desc.presentationLayer && a_config.vsync);
			desc.bufferCount = ImagesFor(a_config.vsync, desc.presentationLayer);
			// With this request's method: the render thread may already want a plugin for a later one, and a plugin loaded now would wrap a swap
			// chain that BasicRHI was not told has a layer.
			const auto tornDown = [&] {
				if (!Streamline::CompleteSwapchainTeardown(a_config.method))
					RenderGraph::Fatal("native device", fmt::format("the presentation's torn-down step failed for {}", describe()));
			};
			rhi::Result created = rhi::Result::Ok;
			using Outcome = org::services::Presenter::Outcome;
			const auto replace = [&] {
				desc.colorSpace = hdr ? rhi::SwapchainColorSpace::Hdr10St2084 : rhi::SwapchainColorSpace::SrgbNonlinear;
				return presenter->Replace(desc, desc.presentationLayer ? std::optional<bool>(a_config.vsync) : std::nullopt, tornDown, &created);
			};
			auto replaced = replace();
			// The output changed since it was asked.
			const bool refused = replaced == Outcome::ColorSpaceLost;
			if (refused) {
				hdr10Refused = true;
				hdr = false;
				replaced = replace();
			}
			if (replaced == Outcome::Lost)
				return;
			if (replaced == Outcome::Deferred) {
				waitingReplacement = Replacement{ a_config, a_serial };
				logger::info("[ORG native] presentation request {} ({}) waits for a present with a client area", a_serial, describe());
				return;
			}
			if (replaced != Outcome::Done)
				RenderGraph::Fatal("native device", fmt::format("the swap chain could not be made for {} (BasicRHI result {}). {}", describe(), static_cast<int>(created), DiscordOverlayNote()));
			if (a_config.hdr && !hdr)
				logger::warn("[ORG native] HDR is on, but the display path does not take HDR10 (ST.2084, Rec. 2020){}. Presenting SDR.",
					tenBit ? "" : ", and kFRAMEBUFFER is not 10-bit");
			madeFor = { a_config, a_serial };
			layerSurfaceLost.store(false, std::memory_order_release);
			if (!SetSwapchainLatency())
				RenderGraph::Fatal("native device", fmt::format("the new swap chain refused a frame latency of {}", frameLatency.load() + 1));
			PublishPresentation(a_serial, a_config.vsync);
			FrameGen::NativePresenter::Get().Replaced(a_serial);
			logger::info("[ORG native] presentation replaced (request {}): {}; {} images {}x{}, presentation layer {}, {:.1f} ms", a_serial, describe(),
				presenter->Swapchain()->ImageCount(), presenter->Width(), presenter->Height(), desc.presentationLayer,
				std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
		}

		HRESULT NativeState::Present(UINT a_syncInterval, UINT a_flags)
		{
			if (a_flags & DXGI_PRESENT_TEST)
				return S_OK;
			if (g_device) {
				g_device->immediate.ReleaseDone();
				g_device->creations.ReleaseDone();
			}
			if (RenderGraphRuntime::Get().QueuesPresent())
				return QueuePresent(a_syncInterval);
			// What the present waits for must reach the queue first. Nothing is queued before the graph host exists.
			RenderGraphRuntime::Get().DrainSubmissions("the present", true);
			for (const auto& wait : RenderGraphRuntime::Get().TakePresentWaits())
				wait();
			std::lock_guard guard(presentLock);
			PresentLocked(a_syncInterval, CurrentSource());
			return S_OK;
		}

		bool NativeState::SetSwapchainLatency()
		{
			return presenter && presenter->Swapchain() && presenter->Swapchain()->SetMaximumFrameLatency(frameLatency + 1) == rhi::Result::Ok;
		}

		void NativeState::PaceQueuedPresent(bool a_freeSlice)
		{
			// Before presentLock, which the previous present holds through its frame latency wait.
			const uint64_t queued = queuedPresents.load(std::memory_order_relaxed);
			if (donePresents.load(std::memory_order_acquire) < queued) {
				// The wait frees queued driver memory until the submission thread starts the present's copy, which a free would delay.
				if (a_freeSlice) {
					FreeSlice::Begin(FreeSlice::Window::PresentWait);
					FreeSlice::Run([this, queued] {
						return donePresents.load(std::memory_order_acquire) >= queued || waitingPresent.load(std::memory_order_acquire) != queued;
					},
						true);
				}
				{
					ZoneScopedN("CS.Native.PresentPace");
					const auto began = StallProbe::On() ? Util::ClockNs() : 0;
					for (auto done = donePresents.load(std::memory_order_acquire); done < queued; done = donePresents.load(std::memory_order_acquire))
						donePresents.wait(done, std::memory_order_acquire);
					if (began)
						StallProbe::OnQueuedPresentWait(Util::ClockNs() - began);
				}
				if (a_freeSlice)
					FreeSlice::End(leftWaitingNs[(queued - 1) % kPacedPresents].load(std::memory_order_acquire));
			} else if (a_freeSlice) {
				FreeSlice::NoWait(FreeSlice::Window::PresentWait);
			}
			// Without presentLock, which the submission thread holds while it changes the swap chain.
			const uint32_t latency = (std::min)(frameLatency.load(std::memory_order_relaxed), FrameLimiter::FollowsGpu() ? 1u : kPacedPresents - 2);
			if (queued > latency) {
				const uint64_t paced = queued - 1 - latency;
				const uint64_t copy = pacedCopies[paced % kPacedPresents].load(std::memory_order_acquire);
				// The previous present is recorded by now, so these frees overlap none.
				auto& presentTimeline = presenter->Timeline();
				const bool slice = a_freeSlice && copy && presentTimeline;
				if (slice) {
					FreeSlice::Begin(FreeSlice::Window::Pace);
					FreeSlice::Run([&presentTimeline, copy] { return presentTimeline->GetCompletedValue() >= copy; });
				}
				if (copy && presentTimeline && presentTimeline->GetCompletedValue() < copy) {
					ZoneScopedN("CS.Native.FrameLatencyWait");
					(void)presentTimeline->HostWait(copy);
				}
				if (slice)
					FreeSlice::End();
			}
		}

		HRESULT NativeState::QueuePresent(UINT a_syncInterval)
		{
			PaceQueuedPresent();
			// Taken also when nothing presents: a later present must not wait for them.
			auto waits = RenderGraphRuntime::Get().TakePresentWaits();
			const uint64_t queued = queuedPresents.load(std::memory_order_relaxed);
			if (Lost() && presenter && !windowCloses.load(std::memory_order_acquire)) {
				// Frame generation can report a lost device that is not lost, and then nothing else fails and the picture stands still with no word.
				// On a real loss this frame's submissions fail first and report it.
				RenderGraphRuntime::Get().QueueOnSubmitThread([] {
					RenderGraph::Fatal("Presentation", "the swap chain no longer takes frames",
						{ .what = T("ui.fatal.present", "The game's picture can no longer be shown on the screen."),
							.advice = T("ui.fatal.present_advice", "Start the game again. If it keeps happening, turn frame generation off, or choose another kind of it.") });
				});
				return S_OK;
			}
			if (Lost() || !backBuffer)
				return S_OK;
			// The render thread may adopt the next version before this present runs.
			PresentSource source = CurrentSource();
			if (!source.graph)
				return S_OK;
			queuedPresents.store(queued + 1, std::memory_order_relaxed);
			RenderGraphRuntime::Get().QueueOnSubmitThread([this, source = std::move(source), a_syncInterval, queued, waits = std::move(waits), frame = PresentTrace::Take(),
															  asked = std::chrono::steady_clock::now(),
															  markerFrame = Streamline::PresentMarkersOnSubmit() ? Streamline::GetSingleton()->MarkerFrameId() : 0u] {
				ZoneScopedN("CS.Native.QueuedPresent");
				waitingPresent.store(queued + 1, std::memory_order_release);
				const auto start = std::chrono::steady_clock::now();
				presentLagStats.Add(start - asked);
				for (const auto& wait : waits)
					wait();
				{
					std::lock_guard guard(presentLock);
					const uint64_t before = presenter->PresentValue();
					// Reflex and DLSS-G read the present's frame from PresentStart.
					if (markerFrame)
						Streamline::GetSingleton()->SetPCLMarkerForFrame(Streamline::PclMarker::PresentStart, markerFrame);
					lastPresent = {};
					PresentLocked(a_syncInterval, source);
					if (markerFrame)
						Streamline::GetSingleton()->SetPCLMarkerForFrame(Streamline::PclMarker::PresentEnd, markerFrame);
					presentTaskStats.Add(std::chrono::steady_clock::now() - start);
					const uint64_t after = presenter->PresentValue();
					if (lastPresent.presentedNs)
						PresentTrace::OnPresent(frame, lastPresent.presentedNs, lastPresent.acquireMs, lastPresent.callMs, presenter->Timeline().Get(), after);
					LogPresentStats();
					pacedCopies[queued % kPacedPresents].store(after != before ? after : 0, std::memory_order_release);
				}
				LeaveWaiting();
				donePresents.fetch_add(1, std::memory_order_release);
				donePresents.notify_all();
			});
			return S_OK;
		}

		void NativeState::LogPresentStats()
		{
			static auto s_last = std::chrono::steady_clock::now();
			const auto now = std::chrono::steady_clock::now();
			if (now - s_last < std::chrono::seconds(10))
				return;
			const double seconds = std::chrono::duration<double>(now - s_last).count();
			s_last = now;
			const auto count = presentTaskStats.count;
			const auto lag = presentLagStats.Take();
			const auto task = presentTaskStats.Take();
			const auto slots = RenderGraphRuntime::Get().TakeSlotWaits();
			logger::info("[ORG native] queued presents: {:.1f}/s; swap chain Present {}, the whole present {}, queued to run {}; {}; waits for a frame slot: {}, {:.2f} ms",
				static_cast<double>(count) / seconds, presentCallStats.Take(), task, lag, PresentTrace::TakeSummary(), slots.count, slots.ns / 1e6);
		}

		void NativeState::PresentLocked(UINT a_syncInterval, const PresentSource& a_source)
		{
			if (waitingReplacement && presenter->WindowDrawable()) {
				// A copy, since ReplacePresentation clears it. A newer request is queued behind this present.
				if (const Replacement waiting = *waitingReplacement; waiting.serial == FrameGen::NativePresenter::Get().RequestedSerial())
					ReplacePresentation(waiting.config, waiting.serial);
				else
					waitingReplacement.reset();
			}
			KeepImageCount(a_syncInterval > 0);
			// With another colour space the picture would show HDR10's values as SDR ones or the other way round, so the screen keeps the last
			// frame until a revision brings both together.
			auto& shown = presenter->Swapchain();
			const bool agrees = shown && (shown->ColorSpace() == rhi::SwapchainColorSpace::Hdr10St2084) == a_source.hdr10;
			// A lost device is already reported, and the game's frame still ends.
			NotePresenterOutcome(presenter->Present(backBuffer && agrees ? a_source.graph.get() : nullptr, a_source.graph, a_source.width, a_source.height,
				a_syncInterval > 0));
			LogPacing();
			// The layer makes and shows frames of its own, on its own queues.
			if (auto&& chain = presenter->Swapchain(); chain && chain->Caps().presentationLayer)
				org::capture::NoteOpaque("frame generation", {});
		}

		void NativeState::FillDesc(DXGI_SWAP_CHAIN_DESC& a_out) const
		{
			a_out = {};
			a_out.BufferDesc.Width = width;
			a_out.BufferDesc.Height = height;
			a_out.BufferDesc.Format = format;
			a_out.SampleDesc = { 1, 0 };
			a_out.BufferUsage = DXGI_USAGE_SHADER_INPUT | DXGI_USAGE_RENDER_TARGET_OUTPUT;
			a_out.BufferCount = bufferCount;
			a_out.OutputWindow = window;
			a_out.Windowed = TRUE;
			a_out.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
			a_out.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
		}

		/** @brief Without sRGB, so the present copies between equal formats. */
		DXGI_FORMAT BackBufferFormat(DXGI_FORMAT a_format)
		{
			switch (a_format) {
			case DXGI_FORMAT_R10G10B10A2_UNORM:
				return DXGI_FORMAT_R10G10B10A2_UNORM;
			case DXGI_FORMAT_B8G8R8A8_UNORM:
			case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
				return DXGI_FORMAT_B8G8R8A8_UNORM;
			default:
				return DXGI_FORMAT_R8G8B8A8_UNORM;
			}
		}

		HRESULT SwapChainPresent(UINT a_syncInterval, UINT a_flags)
		{
			return g_device->Present(a_syncInterval, a_flags);
		}

		HRESULT SwapChainGetBuffer(UINT a_buffer, REFIID a_riid, void** a_out)
		{
			if (!a_out)
				return E_POINTER;
			*a_out = nullptr;
			// FLIP_DISCARD allows only buffer 0.
			if (a_buffer != 0 || !g_device->backBuffer)
				return DXGI_ERROR_INVALID_CALL;
			return g_device->backBuffer->QueryInterface(a_riid, a_out);
		}

		HRESULT SwapChainResizeBuffers(UINT a_count, UINT a_width, UINT a_height, DXGI_FORMAT a_format, UINT)
		{
			Streamline::GetSingleton()->TurnDLSSGOffBeforeSwapchainChange();
			NativeState::ResizeRequest request;
			HRESULT result;
			{
				std::lock_guard guard(g_device->presentLock);
				result = g_device->Resize(a_count, a_width, a_height, a_format == DXGI_FORMAT_UNKNOWN ? DXGI_FORMAT_UNKNOWN : BackBufferFormat(a_format), request);
			}
			if (SUCCEEDED(result))
				g_device->QueueSwapchainResize(request);
			return result;
		}

		HRESULT SwapChainGetDesc(DXGI_SWAP_CHAIN_DESC* a_out)
		{
			g_device->FillDesc(*a_out);
			return S_OK;
		}

		namespace
		{
			/** @brief a_adapter's output that shows a_monitor, or null. An empty a_first gets its first output. */
			winrt::com_ptr<IDXGIOutput> OutputOf(IDXGIAdapter& a_adapter, HMONITOR a_monitor, winrt::com_ptr<IDXGIOutput>& a_first)
			{
				winrt::com_ptr<IDXGIOutput> output;
				for (UINT i = 0; SUCCEEDED(a_adapter.EnumOutputs(i, output.put())); ++i, output = nullptr) {
					DXGI_OUTPUT_DESC desc{};
					if (SUCCEEDED(output->GetDesc(&desc)) && desc.Monitor == a_monitor)
						return output;
					if (!a_first)
						a_first = output;
				}
				return nullptr;
			}
		}

		HRESULT SwapChainGetContainingOutput(IDXGIOutput** a_out)
		{
			if (!a_out)
				return E_POINTER;
			*a_out = nullptr;
			const HMONITOR monitor = ::MonitorFromWindow(g_device->window, MONITOR_DEFAULTTONEAREST);
			winrt::com_ptr<IDXGIOutput> first;
			if (g_device->adapter)
				if (auto output = OutputOf(*g_device->adapter, monitor, first)) {
					*a_out = output.detach();
					return S_OK;
				}
			// With several GPUs the monitor can hang on another one, whose output has the right size, refresh rate and HDR state. A new factory also
			// lists what was plugged in since the start.
			winrt::com_ptr<IDXGIFactory1> factory;
			if (SUCCEEDED(::CreateDXGIFactory1(IID_PPV_ARGS(factory.put())))) {
				winrt::com_ptr<IDXGIAdapter> adapter;
				for (UINT i = 0; SUCCEEDED(factory->EnumAdapters(i, adapter.put())); ++i, adapter = nullptr) {
					winrt::com_ptr<IDXGIOutput> other;
					if (auto output = OutputOf(*adapter, monitor, other)) {
						*a_out = output.detach();
						return S_OK;
					}
				}
			}
			// No GPU lists the window's monitor: one of this GPU's outputs has to do. Logged once per monitor.
			static std::atomic<HMONITOR> logged{ nullptr };
			if (logged.exchange(monitor, std::memory_order_relaxed) != monitor)
				logger::warn("[Display] the game asked for the window's output, and got {}: {}",
					first ? "the first output of its own GPU instead" : "none", Util::SystemInfo::WindowOutputOf(g_device->window, AdapterLuid()).Describe());
			if (!first)
				return DXGI_ERROR_NOT_FOUND;
			*a_out = first.detach();
			return S_OK;
		}

		HRESULT SwapChainGetFactory(REFIID a_riid, void** a_out)
		{
			if (!a_out)
				return E_POINTER;
			*a_out = nullptr;
			return g_device->adapter ? g_device->adapter->GetParent(a_riid, a_out) : DXGI_ERROR_NOT_FOUND;
		}

		// Wraps as DXGI's does.
		UINT SwapChainLastPresentCount() { return static_cast<UINT>(g_device->queuedPresents.load(std::memory_order_relaxed)); }
	}

	std::shared_ptr<org::VersionedTexture> BackBufferSlot()
	{
		return g_device ? g_device->backBufferSlot : nullptr;
	}

	void AdoptBackBufferSlot(const std::shared_ptr<org::VersionedTexture>& a_slot, winrt::com_ptr<ID3D11Texture2D> a_field)
	{
		if (g_device)
			g_device->AdoptBackBufferSlot(a_slot, std::move(a_field));
	}

	DXGI_FORMAT DeclaredBackBufferFormat()
	{
		return g_device ? g_device->format : DXGI_FORMAT_UNKNOWN;
	}

	void ResizeSwapChain(std::uint32_t a_width, std::uint32_t a_height)
	{
		// 0 and UNKNOWN keep the count and format.
		if (FAILED(SwapChainResizeBuffers(0, a_width, a_height, DXGI_FORMAT_UNKNOWN, 0)))
			RenderGraph::Fatal("native device", fmt::format("the swap chain could not take the window's size {}x{}", a_width, a_height));
	}

	HRESULT Present(UINT a_syncInterval, UINT a_flags)
	{
		return g_device ? g_device->Present(a_syncInterval, a_flags) : E_FAIL;
	}

	void PacePresent()
	{
		if (g_device && RenderGraphRuntime::Get().QueuesPresent())
			g_device->PaceQueuedPresent(FreeSlice::On());
	}

	bool EmitCommands(void (*a_record)(void*, rhi::CommandList&), void* a_user, const rhi::TimelinePoint* a_waits, std::uint32_t a_waitCount,
		const rhi::TimelinePoint* a_signals, std::uint32_t a_signalCount, const char* a_label)
	{
		if (!g_device)
			return false;
		const std::string label = a_label ? a_label : "CS native commands";
		const Immediate::Work work{ .waits = { a_waits, a_waitCount }, .signals = { a_signals, a_signalCount }, .bindHeaps = false };
		const auto record = [&](rhi::CommandList& a_list, const Immediate::Descriptors&) {
			auto full = rhi::FullMemoryBarrier();
			rhi::BarrierBatch barriers{};
			barriers.globals = { &full, 1u };
			a_list.Barriers(barriers);
			if (a_record)
				a_record(a_user, a_list);
			a_list.Barriers(barriers);
		};
		// The render owner's commands follow its epochs on the submission thread, and use no context slot.
		if (RenderGraphRuntime::Get().QueuesSubmissions())
			return ::RenderGraph::ExternalWork::SubmitInOrder(label, {}, [&](rhi::CommandList& a_list) {
				BeginLabel(a_list, label);
				record(a_list, {});
				EndLabel(a_list); }, {}, work.signals, work.waits);
		return g_device->immediate.Run(label, work, record, {}) != 0;
	}
}
