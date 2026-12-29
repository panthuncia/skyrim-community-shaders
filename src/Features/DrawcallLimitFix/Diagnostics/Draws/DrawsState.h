#pragma once

// DrawsState: the draw observers' state between hook points. Render thread unless noted.

#include "ColourCopies.h"
#include "DrawsView.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Observe/ParityCounter.h"
#include "SceneRenderer/Observe/ReportSchedule.h"
#include "SceneRenderer/Render/Internal.h"

namespace DCLF::Diagnostics
{
	/** @brief A geometry's name for the log, "?" without one. */
	inline const char* GeometryName(const RE::BSGeometry* a_geometry) { return a_geometry ? a_geometry->name.c_str() : "?"; }

	struct DrawsState
	{
		static DrawsState& Get()
		{
			static DrawsState state;
			return state;
		}

		// Plain bucket parity. The epoch being checked, until its copy is read.
		struct PlainBucketReadback
		{
			ColourCopies::Ticket ticket;
			std::shared_ptr<const PlainBucketPlan> plan;
			// Per object, the set indices of the payload inputs naming it. Each of its draws must be in the bucket of one of these.
			ankerl::unordered_dense::map<std::uint32_t, std::vector<std::uint32_t>> setsOf;
			std::uint32_t armedEpoch = 0;  // plainBucketEpochs when armed
		};
		std::optional<PlainBucketReadback> plainBuckets;
		std::optional<ColourCopies::Ticket> plainBucketTicket;  // the committed epoch's copy
		std::uint32_t plainBucketEpochs = 0;

		// The colour commit's last culling latch (sun test), and the depth commit's last terrain near test.
		BuildDrawsLatch sunUpload{};
		std::array<float, 4> terrainNearUpload{};

		// Set parity. One snapshot per frame in flight, compared once its copy is read.
		struct SetParityFrame
		{
			std::optional<ColourCopies::Ticket> ticket;  // the copy still out
			// The GPU's visibility words, by object. Empty when the CPU drew the frame, or when its copy was lost.
			std::vector<std::uint32_t> words;
			std::uint32_t frame = 0;                            // the scene step, which the GPU's words carry
			std::uint64_t render = 0;                           // the render's ordinal: steps skip the numbers game halves take, so only this tells consecutive renders
			std::vector<std::uint8_t> depthState, colourState;  // MainBody::objectState of the two builds
			// Per object. Bit 0 in the main set, bit 1 bound, bit 2 alpha tested, bit 3 kObjectMember disagrees with the set,
			// bit 4 a deferred range's object, which only the colour segment culls.
			std::vector<std::uint8_t> flags;
			std::vector<const RE::BSGeometry*> geometry;
			// Keeps every named geometry alive until the readback.
			HeldTables<"draw check readback"> tables;
			// Frustum stamps, and per member whether its live bound is inside the depth frustum. Culling must not reject one inside.
			std::vector<std::uint32_t> frustumWords;
			// The queries the GPU's cull answered, by object (PortalQueries.hlsli): the bound, program and flags it really used.
			std::vector<std::uint32_t> queries;
			std::array<float, 16> cullViewProj{};
			// The draws were built from an older scene than the frame's, whose claims say nothing of them.
			bool otherTables = false;
			std::vector<std::uint8_t> inView;
			std::vector<std::array<float, 4>> bound;
			// The walk's portal program words. A rejection in view is judged again on the CPU against them.
			std::vector<std::uint32_t> programWords;
			// Per object, its phases in the frame's claims. The main claim must equal the set.
			std::vector<std::uint8_t> claims;
		};
		std::deque<SetParityFrame> setParityFrames;
		std::optional<ColourCopies::Ticket> setParityTicket;  // the committed epoch's copy
		struct SetParityCounts
		{
			std::uint32_t frames = 0, framesWithDamage = 0, skipped = 0;
			std::uint32_t depthOnly = 0, colourOnly = 0, colourUnpublished = 0, memberUndrawn = 0, memberCulled = 0;
			std::uint32_t colourDrawnTotal = 0, depthDrawnTotal = 0;
			std::uint64_t judged = 0;  // objects with a GPU verdict of their frame
			std::uint32_t alphaDepthOnly = 0, alphaColourOnly = 0, alphaMemberUndrawn = 0;
			// Double draws outside the set, and records whose kObjectMember disagrees with the set.
			std::uint32_t outsideDrawn = 0, recordDisagrees = 0;
			std::uint32_t samples = 0;
			// Resident objects culled for 1-8 frames and then drawn again. Counted, not flagged, since occlusion uses this frame's depth.
			std::uint32_t gaps = 0, gapsRetest = 0, gapsRejected = 0, gapsTree = 0, gapSamples = 0;
			std::array<std::uint32_t, 3> gapsByLength{};
			std::array<std::uint32_t, 7> gapsByClass{};
			std::uint32_t gapsInView = 0, gapsNew = 0, gapsAfterOutside = 0, gapsBeforeOutside = 0;
			// Members rejected with their live bound in view, by frustum and by fade, and how many were skinned.
			std::uint32_t rejectedInView = 0, fadeHiddenInView = 0, skinnedInView = 0, inViewSamples = 0, fadeSamples = 0;
			// The frustum's in-view rejections judged again on the CPU with the GPU's queries and this frame's program words.
			// Each is culled there too, in view there and flagged, of an object with no place yet, or unjudged.
			std::uint32_t programCulled = 0, programInView = 0, notPlaced = 0, programUnjudged = 0;
			// Members whose row had a place and is empty again.
			std::uint32_t lostPlace = 0, lostPlaceSamples = 0;
			std::uint32_t otherTables = 0;  // frames with SetParityFrame::otherTables
			// Main claims outside the set are drawn by nobody. Unclaimed members are drawn twice.
			std::uint32_t claimedOutside = 0, unclaimedMembers = 0, claimSamples = 0;
		} setParity;
		// Gap detector per geometry. State 0 is not resident, 1 drawn, 2 in the set and GPU-culled.
		struct GapHistory
		{
			std::uint64_t render = 0, first = 0;  // SetParityFrame::render
			std::uint8_t last = 0;
			// The current culled run. drawnBy: 1 outside the set, 2 DCLF.
			std::uint8_t run = 0, runClass = 0, runVerdict = 0, runInView = 0, drawnBy = 0, runDrawnBy = 0;
			bool placed = false;  // its row had a place since it became resident
		};
		ankerl::unordered_dense::map<const RE::BSGeometry*, GapHistory> gapHistory;

		// Resident slots whose shading row no producer sampled (written 0) at two checks running.
		struct FrameValuesParity
		{
			std::uint64_t shadingChecks = 0, shadingUnsampled = 0;
			std::string shadingFirst;
		} frameValues;
		// The resident slots unsampled at the last check (kept across the report's reset of frameValues).
		std::vector<std::uint8_t> shadingUnsampledBefore;

		// Kept store checks, each run on its store's thread.
		struct Kept
		{
			ParityCounter objects, geometry, drawBound, shadow;
			// Inputs the kept shadow build lacks, by reason, with the first of each.
			std::map<std::string, std::uint64_t> shadowMissingBy;
			std::map<std::string, std::string> shadowMissingFirst;
			// Extras rows as built, for the newest version and its predecessor.
			ankerl::unordered_dense::map<std::uint64_t, std::vector<float>> extrasMirrors;
			ParityCounter extras;
			// Differing rows in blocks no live object owns. They are never read, so not compared.
			std::uint64_t extrasFreedRows = 0;
		} kept;
		// The lease check's work since the last report. Its threads are the snapshot builder's and the render thread.
		struct Leases
		{
			std::atomic<std::uint64_t> posts{ 0 }, geometryRows{ 0 }, meshRows{ 0 };
		} leases;
		// Main commit log state, kept by CommitLog.cpp.
		std::uint32_t fadeInputsVaried = 0;
		bool cullingSetupLogged = false;
		std::array<std::uint32_t, 2> epochLines{};  // colour, Z-prepass
		// The last Z-prepass's frame and depth range, which the same frame's colour epoch must match.
		std::uint64_t zFrame = ~0ull;
		std::array<float, 2> zDepthRange{};
		std::uint32_t depthRangeDiffers = 0;
	};
}
