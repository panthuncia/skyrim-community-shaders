#pragma once


#include "RenderGraph/Async/LatestSlot.h"
#include "RenderGraph/Frame/Starvation.h"
#include "SceneRenderer/Api/DrawFamilies.h"
#include "SceneRenderer/Extensions/SceneResources.h"
#include "SceneRenderer/Render/Main/Resources.h"
#include "SceneRenderer/Render/Payload/KeptStores.h"
#include "SceneRenderer/Render/Payload/MainPayload.h"
#include "SceneRenderer/Render/Payload/PayloadVersions.h"
#include "SceneRenderer/Render/Revision/Revision.h"
#include "SceneRenderer/Render/Shadow/ShadowBuild.h"
#include "SceneRenderer/Render/Shadow/ShadowFrame.h"
#include "SceneRenderer/Render/Shadow/ShadowPayload.h"
#include "Snapshot/Holders.h"

namespace SceneRenderer
{
	namespace Direct
	{
		struct ViewBatchSet;
	}
	namespace Draws
	{
		class ViewBatchBuilder;
	}

	struct ImplSnapshotBuilder
	{
		/** @brief A publication's draws, built ahead and committed by the frames that install it. */
		struct DrawPublication
		{
			HeldTables<"built draws"> tables;
			friend ::Snapshot::VersionHolds::Record* HoldsOf(const DrawPublication& a_draws) { return a_draws.tables ? HoldsOf(*a_draws.tables) : nullptr; }
			std::shared_ptr<const StreamViews> streams;
			std::array<std::shared_ptr<MainPayload>, 2> payloads;  // kAsyncColour, kAsyncZPrepass
			std::shared_ptr<ShadowPayload> shadow;                 // with its exclusions
		};
		template <::Snapshot::VersionHolds::SiteName Site>
		using HeldDraws = ::Snapshot::VersionHolds::Held<DrawPublication, Site>;
		/** @brief The main payload a publication's payload takes its parts from: the colour build's, else the Z-prepass's. */
		static const MainPayload* NewestMainPayload(const DrawPublication& a_draws)
		{
			return a_draws.payloads[kAsyncColour] ? a_draws.payloads[kAsyncColour].get() : a_draws.payloads[kAsyncZPrepass].get();
		}
		struct AheadContext
		{
			bool valid = false;
			std::array<MainInputs, 2> inputs;
			std::array<bool, 2> build{};
			std::shared_ptr<Resources> target;
			bool shadow = false;
			ShadowInputs shadowInputs;
			std::shared_ptr<ShadowResources> shadowTarget;
		};
		// Render thread. The fits the builds ahead are made against, main and shadow.
		std::array<SceneFit, 2> postedFit{};
		std::uint64_t postedFitSerial = 0;
		// A fit reads only these, so it is remade only when one of them changes.
		std::uint64_t fitSetSerial = ~0ull;
		std::weak_ptr<const void> fitMain, fitShadow;
		/** @brief The frame start's immutable post for the coordinator. */
		struct AheadPost
		{
			AheadContext context;
			std::array<SceneFit, 2> fit{};
			std::uint64_t fitSerial = 0;
		};
		::RenderGraph::Frame::LatestSlot<AheadPost, ::RenderGraph::Frame::WholeValue> aheadSlot;
		AheadPost aheadTaken;  // the coordinator's
		// Context for main resources made at a frame's Setup, so a snapshot for them need not wait for a coordinator publication.
		::RenderGraph::Frame::LatestSlot<AheadContext, ::RenderGraph::Frame::WholeValue> resourcesAheadSlot;
		AheadContext resourcesAhead;                            // the builder's
		std::vector<std::shared_ptr<MainPayload>> payloadPool;  // the snapshot builder's
		/** @brief The coordinator's hand-off to the snapshot builder. */
		struct SnapshotWork
		{
			HeldPublication<"the snapshot builder's work"> publication;
			AheadContext context;
			std::uint32_t frame = 0;
			std::uint64_t world = 0;  // Holders::WorldStamp at the start of the pass that made the publication
		};
		/** @brief A complete scene snapshot handed from the builder to the frame. */
		struct SceneSnapshot
		{
			std::uint64_t serial = 0;
			HeldPublication<"scene snapshot"> publication;
			friend ::Snapshot::VersionHolds::Record* HoldsOf(const SceneSnapshot& a_snapshot) { return a_snapshot.publication ? HoldsOf(*a_snapshot.publication) : nullptr; }
			HeldDraws<"scene snapshot (draws)"> draws;
			// Null without draws or when a version's build failed. The snapshot then draws nothing.
			std::shared_ptr<const ScenePayload> payload;
			org::async::RevisionAssembler::Lease revision;
			std::shared_ptr<const EmptyRecordings> emptyRecordings;
			// Both main payloads were built for the main resources. Otherwise its frames have no claims.
			bool drawsComplete = false;
			std::uint64_t mainGeneration = 0;
			// The build each segment's recordings are of: its staged one if any when the inputs were posted, else its attached one.
			std::array<std::uint64_t, static_cast<std::size_t>(RenderGraphRuntime::Segment::Count)> epochBuilds{};
			// What its graphs are built from. Becomes the attached build state at the adoption.
			std::shared_ptr<const Draws::BuildState> build;
			// The frame versions its recordings named (FragmentVersions::serial). The frame revision adopts it alone only while the frame runs
			// those, and with the revision of that serial while it is in preparation.
			std::uint64_t frameVersions = RenderGraph::Frame::Revision::kAnyFrameVersions;
			// Null in the GPU pipeline or when they failed.
			std::shared_ptr<const Direct::ViewBatchSet> viewBatches;
			::Snapshot::Holders::Live<SceneSnapshot> live;  // DCLF.SceneSnapshots
		};
		/** @brief One snapshot build's times. */
		struct SnapshotTiming
		{
			double aheadMs = 0.0, shapesMs = 0.0, recordingsMs = 0.0;
			bool ahead = false;
		};
		// For recordings that named frame versions the builder no longer knows. The frame revision never adopts such a snapshot.
		static constexpr std::uint64_t kUnknownFrameVersions = UINT64_MAX - 1;
		::RenderGraph::Frame::LatestSlot<SnapshotWork, ::RenderGraph::Frame::WholeValue> snapshotWorkSlot;  // the coordinator -> the builder
		// Publication pacing: the coordinator waits for the builder.
		std::atomic<std::uint64_t> snapshotWorkTaken{ 0 };
		// Set when the coordinator held changes back for the builder, which then wakes a scene pass as it takes the last publication. Both
		// sides use seq_cst, so one always sees the other.
		std::atomic<bool> publicationDeferred{ false };
		/** @brief Builder. Publications up to a_sequence were taken. */
		void NoteWorkTaken(std::uint64_t a_sequence);
		// The newest snapshot a Begin took.
		std::atomic<std::uint64_t> snapshotTaken{ 0 };
		std::atomic<std::uint32_t> scenePassDoneFrame{ 0 };  // the last finished scene pass's frame
		// Set when the builder waits on the gate, so a Begin that takes a snapshot wakes it only then. Both sides use seq_cst, so one always
		// sees the other and no wake is missed.
		std::atomic<bool> publicationGated{ false };
		// Written by the builder for DescribeBuilderWait.
		std::atomic<const char*> builderWaitsFor{ "its first pass" };
		std::atomic<std::uint64_t> snapshotPosted{ 0 };
		/** @brief Closed until a Begin took the last snapshot, so the builder is never more than one ahead. A held publication starts no build
		 * meanwhile. */
		bool PublicationGateClosed() const { return snapshotTaken.load(std::memory_order_seq_cst) < snapshotBuilder.serial; }
		::Snapshot::VersionHolds::Held<SceneSnapshot, "the adopted snapshot"> adoptedSnapshot;
		// Also held by the snapshot, so the builder releases it.
		std::shared_ptr<const ScenePayload> installedPayload;
		PayloadVersions framePayload;
		bool framePayloadMade = false;
		/** @brief The frame's payload, or null before frame start made it. A covered epoch always has one. */
		const PayloadVersions* InstalledPayload() const { return framePayloadMade ? &framePayload : nullptr; }
		const ScenePayload* InstalledScenePayload() const { return installedPayload.get(); }
		/** @brief The adopted snapshot's view batches, or null. */
		const std::shared_ptr<const Direct::ViewBatchSet>& InstalledViewBatches() const
		{
			static const std::shared_ptr<const Direct::ViewBatchSet> kNone;
			return adoptedSnapshot ? adoptedSnapshot->viewBatches : kNone;
		}
		// The newest snapshot found was stale, so there are no claims until a current one arrives.
		bool snapshotStale = false;
		// Render thread. Whether this Begin took a scene (snapshotFramesKept counts the others).
		bool sceneTakenThisBegin = false;
		// Scenes not adopted since the last report, by FragmentDrop, and in the session for the log's rate limit.
		std::array<std::uint64_t, 4> scenesDropped{};
		std::uint64_t scenesDroppedLogged = 0;
		// Scenes dropped for their builds since the last new build state (restageInputSerial).
		::RenderGraph::Frame::StarvationWatch restageWatch{ "DCLF's staged builds" };
		std::uint64_t restageInputSerial = 0;
		// Adopted scenes that bind a version the frame does not read, in the session (CheckSceneVersions).
		std::uint64_t staleSceneVersions = 0;
		// Render thread. Whether the adopted scene is such a one, so it covers nothing. Checked when an adoption could change it.
		bool sceneVersionsStale = false;
		std::uint64_t versionsCheckedRevision = ~0ull;
		std::uint64_t versionsCheckedScene = ~0ull;  // the scene checked last
		// See IndirectDraws::SceneRecordedFrames.
		std::atomic<std::uint64_t> sceneRecordedFrames{ 0 };
		std::uint64_t stagedAdoptions = 0;
		// Commits and latch writes take every versioned buffer's address, SRV index and capacity from this.
		const NamedVersions* adoptedSet = nullptr;
		/** @brief The adopted set, or an empty one. */
		const NamedVersions& Adopted() const
		{
			static const NamedVersions kNone;
			return adoptedSet ? *adoptedSet : kNone;
		}
		// Replaced snapshots go back to the builder, so the render thread releases nothing of them.
		Retired<SceneSnapshot> retiredSnapshots;
		// LeaveWorld's asks, and those applied.
		std::atomic<std::uint64_t> builderLeavesAsked{ 0 };
		std::uint64_t builderLeavesApplied = 0;  // the builder's
		bool sourceKeepsLeft = false;            // the builder's: the payload sources still hold the left world's draws
		/** @brief The builder's state. One pass at a time on the pool. */
		struct SnapshotBuilder
		{
			enum class Stage : std::uint8_t
			{
				Idle,  // remade when the frame's inputs move
				Make,
				Waiting,  // none sealed because a growth or build is pending
				// Sealed and draws built. Waits for recordings and GPU-ready versions, then for the publication gate.
				Recordings,
			};
			Stage stage = Stage::Idle;
			std::unique_ptr<SnapshotWork> work;
			// Work taken while the gate is closed. The coordinator is not told, so it publishes no more meanwhile.
			std::unique_ptr<SnapshotWork> held;
			HeldDraws<"the snapshot builder's draws"> draws;
			// Published once per draws.
			std::shared_ptr<const ScenePayload> payload;
			// The source whose versions are in flight. When it fails, the snapshot is posted without a payload and the next make rebuilds it.
			std::shared_ptr<const PayloadSource> payloadSource;
			bool payloadFailed = false;
			// Made once the payload is published, and posted once their sequences are GPU ready.
			std::shared_ptr<Draws::ViewBatchBuilder> viewBatches;
			std::uint64_t drawsSerial = 0;     // the sealed set the draws embed addresses from, 0 for none
			std::uint64_t sealedSequence = 0;  // the assembler's, of the revision sealed for work
			std::uint64_t serial = 0, lastPublication = 0;
			std::uint64_t stamp = 0;  // the work's world, which the posted scene carries
			std::chrono::steady_clock::time_point sealedAt{};
			SnapshotTiming timing;
			// Report counters.
			std::uint64_t publicationsWaited = 0;
			bool publicationWaited = false;  // publicationsWaited counted this publication
			std::uint64_t passes = 0, idlePasses = 0, passedThrough = 0;
			std::uint64_t buildsStarted = 0, buildsDiscarded = 0, heldPasses = 0, stagesInline = 0, stagesPooled = 0;
			std::uint64_t contextsReplaced = 0;
			// With full statistics: since when the gate holds a publication back, and how long it held earlier ones, in ms.
			std::optional<std::chrono::steady_clock::time_point> heldSince;
			std::vector<double> heldMs;
			bool drawsPosted = false;  // in a snapshot (buildsDiscarded counts the others)
			bool fresh = false;        // work taken and not yet made: PassThrough is tried once for it
			// A make took the frame's inputs but posted no snapshot of them yet. The last posted one is of older inputs, so nothing passes
			// through to it.
			bool inputsUnposted = false;
			/** @brief What a posted snapshot says of the RevisionInputs its revision was sealed from. */
			struct SealedInputs
			{
				std::uint64_t mainGeneration = 0;
				std::array<std::uint64_t, static_cast<std::size_t>(RenderGraphRuntime::Segment::Count)> epochBuilds{};
				std::shared_ptr<const Draws::BuildState> build;
			} sealedInputs;
			/**
			 * @brief The last snapshot posted with a revision and complete draws, and what it was built from. A publication with the same inputs
			 * posts it again with its own deltas.
			 */
			struct Posted
			{
				HeldPublication<"the last posted snapshot"> publication;
				HeldDraws<"the last posted snapshot (draws)"> draws;
				std::shared_ptr<const ScenePayload> payload;
				std::shared_ptr<const Direct::ViewBatchSet> viewBatches;
				org::async::RevisionAssembler::Lease revision;
				std::uint64_t drawsSerial = 0;
				bool valid = false, shadow = false;
				std::array<bool, 2> build{};
				const void* target = nullptr;
				const void* shadowTarget = nullptr;
				std::array<std::uint32_t, 2> vsMask{}, psMask{};
			} posted;
		} snapshotBuilder;
		/** @brief What the last make that sealed a revision read. A make with the same key keeps that revision. */
		struct RevisionReuse
		{
			struct Key
			{
				// The tables are compared by value: the coordinator pools them, so the same object can come back with other rows. The catalog
				// is weak, so a freed one is never taken for a new one at the same address.
				std::uint64_t tables = 0;
				std::weak_ptr<const PipelineCatalog> catalog;
				std::uint32_t tablesGeneration = 0;
				RevisionRequest request;
				std::uint64_t inputs = 0;      // RevisionInputs::generation
				ToggleSet toggles{};           // the publication's
				std::uint64_t lookups = 0;     // RevisionMake::lookupsWitness
				std::uint64_t shadowRows = 0;  // ShadowRowsWitness
				std::uint64_t volatiles = 0;   // other inputs, such as the event lists' asks
			} key;
			bool valid = false;      // key is the last sealed revision's, which has not failed since
			bool reusedNow = false;  // this make kept the last revision
			std::uint64_t kept = 0, ran = 0;
			// Report counters: makes that kept the revision, those that ran, and which part of the key had moved.
			enum Moved : std::size_t
			{
				kMovedTables,
				kMovedCatalog,
				kMovedGeneration,
				kMovedRequest,
				kMovedInputs,
				kMovedLookups,
				kMovedShadowRows,
				kMovedVolatiles,
				kMovedShrink,  // a shrink due or settled (SceneBufferSet::ShrinkPending, MainLayoutWindows::Due)
				kMovedParts
			};
			static constexpr std::array<const char*, kMovedParts> kMovedNames{ "tables", "catalog", "tables generation", "request", "inputs", "lookups", "shadow rows",
				"volatiles", "shrink" };
			std::uint64_t ranUnkept = 0;
			std::array<std::uint64_t, kMovedParts> movedBy{};
			/** @brief Counts a make that ran the pass. a_moved has a bit per Moved. */
			void NoteRan(std::uint32_t a_moved)
			{
				++ran;
				if (!valid) {
					++ranUnkept;
					return;
				}
				for (std::size_t part = 0; part < movedBy.size(); ++part)
					movedBy[part] += (a_moved >> part) & 1u;
			}
		} revisionReuse;
		std::atomic<bool> snapshotInputsMoved{ false };  // the frame posted revision inputs since the builder's last make
		/** @brief The newest work, once a build may start from it. Otherwise null, with the work held and the gate's opening armed to wake the builder. */
		std::unique_ptr<SnapshotWork> WorkToBuild();
		/**
		 * @brief Whether the held work was published outside the current world. Between two worlds no frame adopts a publication, and its deltas
		 * are dropped, such as the LOD covers of the cells that load. Untaken, it makes the coordinator keep its changes, which it publishes at
		 * the next world's first game half. That publication replaces this one.
		 */
		bool HeldBetweenWorlds() const;
		std::atomic<bool> producerReportWanted{ false };
		::RenderGraph::Frame::LatestSlot<std::string, ::RenderGraph::Frame::WholeValue> producerReportSlot;  // for the frame's report
		std::string producerReport;                                                                          // the frame's
	};
}
