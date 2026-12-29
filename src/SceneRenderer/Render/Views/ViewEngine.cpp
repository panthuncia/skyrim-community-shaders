// Core's calls for features that take an engine view. Render thread, except ViewDrawable and ViewSlotReady, which run in the scene
// lane's commit, and ViewCovered.

#include "SceneRenderer/Render/Direct/Cull.h"
#include "SceneRenderer/Render/Direct/Sites.h"
#include "SceneRenderer/Render/Direct/ViewSites.h"
#include "SceneRenderer/Render/Epochs/GraphConditions.h"
#include "SceneRenderer/Render/Internal.h"
#include "SceneRenderer/Render/Resources/FrameRecords.h"

#include "SceneRenderer/Extensions/FrameBindings.h"
#include "SceneRenderer/Extensions/Registry.h"
#include "SceneRenderer/Settings/Toggles.h"

#include <OpenRenderGraph/Host/HostAccess.h>

namespace SceneRenderer
{
	const ViewEpochState* IndirectDraws::ViewState(Api::ViewSetId a_view) const
	{
		return impl ? &impl->View(a_view) : nullptr;
	}

	const TargetFormats* IndirectDraws::MainTargetFormats() const
	{
		return impl ? &impl->formats : nullptr;
	}

	bool IndirectDraws::SetViewTargets(Api::ViewSetId a_view, const ForwardTargets& a_targets)
	{
		auto& state = impl->View(a_view);
		if (a_targets == state.targets)
			return false;
		state.targets = a_targets;
		state.PublishTargets();
		return true;
	}

	void IndirectDraws::PostViewInputs()
	{
		impl->PostRevisionInputs();
	}

	void IndirectDraws::SetViewDepthRange(Api::ViewSetId a_view, float a_range)
	{
		if (a_range > 0.0f && a_range != ViewDepthRange(a_view)) {
			impl->View(a_view).depthRange = a_range;
			impl->PostRevisionInputs();
		}
	}

	float IndirectDraws::ViewDepthRange(Api::ViewSetId a_view) const
	{
		return impl ? impl->DepthRangeOf(a_view) : Extensions::ViewEntryOf(a_view).shape.depthRange;
	}

	namespace
	{
		/** @brief Any thread. The view leaves out the pass's lighting technique. */
		bool LeftOut(const ViewEpochState& a_state, std::uint32_t a_passDescriptor)
		{
			return (a_state.techniquesLeftOut.load(std::memory_order_relaxed) >> ((a_passDescriptor >> 24) & 0x3f)) & 1;
		}
	}

	IndirectDraws::ViewPipelineCounts IndirectDraws::ResolveViewPipelines(Api::ViewSetId a_view, const SceneTables& a_tables, const PipelineCatalog* a_catalog,
		std::span<const std::uint8_t> a_wanted, bool a_programs)
	{
		auto& state = impl->View(a_view);
		auto& drawPipelines = DrawPipelines::Get();
		const std::uint64_t leftOut = state.techniquesLeftOut.load(std::memory_order_relaxed);
		// Nothing else feeds the answer.
		const std::uint32_t generation = Scene::FrameView::Get().GetTablesGeneration();
		const std::uint64_t revision = a_catalog ? a_catalog->revision : 0;
		if (const auto& last = state.resolved; last && last->tablesGeneration == generation && last->pipelinesStamp == a_tables.pipelinesStamp &&
											   last->catalogRevision == revision && last->leftOut == leftOut && last->targets == state.targets && last->programs == a_programs &&
											   last->used == a_tables.usedPipelineBits && std::ranges::equal(last->wanted, a_wanted))
			return last->counts;
		ViewPipelineCounts counts;
		for (std::size_t p = 0; p < a_tables.pipelines.size(); ++p) {
			ForwardPipelineKey key;
			if ((!a_wanted.empty() && !a_wanted[p]) || !ViewForwardKey(a_view, a_tables, p, leftOut, key))
				continue;
			++counts.slots;
			drawPipelines.RequestForward(key);
			// The frame waits on built programs whose pipelines are still to come.
			const auto* entry = a_programs && a_catalog ? a_catalog->FindForward(key) : nullptr;
			counts.programs += entry && entry->program ? 1u : 0u;
			if (ForwardPipelineOf(a_catalog, key, state.targets).valid())
				++counts.ready;
			else
				counts.waited |= a_programs && !(entry && entry->failed);
		}
		state.resolved = ViewEpochState::ResolvedPipelines{ generation, a_tables.pipelinesStamp, revision, leftOut, state.targets, a_programs, a_tables.usedPipelineBits,
			std::vector<std::uint8_t>(a_wanted.begin(), a_wanted.end()), counts };
		return counts;
	}

	bool IndirectDraws::SetUpView(Api::ViewSetId a_view)
	{
		return impl && impl->SetupView(a_view);
	}

	bool IndirectDraws::ImportViewTarget(Api::ViewSetId a_view, ID3D11Texture2D* a_texture)
	{
		if (!impl)
			return false;
		// kPOST_ZPREPASS_COPY, or the engine's colour target with DCLF's own depth.
		if (Extensions::ViewEntryOf(a_view).targetImport == Api::ViewTargetImport::DepthTarget)
			return impl->ImportViewDepthTarget(a_view);
		if (Extensions::ViewEntryOf(a_view).targetImport == Api::ViewTargetImport::Owned)
			return impl->ImportViewOwnedTarget(a_view);
		return impl->ImportViewColourTarget(a_view, a_texture);
	}

	void IndirectDraws::SetViewOwnedTarget(Api::ViewSetId a_view, const FrameAnchors::Texture& a_target)
	{
		impl->View(a_view).ownedTarget = a_target;
	}

	struct IndirectDraws::ViewDrawsCapture
	{
		::Snapshot::VersionHolds::Held<Impl::SceneSnapshot, "a view's captured draws"> scene;
		decltype(ViewFrame::map) map;
		org::async::KeptElements<BindlessPlacement> rows;  // null before the frame's placements are in
		std::uint32_t viewBits = 0;
	};

	std::shared_ptr<const IndirectDraws::ViewDrawsCapture> IndirectDraws::CaptureViewDraws(Api::ViewSetId a_view, std::uint32_t a_epoch, ViewDrawsSeen& a_seen) const
	{
		using R = Impl::SceneRevisions;
		const std::uint32_t epoch = ViewEpochsOf(a_view).epochs[a_epoch];
		const auto fragment = impl->revisions.active ? impl->revisions.active->Fragment(R::kShapeSlot + epoch) : nullptr;
		const auto& scene = impl->adoptedSnapshot;
		const auto draws = scene ? scene->draws.Shared() : nullptr;
		if (!impl->EpochCovered(epoch) || !fragment || !draws || !draws->payloads[kAsyncZPrepass] || !draws->tables)
			return nullptr;
		const auto map = fragment->Value<ViewFrame>()->map;
		if (!map)
			return nullptr;
		const auto same = [](const std::weak_ptr<const void>& a_left, const std::shared_ptr<const void>& a_right) {
			return !a_left.owner_before(a_right) && !a_right.owner_before(a_left);
		};
		if (a_seen.rows && same(a_seen.draws, draws) && same(a_seen.map, map))
			return nullptr;
		auto rows = FrameValues::Get().SharedRowsIfDone();
		if (!rows && same(a_seen.draws, draws) && same(a_seen.map, map))
			return nullptr;
		a_seen = { draws, map, static_cast<bool>(rows) };
		// A scene ends on the builder, wherever the capture is dropped.
		auto* owner = impl.get();
		return { new ViewDrawsCapture{ scene, map, std::move(rows), TraitsOf(a_view).viewBits }, [owner](const ViewDrawsCapture* a_capture) {
					// First, since the builder may drop what it is given at once, and must hold the last reference then.
					auto held = a_capture->scene;
					delete a_capture;
					owner->retiredSnapshots.Push(held.Take());
					WakeSnapshotBuilder();
				} };
	}

	bool IndirectDraws::VisitViewDraws(const ViewDrawsCapture& a_draws, std::uint32_t a_objectFlags, ViewBounds& a_bounds, const std::function<void(const ViewDraw&)>& a_visit)
	{
		DCLF_ZONE("CS.DCLF.View.VisitDraws");
		const auto& payload = *a_draws.scene->draws->payloads[kAsyncZPrepass];
		const auto& tables = *a_draws.scene->draws->tables;
		const auto& map = *a_draws.map;
		const std::uint32_t flags = a_objectFlags | kInputDrawable;
		const auto lookups = a_draws.scene->publication ? a_draws.scene->publication->lookups : nullptr;
		const auto versionOf = [&](std::uint32_t a_material) {
			const std::uint64_t record = a_material < tables.materialVersion.size() ? tables.materialVersion[a_material] : 0u;
			const std::uint64_t textures = lookups && a_material < lookups->materials.size() ? lookups->materials[a_material].version : 0u;
			return textures << 32 | record;
		};
		const auto* rows = a_draws.rows.get();
		decltype(a_bounds.byObject) bounds;
		bool missing = false;
		const auto visit = [&](const DrawInput& a_input) {
			if ((a_input.flags & flags) != flags || !(a_input.view.mask & a_draws.viewBits) || a_input.objectIndex >= tables.objects.size())
				return;
			// By the tables' pipeline slot. The input's own index is the main set's.
			const auto& object = tables.objects[a_input.objectIndex];
			if (object.pipelineIndex >= map.size() || map[object.pipelineIndex] == kNoBucket)
				return;
			const void* geometry = a_input.objectIndex < tables.objectGeometry.size() ? tables.objectGeometry[a_input.objectIndex] : nullptr;
			const std::uint64_t vertices = object.geometryIndex < tables.geometryImports.size() ? tables.geometryImports[object.geometryIndex].vertexGeneration : 0;
			ViewBounds::Bound bound{ geometry, vertices };
			if (const auto known = a_bounds.byObject.find(a_input.objectIndex); known != a_bounds.byObject.end() && known->second.geometry == geometry && known->second.vertices == vertices)
				bound.value = known->second.value;
			else {
				if (!rows || a_input.objectIndex >= rows->size()) {
					missing = true;
					return;
				}
				const auto& now = (*rows)[a_input.objectIndex].bound;
				bound.value = { now[0], now[1], now[2], now[3] };
			}
			bounds.insert_or_assign(a_input.objectIndex, bound);
			a_visit({ a_input.objectIndex, versionOf(object.materialIndex), bound.value });
		};
		if (payload.resident.elements)
			payload.resident.elements->ForEachSpan(0, payload.resident.Count(), [&](const DrawInput* a_data, std::size_t a_count, std::size_t) {
				for (std::size_t i = 0; i < a_count; ++i)
					visit(a_data[i]);
			});
		for (const auto& input : payload.body->inputList)
			visit(input);
		a_bounds.byObject = std::move(bounds);
		return !missing;
	}

	IndirectDraws::ViewInputsTaken IndirectDraws::TakeViewInputs(Api::ViewSetId a_view, ViewInputsFrom a_from, ViewListed& a_listed)
	{
		const std::uint32_t frameNumber = Scene::FrameView::Get().SceneStep();
		a_listed = {};
		if (a_from == ViewInputsFrom::ColourThisFrame) {
			if (impl->committedFrame[kAsyncColour] != frameNumber || Scene::FrameView::Get().NotDrawingYet())
				return ViewInputsTaken::Stale;
			a_listed.owners = { impl->committedPayload[kAsyncColour], nullptr };
			a_listed.ownerCount = 1;
			return ViewInputsTaken::Taken;
		}
		// Stale unless this frame's depth commit ran on the adopted set.
		const auto main = impl->resources;
		const auto& depthCommit = main ? main->depthCommitted : Resources::Committed{};
		if (!main || !impl->scene || depthCommit.frame != frameNumber || depthCommit.adoptedSerial != impl->Adopted().Serial())
			return ViewInputsTaken::Stale;
		const auto& draws = impl->installedDraws;
		const MainPayload* listed = impl->InstalledPayload() && draws ? draws->payloads[kAsyncZPrepass].get() : nullptr;
		if (!listed)
			return ViewInputsTaken::Stale;
		// Without the shadow frame inputs after the main part.
		a_listed.inputs = static_cast<std::uint32_t>(listed->resident.Count() + listed->body->inputList.size());
		// A DepthThisFrameTargetAfter view imports its target only after taking its inputs.
		const auto& resources = impl->View(a_view).resources;
		if (a_from == ViewInputsFrom::DepthThisFrame && (!resources || !resources->target))
			return ViewInputsTaken::NoTarget;
		a_listed.owners = { draws->payloads[0].get(), draws->payloads[1].get() };
		a_listed.ownerCount = 2;
		return ViewInputsTaken::Taken;
	}

	namespace
	{
		/**
		 * @brief A view's frame textures, t16 and up, from this frame's sources only. What is older or belongs to the main camera (Light Limit
		 * Fix's clusters) reads null. A published texture is read by its graph id, which orders the read after its producer.
		 */
		void ResolveViewFrameTextures(ViewEpochState& a_state, std::vector<std::shared_ptr<const void>>& a_owners)
		{
			a_state.frameTextures.fill(kInvalidIndex);
			const auto frameTextures = Extensions::RegisteredFrameTextures();
			const auto frameTextureAt = Extensions::FrameTextureIndices();
			for (std::uint32_t t = kPixelTextureSlots; t < kTextureRegisters; ++t) {
				const auto at = frameTextureAt[t];
				const auto* const texture = at != Extensions::kNoFrameTexture && at < frameTextures.size() ? &frameTextures[at] : nullptr;
				// The faces read their own published ids, never the main view's texture.
				if (texture && texture->FacesOwnIds()) {
					std::uint32_t own = 0;
					if (Extensions::DeclaredTextureIndex(Extensions::GraphTextureReader::Faces, t, texture->name, texture->facesGraphResources, own)) {
						HoldFrameTexture(a_state.frameTextureViews[t], a_state.frameTextureBindings[t], nullptr, t, a_owners);
						a_state.frameTextures[t] = own;
					} else {
						a_state.frameTextures[t] = HoldFrameTexture(a_state.frameTextureViews[t], a_state.frameTextureBindings[t], nullptr, t, a_owners);
					}
					continue;
				}
				// The faces' graphs do not declare another view's registration.
				auto* const view = texture && texture->view ? static_cast<ID3D11ShaderResourceView*>(texture->view()) : nullptr;
				std::uint32_t graphIndex = 0;
				const auto reader = Extensions::GraphTextureReader::Faces;
				if (texture && texture->faces && Extensions::FrameTextureIndex(reader, t, *texture, view, graphIndex)) {
					// The graph owns the texture, so there is no import to hold.
					HoldFrameTexture(a_state.frameTextureViews[t], a_state.frameTextureBindings[t], nullptr, t, a_owners);
					a_state.frameTextures[t] = graphIndex;
					continue;
				}
				if (t == kCharacterLightRegister && Extensions::AdaptedLuminanceTextureIndex(reader, t, graphIndex)) {
					HoldFrameTexture(a_state.frameTextureViews[t], a_state.frameTextureBindings[t], nullptr, t, a_owners);
					a_state.frameTextures[t] = graphIndex;
					continue;
				}
				a_state.frameTextures[t] = HoldFrameTexture(a_state.frameTextureViews[t], a_state.frameTextureBindings[t], view, t, a_owners);
			}
		}

		/** @brief For a view with its own frame constants. */
		ExecutionOwners OwnFrameOwners(std::span<const MainPayload* const> a_payloads, const std::shared_ptr<const void>& a_snapshot)
		{
			auto owners = ExecutionOwners::Make();
			if (!owners)
				return owners;
			for (const auto* payload : a_payloads)
				if (payload)
					owners.AddPayload(*payload);
			owners.Add(a_snapshot);
			return owners;
		}
	}

	IndirectDraws::ViewSubmit IndirectDraws::Impl::CommitHostedView(ViewKind a_view, std::uint32_t a_epoch, const IndirectDraws::ViewListed& a_listed,
		std::span<const ViewFace> a_faces, std::uint32_t* a_drawn, std::array<std::uint64_t, 2>* a_nullTextures)
	{
		using R = SceneRevisions;
		auto& commit = hostedCommit;
		// Only inside the host's commit, before its recording is submitted.
		if (commit.host == kNoEpoch || commit.host != EpochTraitsOf(a_epoch).hostedBy || !commit.owners)
			return ViewSubmit::NoRevision;
		// Coverage was decided before the engine drew.
		const auto fragment = revisions.active ? revisions.active->Fragment(R::kShapeSlot + a_epoch) : nullptr;
		if (!EpochCovered(a_epoch) || !fragment)
			return ViewSubmit::NoRevision;
		if (a_faces.empty())
			return ViewSubmit::Submitted;  // the host has a recording variant without this epoch
		const auto shape = fragment->Value<ViewFrame>();
		auto& owners = *commit.owners;
		{
			DCLF_ZONE("CS.DCLF.HostedView.Owners");
			for (std::uint32_t i = 0; i < a_listed.ownerCount; ++i)
				if (const auto* payload = a_listed.owners[i]; payload && payload != commit.payload)
					owners.insert(owners.end(), payload->body->bindingOwners.begin(), payload->body->bindingOwners.end());
		}
		auto& state = View(a_view);
		const bool ownFrame = state.resources && state.resources->frameConstants;
		if (ownFrame) {
			DCLF_ZONE("CS.DCLF.HostedView.FrameTextures");
			ResolveViewFrameTextures(state, owners);
		}
		ViewFamilyRows rows{};
		const bool trees = TraitsOf(a_view).trees;
		if (trees) {
			DCLF_ZONE("CS.DCLF.HostedView.FaceRows");
			rows = ViewFaceRows(a_view, *shape, owners);
		}
		DCLF_ZONE("CS.DCLF.HostedView.CommitView");
		const std::uint32_t drawn = CommitView(*shape, a_faces, a_listed.inputs, trees ? &rows : nullptr);
		commit.drawn |= 1u << a_epoch;
		if (a_drawn)
			*a_drawn = drawn;
		if (a_nullTextures && ownFrame)
			*a_nullTextures = state.nullTextures;
		return ViewSubmit::Submitted;
	}

	void IndirectDraws::Impl::PostHostedView(ViewKind a_view, std::uint32_t a_epoch, std::span<const ViewFace> a_faces)
	{
		using R = SceneRevisions;
		const auto fragment = revisions.active ? revisions.active->Fragment(R::kShapeSlot + a_epoch) : nullptr;
		const auto& state = View(a_view);
		if (!fragment || !state.resources)
			return;
		const auto shape = fragment->Value<ViewFrame>();
		const auto& traits = TraitsOf(a_view);
		if (!Extensions::ViewInCpuPipeline(a_view))
			return;
		const auto type = Direct::ViewTypeOfSet(a_view);
		// From the same values CommitView latches.
		std::vector<Direct::CullView> faces;
		const std::uint32_t frameNumber = Scene::FrameView::Get().SceneStep();
		auto keep = std::make_shared<std::vector<std::shared_ptr<const void>>>();
		std::shared_ptr<const std::vector<GpuShadowVolume>> volumes;
		std::shared_ptr<const Direct::StrictGates> strict;
		if (TakesShadowVolumes(traits)) {
			// Copied, since the culls read them after the next commit has sampled its own.
			volumes = std::make_shared<const std::vector<GpuShadowVolume>>(viewShadowVolumes);
			keep->push_back(volumes);
			if (scene && (strict = Direct::FrameStrictGates(*scene, frameNumber)))
				keep->push_back(strict);
		}
		for (std::uint32_t f = 0; f < a_faces.size() && f < traits.faces; ++f) {
			if (!a_faces[f].drawn)
				continue;
			BuildDrawsLatch latch{};
			latch.cullFlags = traits.frustumCull ? 1u : 0u;
			latch.visibilityStamp = frameNumber & kFrustumStampMask;
			LatchCullCamera(latch, a_faces[f].viewProj, a_faces[f].eye);
			ApplyViewCullShape(a_faces[f].cull, latch);
			LatchMapHide(latch);
			auto& cull = faces.emplace_back(Direct::CullViewOfLatch(type, f, latch));
			if (volumes) {
				cull.shadowVolumes = volumes->data();
				cull.shadowVolumeCount = static_cast<std::uint32_t>(volumes->size());
				cull.strict = strict.get();
			}
		}
		std::vector<Direct::HostedFaceDraw> families;
		const auto& view = *state.resources;
		const auto& adopted = Adopted();
		for (std::size_t d = 0; traits.trees && d < Extensions::kDrawFamilies; ++d) {
			const auto& drawn = shape->faces[d];
			if (!Extensions::DrawFamilyHasFaces(static_cast<Api::DrawFamily>(d)) || !drawn.pipeline.valid() || !drawn.groups)
				continue;
			for (const auto& face : faces) {
				const auto& list = view.faceLists[d][face.viewIndex];
				if (!list || !adopted.Names(list))
					continue;
				const auto& version = adopted.Of(list).version;
				if (!version || !version->buffer)
					continue;
				families.push_back({ static_cast<std::uint32_t>(d), face.viewIndex, view.faceRowsRef[d][face.viewIndex], version->buffer->GetAPIResource().GetHandle(),
					drawn.pipeline, drawn.signature });
				keep->push_back(version);
			}
		}
		Direct::HostedViewCommit commit{ type, shape, state.resources, faces, families, std::move(keep) };
		Direct::HostedViewCommitted(commit);
	}

	namespace
	{
		/** @brief At EpochBefore or EpochCommit. */
		void RunEpochWork(Api::ViewSetId a_view, Api::ViewPoint a_point, std::vector<std::shared_ptr<const void>>* a_owners = nullptr)
		{
			const auto& work = Extensions::ViewEntryOf(a_view).work[static_cast<std::size_t>(a_point)];
			if (work.empty())
				return;
			const auto& frame = Scene::FrameView::Get();
			const Api::ViewPointContext context{ frame.SceneStep(), &frame.GetTables(), FrameCatalog(), a_owners };
			for (const auto run : work)
				run(context);
		}
	}

	IndirectDraws::ViewSubmit IndirectDraws::Impl::SubmitDirectViewEpoch(ViewKind a_view, std::uint32_t a_epoch, RenderGraphRuntime::Segment a_segment,
		const IndirectDraws::ViewListed& a_listed, std::span<const ViewFace> a_faces)
	{
		if (!a_faces.empty() || !EpochCovered(a_epoch))
			return IndirectDraws::ViewSubmit::NoRevision;
		const std::span<const MainPayload* const> payloads(a_listed.owners.data(), a_listed.ownerCount);
		auto owners = EpochOwners(payloads);
		if (!owners)
			return IndirectDraws::ViewSubmit::NoOwners;
		bool reached = false;
		const auto revision = RevisionOf(a_epoch);
		RunEpochWork(a_view, Api::ViewPoint::EpochBefore, &owners.List());
		const bool ok = Direct::ExecuteEpoch(a_segment, [&] {
			RunEpochWork(a_view, Api::ViewPoint::EpochCommit);
			reached = Direct::FirstPersonColourReached();
			if (revision && revision.recordings && !revision.recordings->recordings.empty())
				SubmitRevisionRecording(a_epoch, *revision.recordings, 0);
			owners.Seal(scene.get()); }, owners.Handle());
		if (!ok)
			return IndirectDraws::ViewSubmit::Failed;
		return reached ? IndirectDraws::ViewSubmit::Submitted : IndirectDraws::ViewSubmit::NoRevision;
	}

	IndirectDraws::ViewSubmit IndirectDraws::SubmitViewEpoch(Api::ViewSetId a_view, std::uint32_t a_epoch, const ViewListed& a_listed,
		std::span<const ViewFace> a_faces, std::uint32_t* a_drawn, std::array<std::uint64_t, 2>* a_nullTextures)
	{
		const auto& epochs = ViewEpochsOf(a_view);
		const std::uint32_t epoch = epochs.epochs[a_epoch];
		// The host's recording carries a hosted epoch's passes. In CPU mode the depth site draws the view.
		if (EpochTraitsOf(epoch).hostedBy != kNoEpoch) {
			const auto submitted = impl->CommitHostedView(a_view, epoch, a_listed, a_faces, a_drawn, a_nullTextures);
			// A GPU-driven frame posts only first person, whose forward part the CPU draws.
			const bool posted = Direct::CpuFrame() || TraitsOf(a_view).forwardPart;
			if (!posted || submitted != ViewSubmit::Submitted || a_faces.empty())
				return submitted;
			impl->PostHostedView(a_view, epoch, a_faces);
			return submitted;
		}
		if (impl->hostedCommit.host != kNoEpoch) {
			static bool logged = false;
			if (!std::exchange(logged, true))
				logger::error("[DCLF] the {} epoch was submitted inside the {} epoch's commit, which only its hosted epochs commit into", EpochTraitsOf(epoch).name,
					EpochTraitsOf(impl->hostedCommit.host).name);
			return ViewSubmit::Failed;
		}
		// Only first person's colour, which draws what its depth pass culled.
		if (Direct::CpuFrame())
			return impl->SubmitDirectViewEpoch(a_view, epoch, epochs.segments[a_epoch], a_listed, a_faces);
		// Coverage was decided before the engine drew.
		const auto revision = impl->RevisionOf(epoch);
		if (!revision)
			return ViewSubmit::NoRevision;
		std::shared_ptr<const ViewFrame> shape;
		if (!a_faces.empty())
			shape = revision.shape->Value<ViewFrame>();
		auto& state = impl->View(a_view);
		const bool ownFrame = !a_faces.empty() && state.resources && state.resources->frameConstants;
		const std::span<const MainPayload* const> payloads(a_listed.owners.data(), a_listed.ownerCount);
		auto owners = ownFrame ? OwnFrameOwners(payloads, impl->adoptedSnapshot) : impl->EpochOwners(payloads);
		if (!owners)
			return ViewSubmit::NoOwners;
		if (ownFrame)
			ResolveViewFrameTextures(state, owners.List());
		ViewFamilyRows rows{};
		const bool trees = !a_faces.empty() && TraitsOf(a_view).trees;
		if (trees)
			rows = impl->ViewFaceRows(a_view, *shape, owners.List());
		std::uint32_t drawn = 0;
		// The CPU draws first person's forward part. Its run is handed to the epoch's late pass ahead of execution.
		const bool handedOff = a_faces.empty() && TraitsOf(a_view).forwardPart && Direct::FirstPersonColourReached();
		RunEpochWork(a_view, Api::ViewPoint::EpochBefore, &owners.List());
		const bool ok = RenderGraphRuntime::Get().ExecuteEpoch(epochs.segments[a_epoch], [&](org::RenderGraph&) {
			RunEpochWork(a_view, Api::ViewPoint::EpochCommit);
			if (!a_faces.empty())
				drawn = impl->CommitView(*shape, a_faces, a_listed.inputs, trees ? &rows : nullptr);
			else if (const auto frame = revision.shape->Value<ViewFrame>(); frame && frame->latch) {
				// Without faces nothing commits the view's latch, and a pass that reads it must not get an earlier submission's values.
				frame->latch->Zero(org::host::CurrentRun(*RenderGraphRuntime::Get().Host()));
			}
			impl->SubmitRevisionRecording(epoch, *revision.recordings, 0);
			owners.Seal(impl->scene.get());
			Direct::AdoptSiteRun(); }, owners.Handle());
		if (!ok && handedOff)
			Direct::ForwardHandOffCancel();
		if (!ok)
			return ViewSubmit::Failed;
		if (a_drawn)
			*a_drawn = drawn;
		if (a_nullTextures && ownFrame)
			*a_nullTextures = state.nullTextures;
		return ViewSubmit::Submitted;
	}

	bool IndirectDraws::ViewCovered(Api::ViewSetId a_view) const
	{
		return impl && impl->ViewCovered(a_view);
	}

	bool IndirectDraws::ViewDrawable(Api::ViewSetId a_view) const
	{
		// A capability, not a per-frame state: each member still waits for its own pipelines.
		return impl && Extensions::ViewRegistered(a_view) && impl->View(a_view).LaneTargets().colour != DXGI_FORMAT_UNKNOWN;
	}

	bool IndirectDraws::ViewSlotReady(Api::ViewSetId a_view, const SceneTables& a_tables, const Lookups& a_lookups, const PipelineCatalog* a_catalog, std::uint32_t a_slot) const
	{
		if (Extensions::ViewEntryOf(a_view).membership == Api::ViewMembership::LodTechniques) {
			// From a_catalog, as the revision shapes do, never from the render thread's per-frame pipeline list.
			const ForwardTargets targets = impl->View(a_view).LaneTargets();  // the published copy, not the render thread's
			if (!a_catalog || targets.colour == DXGI_FORMAT_UNKNOWN || a_slot >= a_tables.objects.size())
				return false;
			const std::uint32_t p = a_tables.objects[a_slot].pipelineIndex;
			// The view does not draw it, so nothing waits on it.
			if (p < a_tables.pipelines.size() && LeftOut(impl->View(a_view), a_tables.pipelines[p].passDescriptor))
				return true;
			ForwardPipelineKey key;
			return p < a_tables.pipelines.size() && ViewForwardKey(a_view, a_tables, p, 0, key) && ForwardPipelineOf(a_catalog, key, targets).valid();
		}
		const auto& state = impl->View(a_view);
		const ForwardTargets targets = state.LaneTargets();
		if (!a_catalog || targets.colour == DXGI_FORMAT_UNKNOWN || a_slot >= a_tables.objects.size())
			return false;
		const std::uint32_t p = a_tables.objects[a_slot].pipelineIndex;
		// A forward key draws with the main set's colour pipeline.
		if (p < a_tables.pipelines.size() && RasterForward(a_tables.pipelines[p].rasterFlags))
			return IndirectStateValid(*a_catalog);
		if (p < a_tables.pipelines.size() && LeftOut(state, a_tables.pipelines[p].passDescriptor))
			return true;
		ForwardPipelineKey key;
		if (p >= a_tables.pipelines.size() || !ViewForwardKey(a_view, a_tables, p, 0, key))
			return false;
		if (!ForwardPipelineOf(a_catalog, key, targets).valid())
			return false;
		// Building the indirect state per slot would copy every pipeline's handles.
		const auto setIndex = p < a_lookups.pipelines.size() ? a_lookups.pipelines[p].setIndex : Lookups::kNone;
		return setIndex != Lookups::kNone && ZGroupPipelineReady(*a_catalog, setIndex);
	}
}
