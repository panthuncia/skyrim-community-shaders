#include "ScreenshotPasses.h"

#include "EnginePorts/Targets/EngineTargetSet.h"
#include "EnginePorts/UiTargets.h"
#include "Features/HDRDisplay/HDRDisplayPasses.h"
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

#include <DirectXTex.h>
#include <OpenRenderGraph/Host/GpuPoint.h>
#include <OpenRenderGraph/Host/HostAccess.h>
#include <OpenRenderGraph/Host/HostOptions.h>
#include <OpenRenderGraph/Runtime.h>
#include <Render/LatchBlock.h>
#include <Render/PassBuilders.h>
#include <RenderPasses/Base/TypedRenderGraphPass.h>
#include <Resources/Buffers/Buffer.h>
#include <Resources/ExternalTextureResource.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

bool ScreenshotPasses::Crop(const Pixels& a_pixels, std::uint32_t a_x, std::uint32_t a_y, std::uint32_t a_width, std::uint32_t a_height, DXGI_FORMAT a_format,
	DirectX::ScratchImage& a_image)
{
	const std::size_t bytesPerPixel = DirectX::BitsPerPixel(a_format) / 8;
	if (bytesPerPixel == 0 || a_width == 0 || a_height == 0 || a_x + a_width > a_pixels.width || a_y + a_height > a_pixels.height)
		return false;
	const std::size_t rowBytes = static_cast<std::size_t>(a_width) * bytesPerPixel;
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

namespace
{
	constexpr const char* kClientId = "cs.screenshot";
	constexpr const char* kCleanClientId = "cs.screenshot.clean";
	// How long a capture may wait before it is reported lost: this many capture points and this much time. At a high frame rate the points
	// pass faster than a revision can bring the copy's registration while programs still compile.
	constexpr std::uint64_t kPatience = 600;
	constexpr std::chrono::seconds kPatienceTime{ 30 };
	// A burst asks for more (SetRing), since a readback takes about eight capture points.
	constexpr std::size_t kBuffers = 2;
	constexpr std::size_t kNoBuffer = ~std::size_t(0);

	struct Request
	{
		std::uint64_t id = 0;
		std::uint64_t armedAt = 0;  // Shared::points
		std::chrono::steady_clock::time_point armedTime;
		ScreenshotPasses::OnPixels onPixels;
		std::size_t buffer = kNoBuffer;
		std::uint32_t width = 0, height = 0, rowPitch = 0;
		ScreenshotPasses::Frame frame;  // set by the commit
		bool taken = false;             // a run's commit took it
		std::uint64_t takenAt = 0;
		bool lost = false;       // its source was gone when a run came to copy it
		bool submitted = false;  // that run was submitted, so point is set
		org::GpuPoint point;
	};

	struct CaptureKey
	{
		std::uint64_t source = 0;
		bool operator==(const CaptureKey&) const = default;
	};

	struct Shared
	{
		// Render thread, all but runs. A change of source rebuilds the client.
		FrameAnchors::Texture source;
		std::uint32_t width = 0, height = 0, texelBytes = 0, rowPitch = 0;
		std::vector<std::shared_ptr<org::Buffer>> buffers;
		// The commit stores a run's request for the pass recorded at execution.
		RenderGraph::RunSlots<Request> runs;
		std::shared_ptr<Request> armed;
		// The capture points so far.
		std::uint64_t points = 0;
		// The source's texture when the graph owns it (the clean scene).
		const GraphResources::Texture2D* own = nullptr;
		// SetSource raises it for a new source. The client's key reads it, and each registration keeps its key.
		std::uint64_t wanted = 0;
		RenderGraph::Frame::Observed<std::uint64_t> wantedSeen{ "Screenshot.Source" };
		RenderGraph::Frame::DeclaredClientOf<const CaptureKey> client;
	};

	namespace Vars = RenderGraph::Frame::Vars;

	struct CleanKey
	{
		Vars::Extent2D display{};
		FrameAnchors::Texture source;  // kFRAMEBUFFER's slot, stable for the session
		bool hdr = false;
		bool operator==(const CleanKey&) const = default;
	};

	/** @brief Render thread. */
	struct CleanScene
	{
		RenderGraph::Frame::DeclaredTexture2D texture;
		RenderGraph::Frame::DeclaredClientOf<const CleanKey> client;
		std::shared_ptr<RenderGraph::RunGate> gate;
		std::shared_ptr<org::LatchBlock> latch;  // the HDR composite's constants
		bool armed = false;          // SnapshotCleanScene is running the anchor
		std::uint32_t copied = ~0u;  // the frame that copied it
		// WantCleanScene. The texture exists only then.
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

	/** @brief Recorded at execution from the run's request, so nothing is prepared again for a capture. */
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
				a_builder.CopyDestination(buffer);
			return bindings;
		}

		void Revision(std::vector<std::uint64_t>&) const {}

		CaptureFrame Prepare(const CaptureBindings&, const org::PassPrepareContext&) const { return { shared }; }

		// Record reads only its run's request and the buffers fixed at build.
		static constexpr bool kRecordOnWorker = true;

		static bool SkipsAtExecution(const CaptureBindings&, const CaptureFrame& a_frame, const org::PassRecordContext& a_recording)
		{
			return !a_frame.shared || !a_frame.shared->runs.Holds(a_recording.Run());
		}

		static void Record(const CaptureBindings& a_bindings, const CaptureFrame& a_frame, org::PassRecordContext& a_recording)
		{
			const auto request = a_frame.shared->runs.Take(a_recording.Run());
			if (!request || request->buffer >= a_frame.shared->buffers.size())
				return;
			rhi::BufferTextureCopyFootprint copy{};
			copy.texture = a_recording.Resolve(a_bindings.source).GetHandle();
			copy.buffer = a_frame.shared->buffers[request->buffer]->GetAPIResource().GetHandle();
			copy.mip = 0;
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
	std::vector<std::shared_ptr<Request>> outstanding;  // not read back yet
	std::size_t ring = kBuffers;                        // SetRing
	// Mapped buffers a capture's pixels still show. The render thread unmaps one once nobody else holds it.
	std::vector<std::shared_ptr<const std::shared_ptr<org::Buffer>>> lent;
	std::shared_ptr<CleanScene> clean;
};

ScreenshotPasses::ScreenshotPasses() = default;
ScreenshotPasses::~ScreenshotPasses() = default;

namespace
{
	/** @brief Whether the frame's build holds the copy of the source set last. With an older one a capture would read an unwritten buffer. */
	bool CopyBuilt(const Shared& a_shared)
	{
		const auto held = a_shared.client.Held(FrameAnchors::Anchor::Capture);
		return held && held->source == a_shared.wanted;
	}

	void MakeClient(const std::shared_ptr<Shared>& a_shared, FrameAnchors::ClientDesc& a_client)
	{
		RenderGraph::AnchorPasses::Builder builder(FrameAnchors::Anchor::Capture, kClientId, 100);
		builder.Add("copy", FrameAnchors::PassKind::Copy, [a_shared, source = a_shared->source, buffers = a_shared->buffers]() -> std::shared_ptr<org::RenderPass> {
			return source ? std::make_shared<CapturePass>(a_shared, source, buffers) : nullptr;
		});
		a_client.passes = builder.TakeOrFatal("Screenshot");
		for (auto& pass : a_client.passes)
			pass.atExecution = true;
		// Work only while a capture waits.
		a_client.active = [weak = std::weak_ptr<Shared>(a_shared)] {
			const auto owner = weak.lock();
			return owner && owner->armed != nullptr;
		};
		a_client.registerResources = [own = a_shared->own](org::RenderGraph& a_graph) {
			if (own)
				own->Register(a_graph);
		};
		a_client.commit = [weak = std::weak_ptr<Shared>(a_shared)](const FrameAnchors::Point&) {
			const auto owner = weak.lock();
			if (!owner || !owner->armed || !CopyBuilt(*owner))
				return;
			auto request = std::exchange(owner->armed, nullptr);
			// A resize or a change of HDR adopted since can have made the source smaller than the armed size.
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
	}

	RenderGraph::Frame::DeclaredClientOf<const CaptureKey> DeclareCaptureClient(const std::shared_ptr<Shared>& a_shared)
	{
		const std::weak_ptr<Shared> weak = a_shared;
		return RenderGraph::Frame::DeclareKeyedClient<CaptureKey>(
			kClientId, RenderGraph::Frame::DependsOn(a_shared->wantedSeen.Var()),
			[weak](const RenderGraph::Frame::Inputs& a_in) -> std::optional<CaptureKey> {
				const auto owner = weak.lock();
				if (!owner)
					return std::nullopt;
				// Null before the first SetSource.
				const auto* wanted = owner->wantedSeen.Get(a_in);
				return CaptureKey{ wanted ? *wanted : 0 };
			},
			[weak](const CaptureKey&, FrameAnchors::ClientDesc& a_client) {
				const auto owner = weak.lock();
				if (owner)
					MakeClient(owner, a_client);
				return owner != nullptr;
			});
	}

	std::shared_ptr<CleanScene> DeclareCleanScene();
}

void ScreenshotPasses::Setup()
{
	if (!BeginSetup())
		return;
	auto state = std::make_unique<Impl>();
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
	// The running build may still write the old buffers.
	if (!state.outstanding.empty() || shared.armed)
		return false;
	// Making a buffer throws when the device refuses it, so the source is set only after them.
	std::vector<std::shared_ptr<org::Buffer>> buffers(state.ring);
	for (std::size_t i = 0; i < buffers.size(); ++i) {
		buffers[i] = org::Buffer::CreateShared(rhi::ContentLifetime::Transient, rhi::HeapType::Readback, std::uint64_t(rowPitch) * height);
		buffers[i]->SetName(fmt::format("cs.screenshot.readback{}", i));
	}
	shared.source = source;
	shared.own = source == CleanSceneTexture() ? state.clean->texture.Get() : nullptr;
	shared.width = width;
	shared.height = height;
	shared.texelBytes = bytes;
	shared.rowPitch = rowPitch;
	shared.buffers = std::move(buffers);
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

	void TryTake(Shared& a_shared)
	{
		// A tap commits only while the UI stage's build holds the copy.
		if (a_shared.armed && CopyBuilt(a_shared) && FrameAnchors::Place(kClientId).built)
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
	shared.armed = request;
	state.outstanding.push_back(request);
	// If it can't copy now, a later capture point takes it.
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
	// Captures committed from here on get the next number.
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
	std::erase_if(state.outstanding, [](const std::shared_ptr<Request>& a_request) {
		if (!a_request->lost)
			return false;
		logger::error("[ORG] Screenshot: capture {}'s source was gone before its copy; it is lost", a_request->id);
		a_request->onPixels({});
		return true;
	});
	if (state.outstanding.empty())
		return;
	// Its run was submitted since, so the newest submitted point covers its copy.
	if (auto* host = RenderGraphRuntime::Get().Host())
		for (const auto& request : state.outstanding)
			if (request->taken && !request->submitted && request->takenAt < shared.points) {
				request->point = org::host::SubmittedPoint(*host);
				request->submitted = true;
			}
	std::erase_if(state.outstanding, [&](const std::shared_ptr<Request>& a_request) {
		if (!a_request->submitted || !a_request->point.Reached())
			return false;
		const auto& buffer = shared.buffers[a_request->buffer];
		void* mapped = nullptr;
		buffer->GetAPIResource().Map(&mapped);
		if (!mapped) {
			logger::error("[ORG] Screenshot: capture {}'s readback could not be mapped; it is lost", a_request->id);
			a_request->onPixels({});
			return true;
		}
		const auto size = std::size_t(a_request->rowPitch) * a_request->height;
		logger::debug("[ORG] Screenshot: capture {} read back ({}x{}, {} bytes) after {} capture points", a_request->id, a_request->width, a_request->height, size,
			shared.points - a_request->armedAt);
		a_request->onPixels({ .data = { static_cast<const std::byte*>(mapped), size },
			.hold = state.lent.emplace_back(std::make_shared<const std::shared_ptr<org::Buffer>>(buffer)),
			.rowPitch = a_request->rowPitch,
			.width = a_request->width,
			.height = a_request->height,
			.frame = a_request->frame });
		return true;
	});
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
	/** @brief One gated copy, or with HDR the composite without the UI. Only a commit SnapshotCleanScene armed opens it. */
	void MakeCleanClient(const std::shared_ptr<CleanScene>& a_clean, const CleanKey& a_key, FrameAnchors::ClientDesc& a_client)
	{
		auto& clean = *a_clean;
		RenderGraph::AnchorPasses::Builder builder(FrameAnchors::Anchor::FrameGeneration, kCleanClientId, 100, a_key.hdr ? clean.latch : nullptr, clean.gate);
		auto target = RenderGraph::AnchorPasses::TextureOf(*clean.texture);
		if (a_key.hdr)
			builder.Add(HDRDisplayPasses::Get().CleanComposite("composite", std::move(target), 0, 0));
		else
			builder.Add(RenderGraph::AnchorPasses::Copy{ .name = "copy", .source = a_key.source, .target = std::move(target), .gate = 0u });
		a_client.sharedConstants = builder.ReadsSharedConstants();
		a_client.passes = builder.TakeOrFatal("Screenshot");
		a_client.registerResources = [twin = clean.texture.Get()](org::RenderGraph& a_graph) { twin->Register(a_graph); };
		const std::weak_ptr<CleanScene> weak = a_clean;
		a_client.active = [weak] {
			const auto current = weak.lock();
			return current && current->armed;
		};
		a_client.commit = [weak, hdr = a_key.hdr, display = a_key.display](const FrameAnchors::Point&) {
			const auto current = weak.lock();
			if (!current || !current->armed)
				return;
			if (hdr) {
				current->latch->WriteValue(RenderGraph::RunGate::Current(), 0, HDRDisplayPasses::CleanConstants());
				current->gate->OpenDispatch(0, HDRDisplayPasses::Groups(display.width), HDRDisplayPasses::Groups(display.height), 1);
			} else {
				current->gate->OpenDraw(0);
			}
			current->copied = globals::state->frameCount;
		};
		// The hudless copy's tap uses the same step in the frame.
		a_client.repeats = true;
		logger::info("[ORG] Screenshot: the clean scene's copy is made for the next revision ({}x{})", a_key.display.width, a_key.display.height);
	}

	/** @brief In kFRAMEBUFFER's format, which is fixed when the swap chain is made. */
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
			// HDR's composite writes it.
			.BindFlags = D3D11_BIND_SHADER_RESOURCE | (globals::features::hdrDisplay.loaded ? UINT(D3D11_BIND_UNORDERED_ACCESS) : 0u) };
		auto clean = std::make_shared<CleanScene>();
		clean->gate = RenderGraph::RunGate::Create("cs.screenshot.clean.gate");
		clean->latch = RenderGraph::MakeLatch("cs.screenshot.clean.latch", static_cast<std::uint32_t>(sizeof(HDRDisplay::HDRDataCB)));
		const std::weak_ptr<CleanScene> weak = clean;
		clean->texture = DeclareTexture2D("Screenshot::CleanScene", DisplaySized(desc), GraphResources::Options{ .lifetime = GraphResources::Lifetime::Persistent },
			ExistsWhen(DependsOn(clean->wanted.Var()), [weak](const Inputs& a_in) {
				const auto current = weak.lock();
				const auto* wanted = current ? current->wanted.Get(a_in) : nullptr;
				return wanted && *wanted;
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
				auto source = RenderGraph::Engine::UiTargets::Current(a_in).backBuffer;
				if (!source)
					RenderGraph::Fatal(ScreenshotPasses::kName, "kFRAMEBUFFER has no graph slot for the clean scene's copy");
				return CleanKey{ a_in.Get(Vars::DisplaySize()), std::move(source), a_in.Get(Vars::HdrEnabled()) };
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
	return held && held->display.width == target.Width() && held->display.height == target.Height();
}

void ScreenshotPasses::SnapshotCleanScene()
{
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
