#include "ScreenshotPasses.h"

#include <DirectXTex.h>

#include <cstring>
#include <vector>

bool ScreenshotPasses::Crop(const Pixels& a_pixels, std::uint32_t a_x, std::uint32_t a_y, std::uint32_t a_width, std::uint32_t a_height, DXGI_FORMAT a_format,
	DirectX::ScratchImage& a_image)
{
	const std::size_t bytesPerPixel = DirectX::BitsPerPixel(a_format) / 8;
	if (bytesPerPixel == 0 || a_width == 0 || a_height == 0 || a_x + a_width > a_pixels.width || a_y + a_height > a_pixels.height)
		return false;
	const std::size_t rowBytes = static_cast<std::size_t>(a_width) * bytesPerPixel;
	// The last row's end must be inside the readback.
	const std::size_t lastRowEnd = static_cast<std::size_t>(a_y + a_height - 1) * a_pixels.rowPitch +
	                               static_cast<std::size_t>(a_x) * bytesPerPixel + rowBytes;
	if (lastRowEnd > a_pixels.data.size())
		return false;
	if (FAILED(a_image.Initialize2D(a_format, a_width, a_height, 1, 1)))
		return false;
	const auto* destImage = a_image.GetImage(0, 0, 0);
	if (!destImage || destImage->rowPitch < rowBytes)
		return false;
	const auto* source = reinterpret_cast<const std::uint8_t*>(a_pixels.data.data()) + static_cast<std::size_t>(a_x) * bytesPerPixel;
	for (std::size_t row = 0; row < a_height; ++row)
		std::memcpy(destImage->pixels + row * destImage->rowPitch, source + (a_y + row) * a_pixels.rowPitch, rowBytes);
	return true;
}

void ScreenshotPasses::Pixels::Own()
{
	auto bytes = std::make_shared<const std::vector<std::byte>>(data.begin(), data.end());
	data = *bytes;
	hold = std::move(bytes);
}

// volk must precede every Vulkan header in this translation unit.
#include <rhi_interop_vulkan.h>

#include "EnginePorts/Targets/EngineTargetSet.h"
#include "EnginePorts/UiTargets.h"
#include "Globals.h"
#include "RenderGraph/AnchorPasses.h"
#include "RenderGraph/Frame/Declare.h"
#include "RenderGraph/Frame/Observed.h"
#include "RenderGraph/Frame/Variables.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/FrameStaging.h"
#include "RenderGraph/GraphResources.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "RenderGraph/RunGate.h"
#include "Snapshot/Publication.h"
#include "State.h"

#include <OpenRenderGraph/Host/GpuPoint.h>
#include <OpenRenderGraph/Host/HostAccess.h>
#include <OpenRenderGraph/Host/HostOptions.h>
#include <OpenRenderGraph/Runtime.h>
#include <Render/PassBuilders.h>
#include <RenderPasses/Base/TypedRenderGraphPass.h>
#include <Resources/Buffers/Buffer.h>
#include <Resources/ExternalTextureResource.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

namespace
{
	constexpr const char* kClientId = "cs.screenshot";
	// The clean scene's copy, at the UI stage's FrameGeneration step (RecipeTable.h).
	constexpr const char* kCleanClientId = "cs.screenshot.clean";
	// How long a capture may wait for its copy and readback before it is reported lost: both this many capture points and this
	// much time. At a few hundred frames a second the points alone pass in two seconds, shorter than a revision that brings
	// the copy's registration can take while programs still compile on a cold shader store.
	constexpr std::uint64_t kPatience = 600;
	constexpr std::chrono::seconds kPatienceTime{ 30 };
	// Readback buffers for single captures. A burst asks for more (SetRing), since a readback takes about eight capture points.
	constexpr std::size_t kBuffers = 2;
	constexpr std::size_t kNoBuffer = ~std::size_t(0);

	/** @brief Armed at a capture point, copied by the run that took it, read back once that run's work is done. */
	struct Request
	{
		std::uint64_t id = 0;
		std::uint64_t armedAt = 0;  // the capture point's number
		std::chrono::steady_clock::time_point armedTime;
		ScreenshotPasses::OnPixels onPixels;
		std::size_t buffer = kNoBuffer;
		std::uint32_t width = 0, height = 0, rowPitch = 0;
		std::uint32_t arraySlice = 0;   // the source's array slice: a cube face's
		ScreenshotPasses::Frame frame;  // the render frame whose run copied it, set by the commit
		bool taken = false;             // a run committed it, so the copy is in that run's recording
		std::uint64_t takenAt = 0;
		bool lost = false;       // its source was gone when a run came to copy it
		bool submitted = false;  // that run was submitted, so point is set
		org::GpuPoint point;
	};

	/** @brief What the capture copy's registration depends on: the source SetSource last set. */
	struct CaptureKey
	{
		std::uint64_t source = 0;
		bool operator==(const CaptureKey&) const = default;
	};

	struct Shared
	{
		// Render thread. A change rebuilds the client.
		FrameAnchors::Texture source;
		std::uint32_t width = 0, height = 0, texelBytes = 0, rowPitch = 0;
		std::vector<std::shared_ptr<org::Buffer>> buffers;
		// Stored by the commit for the pass recorded at execution.
		RenderGraph::RunSlots<Request> runs;
		// Render thread.
		std::shared_ptr<Request> armed;
		// Render thread: the capture points so far.
		std::uint64_t points = 0;
		// Render thread. The source's twin when the graph owns it (the clean scene), for the client's graph.
		const GraphResources::Texture2D* own = nullptr;
		// Render thread. SetSource raises wanted for a new source. Each registration keeps the key it was made for.
		std::uint64_t wanted = 0;
		// SetSource observes wanted. The client's key reads it, so a new source is an event.
		RenderGraph::Frame::Observed<std::uint64_t> wantedSeen{ "Screenshot.Source" };
		// The capture copy, declared on the source SetSource observes (an interim until the source is a variable).
		RenderGraph::Frame::DeclaredClientOf<const CaptureKey> client;
	};

	namespace Vars = RenderGraph::Frame::Vars;

	/** @brief What the clean copy's registration depends on. */
	struct CleanKey
	{
		Vars::Extent2D display{};      // the copy's size
		FrameAnchors::Texture source;  // kFRAMEBUFFER's slot (Engine::UiTargets), stable for the session
		bool operator==(const CleanKey&) const = default;
	};

	/** @brief The clean scene: its texture, its client and the copy's state, shared with the client's callbacks. Render thread. */
	struct CleanScene
	{
		RenderGraph::Frame::DeclaredTexture2D texture;
		// Each registration keeps its key. The copy reads the adopted one's (Adopted()), cleared with the client.
		RenderGraph::Frame::DeclaredClientOf<const CleanKey> client;
		std::shared_ptr<RenderGraph::RunGate> gate;
		bool armed = false;          // SnapshotCleanScene is running the anchor for it
		std::uint32_t copied = ~0u;  // the frame whose run's commit opened the copy
		// Whether a capture or the crop preview wants the scene (WantCleanScene). The texture exists only then.
		RenderGraph::Frame::Observed<bool> wanted{ "Screenshot.CleanSceneWanted" };
	};

	struct CaptureBindings
	{
		org::ResourceBindingToken source;
	};

	struct CaptureFrame
	{
		std::shared_ptr<Shared> shared;
	};

	/** @brief Recorded at execution from the capture the commit stored. A run without one skips. The buffers are declared at build, so nothing is re-prepared per capture. */
	class CapturePass final : public org::TypedRenderGraphPass<CapturePass, CaptureFrame, CaptureBindings>
	{
	public:
		CapturePass(std::shared_ptr<Shared> a_shared, FrameAnchors::Texture a_source, std::vector<std::shared_ptr<org::Buffer>> a_buffers) :
			shared(std::move(a_shared)), source(std::move(a_source)), buffers(std::move(a_buffers)) {}

		CaptureBindings Declare(org::PassBuilder& a_builder)
		{
			a_builder.PreferQueue(org::QueueKind::Graphics);
			CaptureBindings bindings{};
			bindings.source = a_builder.CopySource(source);
			for (const auto& buffer : buffers)
				if (buffer)
					a_builder.CopyDestination(buffer);
			return bindings;
		}

		void Revision(std::vector<std::uint64_t>&) const {}

		CaptureFrame Prepare(const CaptureBindings&, const org::PassPrepareContext&) const { return { shared }; }

		// A late recording worker may record it: Record reads only its run's request and the buffers fixed at build.
		static constexpr bool kRecordOnWorker = true;

		static bool SkipsAtExecution(const CaptureBindings&, const CaptureFrame& a_frame, const org::PassRecordContext& a_recording)
		{
			return !a_frame.shared || !a_frame.shared->runs.Holds(a_recording.Run());
		}

		static void Record(const CaptureBindings& a_bindings, const CaptureFrame& a_frame, org::PassRecordContext& a_recording)
		{
			if (!a_frame.shared)
				return;
			const auto request = a_frame.shared->runs.Take(a_recording.Run());
			if (!request || request->buffer >= a_frame.shared->buffers.size() || !a_frame.shared->buffers[request->buffer])
				return;
			rhi::BufferTextureCopyFootprint copy{};
			copy.texture = a_recording.Resolve(a_bindings.source).GetHandle();
			copy.buffer = a_frame.shared->buffers[request->buffer]->GetAPIResource().GetHandle();
			copy.mip = 0;
			copy.arraySlice = request->arraySlice;
			copy.footprint = { 0, request->rowPitch, request->width, request->height, 1 };
			a_recording.Commands().CopyTextureToBuffer(copy);
		}

	private:
		std::shared_ptr<Shared> shared;
		FrameAnchors::Texture source;
		std::vector<std::shared_ptr<org::Buffer>> buffers;
	};
}

struct ScreenshotPasses::Impl
{
	std::shared_ptr<Shared> shared = std::make_shared<Shared>();
	std::uint64_t nextId = 0;
	std::vector<std::shared_ptr<Request>> outstanding;  // taken, not read back yet
	std::size_t ring = kBuffers;                        // readback buffers SetSource makes (SetRing)
	// Buffers whose mapped bytes a capture's pixels still show (Pixels::hold). The render thread unmaps one once nobody else holds it.
	std::vector<std::shared_ptr<const std::shared_ptr<org::Buffer>>> lent;

	// The pre-UI clean scene: kFRAMEBUFFER's copy at the FrameGeneration anchor.
	std::shared_ptr<CleanScene> clean;
};

ScreenshotPasses::ScreenshotPasses() = default;
ScreenshotPasses::~ScreenshotPasses() = default;

namespace
{
	/**
	* @brief Whether the run copies with the current registration. Without the stages the anchor runs whatever graph it built,
	* so a capture taken before the new build switches in would read back an unwritten, black buffer. A source set since the
	* last registration waits for the registration the next revision makes.
	*/
	bool CopyBuilt(const Shared& a_shared)
	{
		const auto held = a_shared.client.Held(FrameAnchors::Anchor::Capture);
		return held && held->source == a_shared.wanted;
	}

	/**
	* @brief The capture copy's registration for the current source, made when a revision starts. With the UI
	* stage the Capture anchor is its step after the overlay. Otherwise it runs its own epoch.
	*/
	void MakeClient(const std::shared_ptr<Shared>& a_shared, FrameAnchors::ClientDesc& a_client)
	{
		RenderGraph::AnchorPasses::Builder builder(FrameAnchors::Anchor::Capture, kClientId, 100);
		builder.Add("copy", FrameAnchors::PassKind::Copy, [a_shared, source = a_shared->source, buffers = a_shared->buffers]() -> std::shared_ptr<org::RenderPass> {
			return source ? std::make_shared<CapturePass>(a_shared, source, buffers) : nullptr;
		});
		a_client.id = kClientId;
		a_client.passes = builder.Take();
		for (auto& pass : a_client.passes)
			pass.atExecution = true;
		// Work only while a capture waits for a run.
		a_client.active = [weak = std::weak_ptr<Shared>(a_shared)] {
			const auto owner = weak.lock();
			return owner && owner->armed != nullptr;
		};
		// A graph-owned source is registered with the graph by name.
		a_client.registerResources = [own = a_shared->own](org::RenderGraph& a_graph) {
			if (own)
				own->Register(a_graph);
		};
		a_client.commit = [weak = std::weak_ptr<Shared>(a_shared)](const FrameAnchors::Point&) {
			const auto owner = weak.lock();
			if (!owner || !owner->armed || !CopyBuilt(*owner))
				return;
			auto request = std::exchange(owner->armed, nullptr);
			// The source's version in this run can be smaller than the size the capture was armed at (a resize or a change of HDR
			// adopted since), and the copy must stay inside it. The buffer holds the armed size, so a smaller copy fits.
			const auto width = owner->source.Width(), height = owner->source.Height();
			// One texel stands for a texture that does not exist in this state of HDR.
			if (width <= 1 && height <= 1) {
				request->lost = true;
				return;
			}
			request->width = (std::min)(request->width, width);
			request->height = (std::min)(request->height, height);
			request->taken = true;
			request->takenAt = owner->points;
			const auto& render = Snapshot::Render();
			request->frame = { .present = globals::state->frameCount,
				.renderFrame = render.frame,
				.snapshot = Snapshot::CurrentId(),
				.rendersOfSnapshot = render.rendersOfSnapshot,
				.repeat = render.repeat };
			owner->runs.Store(RenderGraph::RunGate::Current(), request);
		};
		// No executed callback: the next capture point takes the GPU point, which covers the run.
	}

	/** @brief Setup. The capture copy follows the source SetSource sets. */
	RenderGraph::Frame::DeclaredClientOf<const CaptureKey> DeclareCaptureClient(const std::shared_ptr<Shared>& a_shared)
	{
		const std::weak_ptr<Shared> weak = a_shared;
		return RenderGraph::Frame::DeclareClient<CaptureKey, const CaptureKey>(
			kClientId, RenderGraph::Frame::DependsOn(a_shared->wantedSeen.Var()),
			[weak](const RenderGraph::Frame::Inputs& a_in) -> std::optional<CaptureKey> {
				const auto owner = weak.lock();
				if (!owner)
					return std::nullopt;
				// Null before the first SetSource: no source yet.
				const auto* wanted = owner->wantedSeen.Get(a_in);
				return CaptureKey{ wanted ? *wanted : 0 };
			},
			[weak](const CaptureKey& a_key, FrameAnchors::ClientDesc& a_client) -> std::shared_ptr<const CaptureKey> {
				const auto owner = weak.lock();
				if (!owner)
					return nullptr;
				MakeClient(owner, a_client);
				return std::make_shared<const CaptureKey>(a_key);
			});
	}

	/** @brief Defined with the clean scene's copy, below. */
	std::shared_ptr<CleanScene> DeclareCleanScene();
}

void ScreenshotPasses::Setup()
{
	if (!BeginSetup())
		return;
	auto state = std::make_unique<Impl>();
	// No pass until the first capture names a source. The client registers at the first revision.
	state->shared->client = DeclareCaptureClient(state->shared);
	state->clean = DeclareCleanScene();
	impl = std::move(state);
	logger::info("[ORG] Screenshot: captures are read back through the render graph (a pass of the UI stage)");
}

bool ScreenshotPasses::SetSource(const Source& a_source)
{
	auto& state = *impl;
	auto& shared = *state.shared;
	const auto& source = a_source.texture;
	const auto width = source.Width(), height = source.Height();
	const auto bytes = rhi::FormatByteSize(source.Format());
	if (!width || !height || !bytes)
		return false;
	const auto rowPitch = (width * bytes + 255u) & ~255u;
	if (source == shared.source && shared.width == width && shared.height == height && shared.texelBytes == bytes &&
		shared.buffers.size() == state.ring)
		return true;
	// The copy pass of the running build may still write the old buffers.
	if (!state.outstanding.empty() || shared.armed)
		return false;
	shared.source = source;
	shared.own = source == CleanSceneTexture() ? state.clean->texture.Get() : nullptr;
	shared.width = width;
	shared.height = height;
	shared.texelBytes = bytes;
	shared.rowPitch = rowPitch;
	shared.buffers.assign(state.ring, nullptr);
	for (std::size_t i = 0; i < state.ring; ++i) {
		shared.buffers[i] = org::Buffer::CreateShared(rhi::ContentLifetime::Transient, rhi::HeapType::Readback, std::uint64_t(rowPitch) * height);
		if (!shared.buffers[i])
			return false;
		shared.buffers[i]->SetName(fmt::format("cs.screenshot.readback{}", i));
	}
	// A capture waits for the registration the next revision makes, and for its build.
	shared.wantedSeen.Observe(++shared.wanted);
	logger::info("[ORG] Screenshot: the copy now reads {} ({}x{}, {} bytes a texel) into {} buffers; its registration and build switch in before the next capture copies",
		a_source.description, width, height, bytes, state.ring);
	return true;
}

namespace
{
	/** @brief kNoBuffer when none is free. */
	std::size_t FreeBuffer(const Shared& a_shared, const std::vector<std::shared_ptr<Request>>& a_outstanding,
		const std::vector<std::shared_ptr<const std::shared_ptr<org::Buffer>>>& a_lent)
	{
		for (std::size_t i = 0; i < a_shared.buffers.size(); ++i)
			if (std::ranges::none_of(a_outstanding, [&](const auto& a_request) { return a_request->buffer == i; }) &&
				std::ranges::none_of(a_lent, [&](const auto& a_buffer) { return *a_buffer == a_shared.buffers[i]; }))
				return i;
		return kNoBuffer;
	}

	/** @brief Taps when a tap now commits, with the UI stage open or the anchor's own epoch. */
	void TryTake(Shared& a_shared)
	{
		if (!a_shared.armed)
			return;
		if (!CopyBuilt(a_shared))
			return;
		// In the UI stage, a tap commits only while its window is open with a build that holds the copy.
		if (!FrameAnchors::Place(kClientId).built)
			return;
		(void)FrameAnchors::Run(FrameAnchors::Anchor::Capture);
	}
}

void ScreenshotPasses::SetRing(std::size_t a_buffers)
{
	if (impl)
		impl->ring = std::max(impl->ring, a_buffers);
}

bool ScreenshotPasses::Ready(const Source& a_source)
{
	if (!IsActive() || !a_source.texture)
		return false;
	auto& state = *impl;
	return SetSource(a_source) && CopyBuilt(*state.shared) && !state.shared->armed && state.outstanding.empty() &&
	       FrameAnchors::Place(kClientId).built;
}

ScreenshotPasses::Taken ScreenshotPasses::Capture(const Source& a_source, OnPixels a_onPixels, bool a_burst)
{
	if (!a_source.texture || !IsActive())
		return Taken::Unsupported;
	auto& state = *impl;
	auto& shared = *state.shared;
	// Every capture in flight ends, read back or lost, so a busy graph takes this one later.
	const bool inFlight = shared.armed || !state.outstanding.empty();
	if (!SetSource(a_source))
		return inFlight ? Taken::Busy : Taken::Unsupported;
	if (shared.armed)
		return Taken::Busy;
	const auto buffer = FreeBuffer(shared, state.outstanding, state.lent);
	if (buffer == kNoBuffer)
		return Taken::Busy;
	auto request = std::make_shared<Request>();
	request->id = ++state.nextId;
	request->armedAt = shared.points;
	request->armedTime = std::chrono::steady_clock::now();
	request->onPixels = std::move(a_onPixels);
	request->buffer = buffer;
	request->width = shared.width;
	request->height = shared.height;
	request->rowPitch = shared.rowPitch;
	request->arraySlice = a_source.cubeFace >= 0 ? static_cast<std::uint32_t>(a_source.cubeFace) : 0u;
	shared.armed = request;
	state.outstanding.push_back(request);
	// Otherwise taken at a later capture point.
	TryTake(shared);
	if (!a_burst)
		logger::info("[ORG] Screenshot: capture {} {}", request->id, request->taken ? "copied on the render graph" : "waits for a run that holds its copy");
	return Taken::Yes;
}

void ScreenshotPasses::Poll()
{
	if (!impl)
		return;
	auto& state = *impl;
	auto& shared = *state.shared;
	// Captures committed from here on get this number.
	const struct Next
	{
		Shared& shared;
		~Next() { ++shared.points; }
	} next{ shared };
	std::erase_if(state.lent, [](const auto& a_buffer) {
		if (a_buffer.use_count() != 1)
			return false;
		// The lane's last read came before it let go.
		std::atomic_thread_fence(std::memory_order_acquire);
		(*a_buffer)->GetAPIResource().Unmap(0, 0);
		return true;
	});
	TryTake(shared);
	std::vector<std::shared_ptr<Request>> lost;
	std::erase_if(state.outstanding, [&](const std::shared_ptr<Request>& a_request) {
		if (a_request->lost)
			lost.push_back(a_request);
		return a_request->lost;
	});
	for (const auto& request : lost) {
		logger::error("[ORG] Screenshot: capture {}'s source was gone before its copy; it is lost", request->id);
		request->onPixels({});
	}
	if (state.outstanding.empty())
		return;
	// Its run was submitted since, so the point submitted by now covers its copy.
	if (auto* host = RenderGraphRuntime::Get().Host())
		for (const auto& request : state.outstanding)
			if (request->taken && !request->submitted && request->takenAt < shared.points) {
				request->point = org::host::SubmittedPoint(*host);
				request->submitted = true;
			}
	std::vector<std::shared_ptr<Request>> done;
	for (const auto& request : state.outstanding)
		if (request->submitted && request->point.Reached())
			done.push_back(request);
	for (const auto& request : done) {
		std::erase(state.outstanding, request);
		const auto& buffer = shared.buffers[request->buffer];
		void* mapped = nullptr;
		if (buffer)
			buffer->GetAPIResource().Map(&mapped);
		if (!mapped) {
			logger::error("[ORG] Screenshot: capture {}'s readback could not be mapped; it is lost", request->id);
			request->onPixels({});
			continue;
		}
		Pixels pixels{};
		pixels.rowPitch = request->rowPitch;
		pixels.width = request->width;
		pixels.height = request->height;
		pixels.frame = request->frame;
		const auto size = std::size_t(request->rowPitch) * request->height;
		pixels.data = { static_cast<const std::byte*>(mapped), size };
		pixels.hold = state.lent.emplace_back(std::make_shared<const std::shared_ptr<org::Buffer>>(buffer));
		logger::debug("[ORG] Screenshot: capture {} read back ({}x{}, {} bytes) after {} capture points", request->id, pixels.width, pixels.height, size,
			shared.points - request->armedAt);
		request->onPixels(std::move(pixels));
	}
	const auto now = std::chrono::steady_clock::now();
	std::erase_if(state.outstanding, [&](const std::shared_ptr<Request>& a_request) {
		if (shared.points - a_request->armedAt < kPatience || now - a_request->armedTime < kPatienceTime)
			return false;
		logger::error("[ORG] Screenshot: capture {} was not read back after {} capture points and {} s; it is lost", a_request->id, shared.points - a_request->armedAt,
			std::chrono::duration_cast<std::chrono::seconds>(now - a_request->armedTime).count());
		if (shared.armed == a_request)
			shared.armed.reset();
		a_request->onPixels({});
		return true;
	});
}

namespace
{
	/** @brief The clean copy's registration for a_key: one gated copy, opened only by a commit SnapshotCleanScene armed. */
	void MakeCleanClient(const std::shared_ptr<CleanScene>& a_clean, const CleanKey& a_key, FrameAnchors::ClientDesc& a_client)
	{
		auto& clean = *a_clean;
		RenderGraph::AnchorPasses::Builder builder(FrameAnchors::Anchor::FrameGeneration, kCleanClientId, 100, nullptr, clean.gate);
		builder.Add(RenderGraph::AnchorPasses::Copy{ .name = "copy",
			.source = a_key.source,
			.target = RenderGraph::AnchorPasses::TextureOf(*clean.texture),
			.gate = 0u });
		a_client.passes = builder.TakeOrFatal("Screenshot");
		a_client.gates = { clean.gate };
		a_client.registerResources = [twin = clean.texture.Get()](org::RenderGraph& a_graph) { twin->Register(a_graph); };
		const std::weak_ptr<CleanScene> weak = a_clean;
		a_client.active = [weak] {
			const auto current = weak.lock();
			return current && current->armed;
		};
		a_client.commit = [weak](const FrameAnchors::Point&) {
			const auto current = weak.lock();
			if (!current || !current->armed)
				return;
			current->gate->OpenDraw(0);
			current->copied = globals::state->frameCount;
		};
		// The UI stage's frame generation step also takes the hudless copy's tap in the same frame.
		a_client.repeats = true;
		// Every registration shares the gate and the commit. A registration for a new key taps as the one the frame's build holds
		// (by id). SnapshotCleanScene copies only while that one fits the source.
		logger::info("[ORG] Screenshot: the clean scene's copy is made for the next revision ({}x{})", a_key.display.width, a_key.display.height);
	}

	/**
	* @brief Declares the clean scene's texture and client, once, at setup. Fatal when it cannot.
	* kFRAMEBUFFER is the back buffer here. Its format is fixed when the swap chain is made (R10G10B10A2 with HDR Display
	* loaded), so only its size follows a variable. The clean scene is read only in SDR, so with HDR on the texture is one
	* texel and there is no client.
	*/
	std::shared_ptr<CleanScene> DeclareCleanScene()
	{
		using namespace RenderGraph::Frame;
		const D3D11_TEXTURE2D_DESC desc{ .Width = 1,
			.Height = 1,
			.MipLevels = 1,
			.ArraySize = 1,
			.Format = RenderGraph::Engine::Targets::FramebufferFormat(),
			.SampleDesc = { .Count = 1 },
			.Usage = D3D11_USAGE_DEFAULT,
			.BindFlags = D3D11_BIND_SHADER_RESOURCE };
		auto clean = std::make_shared<CleanScene>();
		clean->gate = RenderGraph::RunGate::Create("cs.screenshot.clean.gate");
		const std::weak_ptr<CleanScene> weak = clean;
		// The display size while something wants it in SDR, else one texel (the existence rule).
		clean->texture = DeclareTexture2D("Screenshot::CleanScene", DisplaySized(desc), GraphResources::Options{ .lifetime = GraphResources::Lifetime::Persistent },
			ExistsWhen(DependsOn(Vars::HdrEnabled(), clean->wanted.Var()), [weak](const Inputs& a_in) {
				const auto current = weak.lock();
				const auto* wanted = current ? current->wanted.Get(a_in) : nullptr;
				return wanted && *wanted && !a_in.Get(Vars::HdrEnabled());
			}));
		if (!clean->texture->Versioned())
			RenderGraph::Fatal(ScreenshotPasses::kName,
				fmt::format("the clean scene's texture could not be declared (format {})", static_cast<int>(desc.Format)));
		clean->client = DeclareClient<CleanKey, const CleanKey>(
			kCleanClientId, DependsOn(Vars::DisplaySize(), Vars::HdrEnabled()),
			[weak](const Inputs& a_in) -> std::optional<CleanKey> {
				const auto current = weak.lock();
				if (!current)
					return std::nullopt;
				// No client, so none is adopted from here on.
				if (a_in.Get(Vars::HdrEnabled()))
					return std::nullopt;
				// kFRAMEBUFFER's slot never changes, so a new display size is only a new version of it.
				auto source = RenderGraph::Engine::UiTargets::Current(a_in).backBuffer;
				if (!source)
					RenderGraph::Fatal(ScreenshotPasses::kName, "kFRAMEBUFFER has no graph slot for the clean scene's copy");
				return CleanKey{ a_in.Get(Vars::DisplaySize()), std::move(source) };
			},
			[weak](const CleanKey& a_key, FrameAnchors::ClientDesc& a_client) -> std::shared_ptr<const CleanKey> {
				const auto current = weak.lock();
				if (!current)
					return nullptr;
				MakeCleanClient(current, a_key, a_client);
				return std::make_shared<const CleanKey>(a_key);
			},
			[](const CleanKey& a_key, const CleanKey&) {
				logger::info("[ORG] Screenshot: the clean scene's copy switches in with the revision adopted at frame {} ({}x{})", globals::state->frameCount,
					a_key.display.width, a_key.display.height);
			});
		return clean;
	}
}

void ScreenshotPasses::WantCleanScene(bool a_wanted)
{
	if (!IsActive())
		return;
	// A capture in flight may still copy from it.
	const bool reads = impl->shared->own && !impl->outstanding.empty();
	impl->clean->wanted.Observe(a_wanted || reads);
}

bool ScreenshotPasses::CleanSceneReady() const
{
	const auto held = impl ? impl->clean->client.Adopted() : nullptr;
	const auto target = CleanSceneTexture();
	return held && held->source.Width() == target.Width() && held->source.Height() == target.Height();
}

void ScreenshotPasses::SnapshotCleanScene()
{
	// The frame's build holds the adopted registration, whose copy needs both textures at one size.
	if (!CleanSceneReady())
		return;
	auto& clean = *impl->clean;
	clean.armed = true;
	(void)FrameAnchors::Run(FrameAnchors::Anchor::FrameGeneration);
	clean.armed = false;
}

bool ScreenshotPasses::HasFreshCleanScene() const
{
	return impl && impl->clean->copied == globals::state->frameCount;
}

FrameAnchors::Texture ScreenshotPasses::CleanSceneTexture() const
{
	return impl ? RenderGraph::AnchorPasses::TextureOf(*impl->clean->texture) : FrameAnchors::Texture{};
}
