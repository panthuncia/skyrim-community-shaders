// The CPU pipeline's view batches. Each view gets a list of fixed-size SoA batches built from the scene list. The resident
// sequences are what BuildDrawsCS would store for each drawn range, kept in a pooled buffer version of their own.

#include "SceneRenderer/Render/Snapshot/ViewBatches.h"
#include "SceneRenderer/Extensions/MainRanges.h"
#include "SceneRenderer/Gpu/PooledBackings.h"
#include "SceneRenderer/Render/Internal.h"
#include "SceneRenderer/Render/Snapshot/ShadowCasters.h"
#include "SceneRenderer/Render/Snapshot/ViewBatchesInternal.h"
#include "Utils/Zones.h"

#include "RenderGraph/Async/Retirement.h"
#include "RenderGraph/Fatal.h"
#include "SceneRenderer/Runtime/SceneGraph.h"
#include <ORGModuleServices/ElasticCapacity.h>

#include <ORGModuleServices/BackingPool.h>
#include <ORGModuleServices/GrowthPolicy.h>
#include <ORGModuleServices/VersionedBufferBuild.h>
#include <OpenRenderGraph/Host/HostAccess.h>
#include <Render/Runtime/IUploadService.h>
#include <Resources/Buffers/Buffer.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdlib>
#include <cstring>

namespace SceneRenderer::Draws
{
	using namespace detail;

	namespace
	{
		/** @brief A sequences version's ref at byte 0, or null without a backing or a graph host. */
		RenderGraph::BufferRef SequencesRefOf(const org::services::PublishedBufferVersion& a_version)
		{
			auto* host = RenderGraphRuntime::Get().Host();
			const auto& buffer = a_version.lease ? a_version.lease->buffer : nullptr;
			return host && buffer ? RenderGraph::MakeBufferRef(org::host::Device(*host), buffer->GetAPIResource().GetHandle(), 0, std::source_location::current()) :
			                        RenderGraph::BufferRef{};
		}

		/** @brief a_lanes rounded up to a multiple of 8, within [8, 65528], because a lane index is 16 bits. */
		std::uint32_t RoundedLanes(unsigned long a_lanes)
		{
			return std::max<std::uint32_t>(8, (static_cast<std::uint32_t>(std::min<unsigned long>(a_lanes, 65528)) + 7) & ~7u);
		}

		/** @brief The live lane setting, seeded from CS_DCLF_CPU_BATCH. */
		std::atomic<std::uint32_t>& LiveLanes()
		{
			static std::atomic<std::uint32_t> lanes{ [] {
				if (const auto& text = SwitchValue(Switch::CpuBatch); !text.empty())
					if (const unsigned long parsed = std::strtoul(text.c_str(), nullptr, 10); parsed != 0)
						return RoundedLanes(parsed);
				return Direct::kDefaultBatchLanes;
			}() };
			return lanes;
		}

		/** @brief Builder thread. Make a_in's forward-only set and write its sequences to a_sequences. Its few lanes are all movers. */
		std::shared_ptr<Direct::ViewBatchSet> MakeForwardBatches(const ViewBatchInputs& a_in, std::vector<DrawSequence>& a_sequences)
		{
			DCLF_ZONE("CS.DCLF.ViewBatches");
			const RowBases rows = RowBasesOf(a_in);
			auto set = NewSet(a_in, rows, BatchLanes());
			set->forwardOnly = true;
			auto& scratch = BuilderScratch();
			for (auto& lanes : scratch.lanes)
				lanes.clear();
			a_sequences.reserve(scratch.lastSequences + scratch.lastSequences / 8);
			set->sequenceArgs.reserve(scratch.lastSequences + scratch.lastSequences / 8);
			SequenceSink sink{ a_sequences, set->sequenceArgs, GeometriesOf(a_in) };
			ListBuilder lists(a_in, rows, sink, scratch);
			lists.FindActorRoots(a_in);
			ForEachInput(a_in, [&](const DrawInput& a_input) { lists.Add(a_input); });
			set->sequenceCount = static_cast<std::uint32_t>(a_sequences.size());
			scratch.lastSequences = a_sequences.size();
			ankerl::unordered_dense::map<std::uint32_t, std::uint32_t> bucketOf;
			std::size_t batches = 0;
			for (std::size_t v = 0; v < Direct::kViewTypes; ++v) {
				SortList(scratch.lanes[v], set->buckets[v], bucketOf);
				batches += (scratch.lanes[v].size() + set->lanes - 1) / set->lanes;
			}
			// One allocation for every batch's columns. Not zeroed, because nothing past a batch's count is read.
			const std::size_t batchBytes = std::size_t(set->lanes) * kLaneBytes;
			set->storage = StoragePool::Get().Take(batches * batchBytes);
			std::size_t next = 0;
			for (std::size_t v = 0; v < Direct::kViewTypes; ++v) {
				LayOutLanes(scratch.lanes[v], static_cast<std::uint32_t>(v), set->lanes, set->storage.get() + next * batchBytes, 0, set->lists[v], *a_in.tables, nullptr,
					set->moverLanes);
				next += set->lists[v].size();
			}
			return set;
		}
	}

	// ---- The sequences' version. Same rules as the payload: written into a backing no frame reads, GPU ready before posting.

	struct ViewBatchBuilder::Pending
	{
		std::atomic<bool> done{ false };
		std::shared_ptr<const org::services::PublishedBufferVersion> version;  // null if failed
		std::string error;
		std::uint64_t write = 0;
		bool lists = false;  // made by the incremental lists
	};

	namespace
	{
		/** @brief The sequences' backing pool. Never destroyed, because a lease may return late. */
		const std::shared_ptr<org::services::BackingPool>& SequencesPool()
		{
			static const auto* pool = new std::shared_ptr<org::services::BackingPool>(org::services::BackingPool::Create(PooledBackings::PerFrameHooks(), ::RenderGraph::Frame::Retirement::Clock(),
				{ .name = "cs.dclf.cpu.sequences",
					// A frame in flight's set, the installed one's, the one being built, and a set a site still holds per frame slot.
					.maxPerClass = RenderGraphRuntime::kGameFramesInFlight + 3,
					.framesInFlight = RenderGraphRuntime::kGameFramesInFlight,
					.spareFree = 1 }));
			return *pool;
		}

		/** @brief Post a set's sequence upload. False when refused, and then a_pending never completes. */
		bool PostSequences(SequencesUpload a_upload, const std::shared_ptr<org::runtime::IUploadService>& a_uploads, std::uint64_t a_version,
			const std::shared_ptr<ViewBatchBuilder::Pending>& a_pending);
	}

	std::uint32_t BatchLanes()
	{
		return LiveLanes().load(std::memory_order_relaxed);
	}

	void SetBatchLanes(std::uint32_t a_lanes)
	{
		LiveLanes().store(RoundedLanes(a_lanes), std::memory_order_relaxed);
	}

	ViewBatchBuilder::ViewBatchBuilder() = default;
	ViewBatchBuilder::~ViewBatchBuilder() = default;

	void ViewBatchBuilder::Reset()
	{
		payload = nullptr;
		set.reset();
		building.reset();
		pending.reset();  // a version in flight still finishes into its own Pending
		failed = false;
	}

	bool ViewBatchBuilder::Ready(const ViewBatchInputs& a_in)
	{
		// A new payload or a lane count change remakes the set.
		if (const std::uint32_t want = BatchLanes(); payload != a_in.payload || lanes != want || forwardOnly != a_in.forwardOnly) {
			Reset();
			payload = a_in.payload;
			lanes = want;
			forwardOnly = a_in.forwardOnly;
		}
		if (!a_in.payload || set || failed)
			return true;
		if (!pending) {
			if (!a_in.tables || (!a_in.main && !a_in.shadow)) {
				failed = true;
				return true;
			}
			SequencesUpload upload;
			if (a_in.forwardOnly) {
				auto sequences = std::make_shared<std::vector<DrawSequence>>();
				building = MakeForwardBatches(a_in, *sequences);
				building->ownSequences = sequences;
				const auto* view = sequences.get();
				upload.total = view->size();
				upload.emit = [view](const std::function<void(const void*, std::size_t, std::uint64_t)>& a_write) {
					a_write(view->data(), view->size() * sizeof(DrawSequence), 0);
				};
				upload.keep = sequences;
			} else {
				auto& values = FrameValues::Get();
				if (auto taken = values.TakeSpheres(FrameValues::SphereReader::ViewLists))
					spheres = std::move(taken);
				values.RequestSpheres(FrameValues::SphereReader::ViewLists);
				if (!lists)
					lists = std::make_unique<SceneLists>();
				building = lists->Make(a_in, spheres, versions + 1, upload);
				if (++listSets % 128 == 0)
					if (const auto line = lists->TakeReport(); !line.empty())
						logger::info("{}", line);
			}
			if (ShadowEvents::On()) {
				if (!casters)
					casters = std::make_unique<ShadowCasters>();
				building->casterSerial = casters->Update(a_in);
			}
			if (!upload.total) {
				set = std::move(building);
				return true;
			}
			if (!a_in.uploads || !a_in.uploads->HasDedicatedStreamingQueue()) {
				static std::atomic<bool> logged{ false };
				if (!logged.exchange(true))
					logger::info("[DCLF] CPU pipeline: the view batches' sequences wait for the dedicated upload queue; snapshots have no batches until it is made");
				building.reset();
				failed = true;
				return true;
			}
			auto posted = std::make_shared<Pending>();
			posted->write = ++versions;
			posted->lists = !a_in.forwardOnly;
			if (!PostSequences(std::move(upload), a_in.uploads, posted->write, posted)) {
				if (lists)
					lists->Reset();
				building.reset();
				failed = true;
				return true;
			}
			pending = std::move(posted);
			return false;
		}
		if (!pending->done.load(std::memory_order_acquire))
			return false;
		const auto done = std::move(pending);
		if (done->lists && lists)
			lists->Posted(done->write, done->version);
		if (!done->version) {
			// As for the payload's parts: no frame can draw without it.
			::RenderGraph::Fatal("DCLF view batches", fmt::format("version {} of the sequences failed: {}", done->write, done->error));
		}
		building->sequencesVersion = done->version;
		building->sequencesAddress = done->version->lease->address;
		// Not a raw ref, because the CPU sites declare the sequences and the frame publishes their version.
		building->sequencesRef = SequencesRefOf(*done->version);
		set = std::move(building);
		return true;
	}

	namespace
	{
		bool PostSequences(SequencesUpload a_upload, const std::shared_ptr<org::runtime::IUploadService>& a_uploads, std::uint64_t a_version,
			const std::shared_ptr<ViewBatchBuilder::Pending>& a_pending)
		{
			org::services::VersionedBufferBuildInput input;
			input.uploadOwner = a_uploads;
			input.uploadService = a_uploads.get();
			input.debugName = "cs.dclf.cpu.sequences";
			input.writeSequence = a_version;
			input.elementStride = sizeof(DrawSequence);
			input.elementCount = a_upload.total;
			input.capacity = std::max<std::uint64_t>(input.elementCount, 1);
			input.growth = org::services::GrowthPolicy::Headroom(25, 64);
			input.shrink = PooledBackings::Shrink();
			input.flags.deviceAddress = true;
			input.backingPool = SequencesPool();
			// Never patch a backing in place. An incremental version copies its predecessor on the GPU, then adds its own writes.
			input.previous = std::move(a_upload.previous);
			input.keep = std::move(a_upload.keep);
			input.changedSince = a_upload.changedSince ? std::move(a_upload.changedSince) :
			                                             [](std::uint64_t) -> std::optional<std::vector<org::services::BufferByteRange>> { return std::nullopt; };
			input.emitDelta = std::move(a_upload.emit);
			auto tag = std::make_shared<Runtime::PayloadPartTag>();
			tag->built = [](const org::services::PublishedBufferVersion&) {};
			input.tag = std::move(tag);
			return SceneScheduler::Graph().PostPayloadPart(std::move(input), [a_pending](std::shared_ptr<const org::services::PublishedBufferVersion> a_built, std::string a_error) {
				a_pending->version = std::move(a_built);
				a_pending->error = std::move(a_error);
				a_pending->done.store(true, std::memory_order_release);
				WakeSnapshotBuilder();
			});
		}
	}

	void BindViewBatches(const Direct::ViewBatchSet& a_set, std::uint64_t a_point)
	{
		if (a_set.sequencesVersion && a_point)
			a_set.sequencesVersion->lease.Bind(a_point);
	}

	namespace
	{
		RenderGraph::LateRefBuffer& SequencesLate()
		{
			static RenderGraph::LateRefBuffer late("cs.dclf.cpu.sequences");
			return late;
		}
	}

	void PublishViewBatches(const Direct::ViewBatchSet* a_set)
	{
		const auto& version = a_set ? a_set->sequencesVersion : nullptr;
		if (!version || !version->lease) {
			SequencesLate().Publish(nullptr, nullptr);
			return;
		}
		SequencesLate().Publish(version->lease->buffer, version, a_set->sequencesRef);
	}

	void DeclareViewBatchReads(org::RenderPassBuilder& a_builder, RenderGraph::DeclaredRefs& a_out)
	{
		SequencesLate().Declare(a_builder, RenderGraph::RefAccess::Read, a_out);
	}
}
