#pragma once


#include "RenderGraph/Frame/EpochRecordings.h"
#include "SceneRenderer/Observe/ParityCounter.h"
#include "SceneRenderer/Render/Main/Resources.h"
#include "SceneRenderer/Render/Payload/KeptStores.h"
#include "SceneRenderer/Render/Resources/IndexPool.h"
#include "SceneRenderer/Render/Revision/Revision.h"
#include "SceneRenderer/Render/Shadow/ShadowPayload.h"

#include <optional>
#include <string>

namespace SceneRenderer
{
	struct ImplProducer
	{
		/** @brief What a revision's main shapes need from the frame's captures, per segment. */
		struct MainEpochInputs
		{
			std::array<bool, 2> known{};
			std::array<MainViewport, 2> viewport{};
			std::array<FrameBlockSizes, 2> blockSizes{};
		} mainEpochInputs;
		/** @brief The snapshot builder's. Its only inputs are RevisionInputs and its request. */
		struct RevisionProducer
		{
			RevisionInputs inputs;
			std::uint32_t frame = 0;
			RevisionLatchLayouts latches;
			RevisionLatchHandles latchHandles;
			MadeShapes made;
			std::vector<ShadowViewLayout> occlusionLayouts;
			// Recent sets of shadow views in use, newest first. Each gets its own recording variant.
			std::vector<std::uint64_t> recentActiveViews;
			DrawBoundStore drawBound;
			IndexPool::Bound poolBound;
			RowBucketsCache rowBuckets;
			MainLayout mainLayout;
			MainLayoutWindows mainWindows;
			bool mainLayoutMade = false;
			// The builds a frame request was made at, until a newer one. Sealing before that would record without its declarations.
			std::optional<SegmentBuilds> buildWantedAfter;
		} producer;
		/** @brief Brings the draw bound up to date with the tables' change log. */
		void UpdateDrawBound(const SceneTables& a_tables, std::uint32_t a_generation);
		/** @brief Posted by the render thread, taken at each make's start. */
		org::async::LatestSlot<RevisionInputs> revisionInputsSlot;
		RevisionInputs postedInputs;        // the render thread's
		std::uint64_t postedVolatiles = 0;  // the render thread's: VolatileInputs at its last post
		/** @brief Served at the build point, before its build. */
		org::async::LatestSlot<ShadowSlotsRequest> shadowSlotsSlot;
		/**
		 * @brief The snapshot builder's scene revisions, one at a time. A recording needs exactly its shape and versions, so an unchanged
		 * epoch keeps the last recording and any other is recorded on ORG's host thread.
		 */
		struct SceneRevisions
		{
			SealedSet sealed;
			std::shared_ptr<const MainLayout> layout;
			std::shared_ptr<SceneRevision> made;  // the last one assembled
			std::uint64_t growthWaits = 0;  // makes whose set waited on a growth, since the last report
			std::uint64_t buildWaits = 0;   // makes that sealed nothing while waiting for a graph build
			// Makes that sealed nothing because the host no longer records on a build their inputs name (StaleInputBuild). The total paces the
			// log lines.
			std::uint64_t staleBuildWaits = 0, staleBuildWaitsTotal = 0;
			std::uint64_t seals = 0, versionSets = 0, remakes = 0;  // remakes: for a dropped recording
			struct EpochStats
			{
				std::uint64_t changed = 0, requested = 0, refused = 0;
				// Written by completions on ORG's host thread. droppedTotal paces the log lines.
				std::atomic<std::uint64_t> recorded = 0, dropped = 0, shapes = 0;
				std::atomic<std::uint64_t> droppedTotal = 0;
			};
			std::array<EpochStats, kMaxEpochs> epochs;
			// The frame owns everything from here on.
			std::uint64_t latchedMisses = 0;
			// Since the last report. variants counts submissions of a recording other than the first.
			std::array<std::uint64_t, kMaxEpochs> unrevised{}, latchClamped{}, submitted{}, variants{};
			std::uint64_t occlusionSubmitted = 0;
			// Whether the selected revision has recordings for the graph as built now, and why not.
			std::array<bool, kMaxEpochs> covered{};
			std::array<NotDrawnReason, kMaxEpochs> notDrawn{};
			/** @brief What an epoch's recordings are for, besides the versions and builds, whose change empties the caches. */
			struct RecordingInputs
			{
				std::vector<EpochShape> shapes;  // its own, then each hosted epoch's
				std::uint32_t hosted = 0;        // which epochs those are
				org::RecordingTimestampMode timestampMode = org::RecordingTimestampMode::Off;
				friend bool operator==(const RecordingInputs&, const RecordingInputs&) = default;
			};
			struct RecordingInputsHash
			{
				std::uint64_t operator()(const RecordingInputs& a_inputs) const
				{
					Util::Fnv1a hash;
					hash.Mix(static_cast<std::uint64_t>(a_inputs.timestampMode));
					hash.Mix(a_inputs.hosted);
					for (const auto& shape : a_inputs.shapes)
						for (const void* part : { static_cast<const void*>(shape.main.get()), static_cast<const void*>(shape.shadow.get()), static_cast<const void*>(shape.view.get()) })
							hash.Mix(part);
					return hash.Value();
				}
			};
			// The current inputs and the last ones.
			static constexpr std::size_t kRecordingsKept = 2;
			// An entry's payload is its recordings as a revision holds them, made once they are in. The builder looks up and adds.
			using RecordingCache = ::RenderGraph::Frame::EpochRecordings::Cache<RecordingInputs, kRecordingsKept,
				::RenderGraph::Frame::EpochRecordings::AfterDrop::AskAgain, RecordingInputsHash, std::shared_ptr<const RevisionRecordings>>;
			std::array<RecordingCache, kMaxEpochs> recordingCaches;
			std::array<RecordingCache::EntryPtr, kMaxEpochs> waits;  // what made still lacks
		} revisions;
		/** @brief Requests not yet completed. The build point releases unsubmitted tickets for them. The last one to complete wakes the builder. */
		std::atomic<std::uint32_t> recordingsOutstanding{ 0 };
		/** @brief What the shapes are made from, in groups hashed separately. Shapes are remade only when one moves. */
		enum ShapesKeyGroup : std::size_t
		{
			kKeyVersions,
			kKeyPipelines,
			kKeyLookups,
			kKeyMain,
			kKeyShadow,
			kKeyBound,
			kKeyViewFirst,  // one group per view set, in set order (ViewSlots)
			kKeyGroups = kKeyViewFirst + Api::kMaxViewSets
		};
		// KeyGroupName names the view sets' groups by their set.
		static constexpr std::array<const char*, kKeyViewFirst> kKeyGroupNames = { "named set", "pipelines", "lookups", "main latch and captures", "shadow latch and layouts",
			"casting bound outgrown" };
		using ShapesKey = std::array<std::uint64_t, kKeyGroups>;
		ShapesKey revisionShapesKey{};
		std::array<std::uint64_t, kKeyGroups> shapesMadeBy{};  // since the last report, by the group whose inputs moved
		std::uint64_t shapesMade = 0, shapesKept = 0;
		// Development runs: kept shapes compared with ones made again (AuditKeptShapes).
		DCLF::Diagnostics::ParityCounter keptShapes;
		// Only outgrowing the casting bound remakes the shapes.
		std::uint64_t shadowBoundChecked = ~0ull, shadowBoundOutgrown = 0;
	};
}
