#pragma once

#include "SceneRenderer/Scene/Model/Publication.h"
#include "SceneRenderer/Scene/SceneWake.h"
#include "Snapshot/Holders.h"

#include <optional>
#include <tuple>

// The scene pump: the pass mode, the publication key and its pacing, and what a pass holds for the frame.
// A private base of Scene::Coordinator. Its functions are declared in Coordinator.h.

namespace SceneRenderer::Scene
{
	struct CoordinatorPump
	{
		/** @brief Set at install and by the game half. Unchanged passes publish nothing. */
		std::atomic<bool> passesFull{ false };
		std::uint64_t unpublishedNs = 0;
		std::uint32_t unpublishedFrame = 0;
		using PublishKey = SceneRenderer::PublishKey;
		std::optional<PublishKey> publishedKey;  // the last publication's, empty before the first
		bool publishForced = false;              // an input TakeCoordinatorInputs took publishes
		// The last publication's tracked geometries (SceneCoverage), and the layout they were copied at.
		std::shared_ptr<const SceneCoverage::Tracked> publishedTracked;
		std::uint64_t publishedTrackedLayout = 0;
		// A pass publishes only once the snapshot builder took the last publication, unless it is the frame's own pass or the first.
		// Otherwise it defers and its changes ride the next one.
		std::uint32_t passSources = 0;     // the SceneWake bits the running pass took
		bool passTookFrameInputs = false;  // the running pass took new frame inputs (TakeFrameInputs)
		bool passDeferred = false;         // the running pass needed a publication and deferred it
		struct PumpStats
		{
			std::vector<double> passMs;                // each pass's whole time
			std::vector<std::uint32_t> passEvents;     // tracker events and queue entries drained
			std::vector<double> publishMs;             // oldest unpublished event to its publication
			std::vector<std::uint32_t> publishFrames;  // the same in frames
			std::uint64_t passes = 0, eventsOnly = 0, loading = 0, unchanged = 0, published = 0;
			std::array<std::uint64_t, static_cast<std::size_t>(SceneWake::Count) + 1> bySource{}, unchangedBySource{};
			std::uint64_t perFrameWalks = 0, eventWalks = 0;
			double fullMs = 0.0, fullMaxMs = 0.0;  // whole passes (not events alone)
			std::uint32_t firstFrame = 0, lastFrame = 0, framesWithPass = 0, passesThisFrame = 0, maxPassesInFrame = 0;
			bool any = false;
		} pumpStats;
	};
}
