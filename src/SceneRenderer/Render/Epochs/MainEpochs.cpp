// The main epochs on the render thread: the Z-prepass and colour pass, and the epochs that share a main shape, such as Forward.

#include "Diagnostics/History/History.h"
#include "EnginePorts/Tripwire/Tripwire.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/Native/WorldPass.h"
#include "SceneRenderer/EngineAccess/EngineAccess.h"
#include "SceneRenderer/Extensions/ObjectContributors.h"
#include "SceneRenderer/Observe/DrawEvents.h"
#include "SceneRenderer/Render/Direct/Sites.h"
#include "SceneRenderer/Render/Epochs/ExecutionOwners.h"
#include "SceneRenderer/Render/Epochs/GraphConditions.h"
#include "SceneRenderer/Render/Internal.h"
#include "SceneRenderer/Shading/EngineShaders.h"
#include "Snapshot/EngineReads.h"
#include "Snapshot/FrameCamera.h"
#include "Utils/Zones.h"

namespace SceneRenderer
{
	IndirectDraws::IndirectDraws() :
		impl(std::make_unique<Impl>())
	{}

	IndirectDraws::~IndirectDraws() = default;

	IndirectDraws& IndirectDraws::Get()
	{
		static IndirectDraws draws;
		return draws;
	}

	void IndirectDraws::CaptureMainPass()
	{
		impl->pending = CaptureTargets();
	}

	void IndirectDraws::CaptureDepthPass(const std::function<void()>& a_hostedWork)
	{
		impl->pending = CaptureTargets();
		// The reflection faces and first-person depth run inside the depth commit's execution.
		impl->hostedWork = a_hostedWork ? &a_hostedWork : nullptr;
		RunEpoch(true);
		impl->hostedWork = nullptr;
	}

	void IndirectDraws::ExecuteColour()
	{
		// The same tables and camera as the depth epoch, so the colour pass can test EQUAL. Its own capture holds the deferred targets.
		RunEpoch(false);
	}

	SharedEpochResult IndirectDraws::SubmitSharedEpoch(std::uint32_t a_epoch, const SharedEpochSubmit& a_submit)
	{
		if (!impl || a_epoch >= EpochCount())
			return {};
		const auto& traits = EpochTraitsOf(a_epoch);
		auto& f = impl->sharedEpochs[a_epoch];
		const std::uint32_t frame = Scene::FrameView::Get().SceneStep();
		// Once a frame: before the water when under it, otherwise after it.
		if (f.submittedFrame == frame)
			return {};
		++f.reached;
		// Without this frame's commit of the shared epoch there are no claims.
		const std::uint32_t source = traits.sharesWith;
		const bool mainSource = source != kNoEpoch && EpochTraitsOf(source).shape == ShapeKind::Main;
		const std::size_t jobIndex = mainSource && EpochTraitsOf(source).index == kColourShape ? kAsyncColour : kAsyncZPrepass;
		const MainPayload* shared = mainSource ? impl->committedPayload[jobIndex] : nullptr;
		if (!shared || impl->committedFrame[jobIndex] != frame || Scene::FrameView::Get().NotDrawingYet()) {
			++f.noSharedPayload;
			return {};
		}
		const auto revision = impl->RevisionOf(a_epoch);
		if (!revision) {
			++f.noRecording;
			return {};
		}
		const auto shape = revision.shape ? revision.shape->Value<PassFrame>() : nullptr;
		if (a_submit.empty && shape && a_submit.empty(*shape)) {
			++f.empty;
			return {};
		}
		// Its draws read what the shared commit bound.
		const std::array<const MainPayload*, 1> payloads{ shared };
		auto owners = [&] {
			DCLF_ZONE("CS.DCLF.Shared.Owners");
			return impl->EpochOwners(payloads);
		}();
		if (!owners) {
			++f.failed;
			return {};
		}
		SharedEpochResult result{};
		if (a_submit.prepare) {
			DCLF_ZONE("CS.DCLF.Shared.Prepare");
			result.optional = a_submit.prepare(impl->resources.get(), shape.get());
		}
		bool drawn = true;
		// The CPU draws the GPU-driven graph's forward family. Its run is handed to the epoch's late pass ahead of its execution.
		const bool cpuForwardHandOff = a_submit.forwardSite && !revision.direct;
		if (cpuForwardHandOff && ![&] {
				DCLF_ZONE("CS.DCLF.Shared.ForwardReached");
				return Direct::ForwardReached(result.optional);
			}()) {
			++f.noSharedPayload;
			return {};
		}
		const bool ok = Direct::ExecuteEpoch(traits.segment, [&] {
			if (revision.direct && a_submit.forwardSite)
				drawn = Direct::ForwardReached(result.optional);
			if (revision.recordings && !revision.recordings->recordings.empty())
				impl->SubmitRevisionRecording(a_epoch, *revision.recordings, 0);
			owners.Seal(impl->scene.get()); }, owners.Handle());
		if (!drawn) {
			++f.noSharedPayload;
			return {};
		}
		if (!ok) {
			if (cpuForwardHandOff)
				Direct::ForwardHandOffCancel();
			++f.failed;
			return {};
		}
		f.submittedFrame = frame;
		++f.epochs;
		result.submitted = true;
		return result;
	}

	ColourCommit IndirectDraws::TakeColourCommit(std::uint32_t a_range)
	{
		ColourCommit out;
		if (!impl)
			return out;
		const std::uint32_t frame = Scene::FrameView::Get().SceneStep();
		const MainPayload* shared = impl->committedPayload[kAsyncColour];
		if (!shared || impl->committedFrame[kAsyncColour] != frame || Scene::FrameView::Get().NotDrawingYet() || AttachedGraphConditions().cpuPipeline)
			return out;
		// The one the colour epoch was submitted from, since a frame adopts only at its start.
		using R = Impl::SceneRevisions;
		const auto& active = impl->revisions.active;
		const auto revision = impl->RevisionOf(EpochOfShape(ShapeKind::Main, static_cast<std::uint32_t>(kColourShape)));
		const auto& versionsFragment = active ? active->Fragment(R::kVersionsSlot) : nullptr;
		out.shape = revision.shape ? revision.shape->Value<PassFrame>() : nullptr;
		out.versions = versionsFragment ? versionsFragment->Value<NamedVersions>() : nullptr;
		out.resources = impl->resources;
		if (!out.shape || !out.versions || !out.resources) {
			out.missing = ColourCommit::Missing::NoShape;
			return out;
		}
		// No buckets, so nothing is drawn.
		if (!out.shape->indirect.valid || !DeferredRangeDrawn(*out.shape, a_range)) {
			out.missing = ColourCommit::Missing::Empty;
			return out;
		}
		const std::array<const MainPayload*, 1> payloads{ shared };
		auto owners = impl->EpochOwners(payloads);
		if (!owners) {
			out.missing = ColourCommit::Missing::NoOwners;
			return out;
		}
		owners.Add(out.shape);
		owners.Add(out.versions);
		owners.Add(out.resources);
		owners.Seal(impl->scene.get());
		out.owners = owners.Handle();
		out.missing = ColourCommit::Missing::None;
		return out;
	}

	namespace
	{
		void Skipped(IndirectDrawStats& a_stats, std::string_view a_why)
		{
			++a_stats.notReady;
			Diagnostics::History::Note(Diagnostics::History::Kind::Skipped, "scene main pass", a_why);
		}
	}

	void IndirectDraws::RunEpoch(bool a_depthOnly)
	{
		const auto segment = a_depthOnly ? RenderGraphRuntime::Segment::ZPrepass : RenderGraphRuntime::Segment::MainOpaque;
		DCLF_ZONE("CS.DCLF.RunEpoch");
		ScopedPerfEvent event(segment == RenderGraphRuntime::Segment::ZPrepass ? "CS DCLF: Z-prepass (CPU)" : "CS DCLF: main opaque (CPU)");
		const auto start = std::chrono::steady_clock::now();
		const bool depthOnly = a_depthOnly;
		const std::size_t jobIndex = depthOnly ? kAsyncZPrepass : kAsyncColour;
		if (!impl->pending) {
			return;
		}
		auto capture = std::move(*impl->pending);
		impl->pending.reset();
		auto& pipelines = DrawPipelines::Get();
		auto* lighting = EngineShaders::Lighting();
		if (!lighting || !pipelines.Enabled() || !FrameIndirectStateValid()) {
			return;
		}
		bool ready = false;
		const auto resourcesBefore = impl->resources;
		try {
			ready = impl->Setup(capture, depthOnly);
		} catch (const std::exception& e) {
			// There is no engine fallback.
			::RenderGraph::Fatal("Drawcall Limit Fix", fmt::format("the main pass's graph resources could not be created: {}", e.what()));
		}
		if (!ready) {
			Skipped(stats, "its resources, targets or pipelines were not ready");
			return;
		}

		auto resources = impl->resources;
		stats.skipped = {};
		stats.missingTextures = {};
		stats.missingVertexConstants = stats.missingPixelConstants = 0;

		// Their slot mask feeds the build, and the commit uploads their bytes.
		FrameBlocks blocks;
		impl->PackFrameBlocks(depthOnly, blocks);
		// Revision inputs only the capture has. Taken whether or not the epoch is submitted, so revisions never wait for a commit. The block
		// sizes are the largest seen, since a smaller block is zeroed past its bytes.
		{
			auto& inputs = impl->mainEpochInputs;
			const std::size_t shape = depthOnly ? kDepthShape : kColourShape;
			const std::array<MainViewport, 2> viewportsBefore = { inputs.viewport[kDepthShape], inputs.viewport[kColourShape] };
			const FrameBlockSizes sizesBefore = inputs.blockSizes[shape];
			const bool knownBefore = inputs.known[shape];
			// Colour's EQUAL test needs both shapes to take one depth range. Posted one at a time, a revision could pair two frames' ranges, which
			// move while a plugin such as Improved Camera changes the near plane. The size comes from the revision (PostRevisionInputs), never the
			// engine's live viewport.
			for (const std::size_t each : { kDepthShape, kColourShape }) {
				inputs.viewport[each].minDepth = capture.minDepth;
				inputs.viewport[each].maxDepth = capture.maxDepth;
			}
			for (std::uint32_t slot = 0; slot < kConstantBufferRegisters; ++slot) {
				auto& sizes = inputs.blockSizes[shape];
				sizes.vs[slot] = std::max(sizes.vs[slot], static_cast<std::uint32_t>(blocks.vs[slot].size()));
				sizes.ps[slot] = std::max(sizes.ps[slot], static_cast<std::uint32_t>(blocks.ps[slot].size()));
			}
			inputs.known[shape] = true;
			const bool viewportsMoved = !(viewportsBefore[0] == inputs.viewport[kDepthShape]) || !(viewportsBefore[1] == inputs.viewport[kColourShape]);
			if (!knownBefore || viewportsMoved || !(sizesBefore == inputs.blockSizes[shape]))
				impl->PostRevisionInputs();
		}
		// The builds ahead are made for these. Taken without claims too, so the first payloads exist before any frame is DCLF's.
		auto& masks = impl->epochMasks[jobIndex];
		masks.vsMask = blocks.vsMask;
		masks.psMask = blocks.psMask;
		masks.known = true;
		// Post it now, so the next frame's adoption has its context.
		const bool newResources = resources != resourcesBefore && resourcesBefore;
		if (newResources)
			impl->PostResourcesAhead();
		if (Scene::FrameView::Get().NotDrawingYet()) {
			return;
		}
		// DecideCoverage has checked the revision and payload. A payload built for other main resources names their buffers.
		const auto revision = impl->RevisionOf(EpochOfShape(ShapeKind::Main, static_cast<std::uint32_t>(depthOnly ? kDepthShape : kColourShape)));
		std::shared_ptr<MainPayload> ahead = impl->installedDraws ? impl->installedDraws->payloads[jobIndex] : nullptr;
		if (!revision || !ahead || ahead->inputs.addresses.identity != resources.get()) {
			// Only resources made at this frame's Setup lead here. A payload adopted mid-frame would not match the claims, so a later Begin adopts
			// a matching snapshot. Anything else is a defect.
			if (newResources)
				logger::info(
					"[DCLF] main resources made at frame {}'s colour pass ({}x{}): its colour epoch is not drawn (no revision of the frame's is for them); "
					"a later Begin adopts a snapshot made for them",
					Scene::FrameView::Get().SceneStep(), resources->width, resources->height);
			else if (revision && resources == resourcesBefore && impl->unbuilt[jobIndex]++ == 0)
				logger::warn("[DCLF] the {} epoch of frame {} has no payload for its resources in the installed publication: not submitted <- UNBUILT",
					depthOnly ? "Z-prepass" : "colour", Scene::FrameView::Get().SceneStep());
			return;
		}
		MainInputs in = impl->PrepareMainInputs(depthOnly, *resources, blocks.vsMask, blocks.psMask);
		auto& async = stats.async[jobIndex];
		const MainPayload* committed = nullptr;

		auto owners = ExecutionOwners::Make();
		if (!owners) {
			Skipped(stats, "no execution owners");
			return;
		}
		const bool ok = Direct::ExecuteEpoch(segment, [&] {
			MainPayload* payload = ahead.get();
			++async.used;
			committed = payload;
			// Copied, since a frame that keeps the publication commits the payload again.
			owners.AddPayload(*payload);
			owners.Add(ahead);
			// Released through the cleanup queue after the GPU is done.
			owners.Add(impl->adoptedSnapshot);
			impl->CommitMainPayload(capture, blocks, in, *payload, resources, stats, owners.List(), revision);
			// An earlier frame's depth commit may have latched them.
			owners.Seal(impl->scene.get()); }, owners.Handle());
		impl->committedPayload[jobIndex] = committed;
		impl->committedFrame[jobIndex] = Scene::FrameView::Get().SceneStep();
		++stats.epochs;
		if (!committed) {
			stats.cpuMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
			return;
		}
		// Both epochs write the same count buffer.
		if (ok) {
			const MainPayload* depth = !depthOnly && impl->committedFrame[kAsyncZPrepass] == Scene::FrameView::Get().SceneStep() ? impl->committedPayload[kAsyncZPrepass] : nullptr;
			DCLF::Diagnostics::Notify(DCLF::Diagnostics::MainEpochDone{ resources, *committed, depth, depthOnly, stats });
		}

		stats.cpuMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
	}

	const Draws::SceneBuffers* IndirectDraws::Scene() const
	{
		return impl->scene.get();
	}

	namespace
	{
		// FrameParams (c42) in the game's PerFrame.
		inline constexpr std::size_t kFrameParamsZOffset = 42 * 16 + 2 * sizeof(float);
		inline constexpr float kBlendedFrameParamsZ = 1.0f;

		/** @brief The game's PerFrame (b12), CS SharedData (b5), feature data and DCLF's fog slot (VS b13). */
		void SupplyFixedBlocks(FrameBlocks& a_out)
		{
			// The frame camera (render-owned jitter and previous camera), never the engine's b12.
			const auto camera = std::as_bytes(std::span(&Snapshot::FrameCamera::Main().data, 1));
			a_out.vs[kPerFrameVertexRegister].assign(camera.begin(), camera.end());
			a_out.ps[kPerFrameVertexRegister].assign(camera.begin(), camera.end());
			// The Z-prepass needs these too, for the alpha test.
			if (auto* state = globals::state) {
				const auto* shared = reinterpret_cast<const std::byte*>(&state->lastSharedData);
				a_out.ps[kSharedDataRegister].assign(shared, shared + sizeof(State::SharedDataCB));
				if (!state->lastFeatureData.empty()) {
					const auto* feature = reinterpret_cast<const std::byte*>(state->lastFeatureData.data());
					a_out.ps[kFeatureDataRegister].assign(feature, feature + state->lastFeatureData.size());
				}
			}
			// Latched by the commit. In the mask, since a pipeline that reads an unsupplied slot fails the constants check.
			a_out.vs[kFrameFogRegister].clear();
			a_out.vsMask |= 1u << kFrameFogRegister;
		}
	}

	void IndirectDraws::Impl::PackFrameBlocks(bool a_depthOnly, FrameBlocks& a_out)
	{
		RenderThreadBudget::Part budget(RenderThreadBudget::Bucket::Capture);
		SupplyFixedBlocks(a_out);
		// The post-resolve (SE 99939, AE 106584) runs the blended draw right after writing the per-frame block with flag 4 (AE 77258), which
		// makes FrameParams.z 1. Lighting's forward stage needs it for fog and fade, and the deferred colour epoch does not notice.
		if (auto& perFrame = a_out.ps[kPerFrameVertexRegister]; !a_depthOnly && perFrame.size() >= kFrameParamsZOffset + sizeof(float))
			std::memcpy(perFrame.data() + kFrameParamsZOffset, &kBlendedFrameParamsZ, sizeof(float));
		for (std::uint32_t slot = 0; slot < kConstantBufferRegisters; ++slot) {
			if (!a_out.vs[slot].empty())
				a_out.vsMask |= 1u << slot;
			if (!a_out.ps[slot].empty())
				a_out.psMask |= 1u << slot;
		}
		a_out.vsMask |= a_out.psMask & kStageSharedBlocks;
	}

	MainInputs IndirectDraws::Impl::PrepareMainInputs(bool a_depthOnly, const Resources& a_resources, std::uint32_t a_vsMask, std::uint32_t a_psMask)
	{
		MainInputs in;
		in.frameNumber = Scene::FrameView::Get().SceneStep();
		in.depthOnly = a_depthOnly;
		in.vsFrameMask = a_vsMask;
		in.psFrameMask = a_psMask;
		// From the sealed set and layout. Their contents are the installed payload's.
		in.addresses.frameConstants = a_resources.frameConstantsAddress;
		in.addresses.placementsIndex = FrameValues::Get().PlacementsIndex();
		in.addresses.palettesIndex = FrameValues::Get().PalettesIndex();
		in.addresses.shadingIndex = FrameValues::Get().ShadingIndex();
		in.addresses.identity = &a_resources;
		in.tablesGeneration = Scene::FrameView::Get().GetTablesGeneration();
		return in;
	}
}
