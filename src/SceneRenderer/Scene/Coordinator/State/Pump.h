#pragma once

#include "SceneRenderer/Scene/Model/Publication.h"
#include "SceneRenderer/Scene/SceneWake.h"
#include "Snapshot/Holders.h"

#include <optional>
#include <tuple>

// The pass mode, the publication key and its pacing, and what a pass holds for the frame.

namespace SceneRenderer::Scene
{
	struct CoordinatorPump
	{
		std::atomic<bool> passesFull{ false };
		std::uint64_t unpublishedNs = 0;
		std::uint32_t unpublishedFrame = 0;
		using PublishKey = SceneRenderer::PublishKey;
		std::optional<PublishKey> publishedKey;  // empty before the first
		std::uint64_t publishedWorld = 0;        // the last publication's world stamp
		bool publishForced = false;              // a coordinator input wants one
		// Of the last publication, and the layout it was copied at.
		std::shared_ptr<const SceneCoverage::Tracked> publishedTracked;
		std::uint64_t publishedTrackedLayout = 0;
		// Between two worlds no pass publishes. Unless it is the frame's own pass or the first, a pass publishes only once the snapshot builder
		// took the last publication. Otherwise its changes ride the next one.
		std::uint32_t passSources = 0;  // SceneWake bits of the running pass
		bool passTookFrameInputs = false;
		bool passDeferred = false;
		std::uint32_t passesDeferred = 0;  // since the last publication
		enum class PublishReason : std::uint8_t
		{
			First,
			Frame,  // the frame's own pass
			Taken,  // the builder took the last publication
			Count
		};
		struct PaceStats
		{
			std::uint64_t passes = 0, published = 0, deferred = 0, folded = 0;  // deferred passes, and of them those folded into the next
			std::array<std::uint64_t, static_cast<std::size_t>(PublishReason::Count)> byReason{};
			std::array<std::uint64_t, 5> neededBy{};
			std::array<std::uint64_t, PublishKey::kNames.size()> keyMoved{};
			std::array<std::uint64_t, 10> deltaPending{};
			std::array<std::uint64_t, std::tuple_size_v<Lookups::Key>> lookupsMoved{};
			std::uint32_t frames = 0, lastFrame = ~0u, passesThisFrame = 0, maxPasses = 0, publishedThisFrame = 0, maxPublished = 0;
			std::uint64_t claimsReplayed = 0, claimsKeys = 0, claimsWhole = 0, claimsShared = 0;
			double restMs = 0.0;  // PublishTables' whole-copied rest
			std::uint64_t replayLogEntries = 0, replayMaterialEntries = 0, replaySlots = 0, replayMaterials = 0, replayColumns = 0, replaySkipped = 0, replayRuns = 0,
						  replayPooled = 0, replayNearer = 0;
			double replayMs = 0.0;
			std::uint64_t waitingCompacted = 0, waitingKept = 0;
		} paceStats;
		std::uint32_t paceWindow = ~0u;
		struct PumpStats
		{
			std::vector<double> passMs;
			std::vector<std::uint32_t> passEvents;     // tracker events and queue entries
			std::vector<double> publishMs;             // from the oldest unpublished event
			std::vector<std::uint32_t> publishFrames;  // the same in frames
			std::uint64_t passes = 0, eventsOnly = 0, loading = 0, unchanged = 0, published = 0;
			std::array<std::uint64_t, static_cast<std::size_t>(SceneWake::Count) + 1> bySource{}, unchangedBySource{};
			std::uint64_t perFrameWalks = 0, eventWalks = 0;
			double fullMs = 0.0, fullMaxMs = 0.0;  // passes not of events alone
			std::uint32_t firstFrame = 0, lastFrame = 0, framesWithPass = 0, passesThisFrame = 0, maxPassesInFrame = 0;
			bool any = false;
		} pumpStats;
	};
}
