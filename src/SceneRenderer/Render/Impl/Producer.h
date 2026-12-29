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
			// Of the publication being made, not the frame's at the time the inputs were posted.
			ToggleSet toggles{};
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
		::RenderGraph::Frame::LatestSlot<RevisionInputs, ::RenderGraph::Frame::WholeValue> revisionInputsSlot;
		RevisionInputs postedInputs;        // the render thread's
		std::uint64_t postedVolatiles = 0;  // the render thread's: VolatileInputs at its last post
		/** @brief Served at the build point, before its build. */
		::RenderGraph::Frame::LatestSlot<ShadowSlotsRequest, ::RenderGraph::Frame::WholeValue> shadowSlotsSlot;
		/**
		 * @brief The scene revisions. A recording needs exactly its shape and versions, so an unchanged epoch keeps the last recording and any
		 * other is recorded on ORG's host thread.
		 */
		struct SceneRevisions
		{
			// An epoch that shares a shape holds its source's.
			static constexpr std::uint32_t kVersionsSlot = 0, kShapeSlot = 1, kRecordingSlot = kShapeSlot + kMaxEpochs, kSlots = kRecordingSlot + kMaxEpochs;
			// The builder's. A revision's last recording completing wakes it.
			org::async::RevisionAssembler assembler{ kSlots, [] { WakeSnapshotBuilder(); } };
			SealedSet sealed;
			std::shared_ptr<const MainLayout> layout;
			// A recording belongs to its graph build, so a new build needs a new fragment and every epoch is recorded again.
			std::shared_ptr<const org::async::RevisionFragment> versionsFragment;
			std::shared_ptr<const NamedVersions> versionsFragmentSet;  // the sealed set versionsFragment was made for
			SegmentBuilds graphBuilds{};                               // RevisionInputs::dclfBuilds it was made for
			// RevisionInputs::frameVersionsSerial it was made for. New ones make every epoch record again.
			std::uint64_t frameVersions = ~0ull;
			std::uint64_t growthWaits = 0;  // makes whose set waited on a growth, since the last report
			std::uint64_t buildWaits = 0;   // makes that sealed nothing while waiting for a graph build
			// Makes that sealed nothing because the host no longer records on a build their inputs name (StaleInputBuild). The total paces the
			// log lines.
			std::uint64_t staleBuildWaits = 0, staleBuildWaitsTotal = 0;
			std::uint64_t seals = 0, versionSets = 0, sealFailures = 0;
			// What the last sealed revision names, which its snapshot's draws embed.
			std::shared_ptr<const NamedVersions> revisionVersions;
			std::shared_ptr<const MainLayout> revisionLayout;
			struct EpochStats
			{
				std::uint64_t changed = 0, requested = 0, refused = 0;
				// Written by completions on ORG's host thread. droppedTotal paces the log lines.
				std::atomic<std::uint64_t> recorded = 0, dropped = 0, shapes = 0;
				std::atomic<std::uint64_t> droppedTotal = 0;
			};
			std::array<EpochStats, kMaxEpochs> epochs;
			// The builder's last seal's. Each posted snapshot takes it along, for CoverageState.
			std::shared_ptr<const EmptyRecordings> emptyRecordings;
			// The frame owns everything from here on.
			org::async::RevisionAssembler::Lease active;
			std::uint64_t latchedMisses = 0;
			// Since the last report. variants counts submissions of a recording other than the first.
			std::array<std::uint64_t, kMaxEpochs> unrevised{}, latchClamped{}, submitted{}, variants{};
			std::uint64_t occlusionSubmitted = 0;
			// Whether the selected revision has recordings for the graph as built now, and why not.
			std::array<bool, kMaxEpochs> covered{};
			std::array<NotDrawnReason, kMaxEpochs> notDrawn{};
			bool explicitBuilds = false;
			std::uint64_t builds = 0, uncoveredFrames = 0, ticketsReleased = 0;
			// The first uncovered frame since the last report, with its CoverageState.
			std::string firstUncovered;
			std::array<std::uint64_t, kMaxEpochs> uncovered{};
			/** @brief What an epoch's recordings are for: the versions, the shape, then each hosted shape. */
			struct RecordingInputs
			{
				std::vector<std::shared_ptr<const org::async::RevisionFragment>> fragments;
				org::RecordingTimestampMode timestampMode = org::RecordingTimestampMode::Off;
				friend bool operator==(const RecordingInputs&, const RecordingInputs&) = default;
			};
			struct RecordingInputsHash
			{
				std::uint64_t operator()(const RecordingInputs& a_inputs) const
				{
					std::uint64_t hash = 0xcbf29ce484222325ull ^ static_cast<std::uint64_t>(a_inputs.timestampMode);
					for (const auto& fragment : a_inputs.fragments)
						hash = (hash ^ static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(fragment.get()))) * 0x100000001b3ull;
					return hash;
				}
			};
			// The current inputs and the last ones.
			static constexpr std::size_t kRecordingsKept = 2;
			// An entry's payload is the fragment its recordings resolve. The builder looks up and adds.
			using RecordingCache = ::RenderGraph::Frame::EpochRecordings::Cache<RecordingInputs, kRecordingsKept,
				::RenderGraph::Frame::EpochRecordings::AfterDrop::AskAgain, RecordingInputsHash, std::shared_ptr<org::async::RevisionFragment>>;
			std::array<RecordingCache, kMaxEpochs> recordingCaches;
		} revisions;
		/** @brief Requests not yet completed. The build point releases unsubmitted tickets for them. */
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
