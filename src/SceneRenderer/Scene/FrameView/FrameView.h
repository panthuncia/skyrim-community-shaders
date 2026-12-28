#pragma once

// The frame's view of the scene: the publication it installed, the publication log up to it, the frame's captures
// and the requests it serves for the coordinator. The game half installs and serves, the render half reads what its ticket
// carried, and the frame's builds read the installed publication.
// It reaches the coordinator only through Scene::Channels.

#include <array>
#include <atomic>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include <Render/Runtime/PushStack.h>

#include "SceneRenderer/Api/CoordinatorComponents.h"
#include "SceneRenderer/Scene/Channels.h"
#include "SceneRenderer/Scene/Model/FrameTables.h"

namespace Snapshot
{
	struct FrameSnapshot;
}

namespace SceneRenderer
{
	struct FrameGlobals;
	struct EntrySpace;
	struct PipelineCatalog;

	/** @brief A load hold can start inside a frame, before its first clear, and then DCLF's epochs are not submitted. Render thread. */
	bool EpochsRun();
}

namespace DCLF
{
	namespace Diagnostics
	{
		struct SceneView;
	}
}

namespace SceneRenderer::Scene
{
	class FrameView
	{
		friend struct DCLF::Diagnostics::SceneView;

	public:
		using Tables = SceneTables;
		static FrameView& Get();
		/** @brief Start-up: the frame view's rows in the holder table (Snapshot/Holders.h). */
		static bool RegisterHolders();
		/**
		 * @brief DCLF's scene step: moves once per world render, only while DCLF runs (at the game half's BeginFrame, or at a render's
		 * StepRender), and at an update the cadence renders nothing for. Not the CS frame (RenderGraph::FrameClock). Every step comes
		 * from one counter, so steps are unique and grow on each side. Inside the game half (SetGameHalf, on its thread) it is
		 * the game half's step, and on the game thread while the render thread runs (GameSide); anywhere else the render's.
		 */
		std::uint32_t SceneStep() const { return GameSide() ? gameStep : renderStep; }
		/**
		 * @brief Render half: the render's scene step. A ticket's first render keeps the ticket's step when no step was taken since
		 * (always on one thread); otherwise, and for a repeated render, it takes the next.
		 */
		void StepRender(std::uint32_t a_ticketStep, bool a_first);
		/**
		 * @brief Renders since the start, one per StepRender. Written by the render owner; other threads read the newest value. Buffers
		 * that alternate per render pick their slot from it, since scene steps skip the numbers game halves take.
		 */
		std::uint64_t RenderSerial() const { return renderSerial.load(std::memory_order_acquire); }
		/**
		 * @brief The newest scene step whose frame inputs were posted to the scene pump (PostFrameInputs). Only a game frame posts them,
		 * so this stands still while the render repeats a frame, as when the game is paused. Any thread.
		 */
		std::uint32_t PostedStep() const { return postedStep.load(std::memory_order_acquire); }
		/**
		* @brief At a CS Begin, before DCLF's BeginFrame of that frame: the next step the counter gives. On one thread it is the step
		* the beginning frame runs.
		*/
		std::uint32_t NextSceneStep() const { return stepCounter.load(std::memory_order_acquire) + 1; }
		/** @brief The game half on this thread, from FrameDriver::GameHalfStart to GameHalfEnd (no scope spans them). */
		static void SetGameHalf(bool a_in) { t_gameHalf = a_in; }
		/** @brief Whether this thread is inside the game half. */
		static bool InGameHalf() { return t_gameHalf; }
		/**
		 * @brief Whether the caller reads the game half's state: inside the game half, or on the game thread while the render
		 * thread runs. Main::Update's DCLF hooks (EntryOwnership::AtUpdateEntry, the tree list loop) run on the game thread outside the
		 * game half, and the render side's frame is the render thread's to replace.
		 */
		static bool GameSide();
		/**
		 * @brief What the frame start installed, as the render side reads it: the publication and its tables, lookups, catalog,
		 * entry candidates and claims. The game half installs into FrameView's own members; its frame start ends with
		 * a copy for its ticket (TakeInstalledFrame), which the render half adopts (AdoptInstalledFrame). The accessors below read the
		 * game half's members inside the game half, the adopted frame anywhere else, and the members while none is adopted (frames on one
		 * thread).
		 */
		struct InstalledFrame
		{
			HeldPublication<"installed frame"> publication;
			HeldTables<"installed frame (tables)"> tables;
			std::shared_ptr<const Lookups> lookups;
			std::shared_ptr<const PipelineCatalog> catalog;
			std::uint32_t tablesGeneration = 0;
			std::shared_ptr<const EntrySpace> entryCandidates;
			std::shared_ptr<const SetSnapshot> claims;
			ToggleSet toggles{};      // the installed publication's toggles (Toggles::Frame on the render side)
			bool notDrawing = true;   // NotDrawingYet as the game half left it
			std::uint64_t stops = 0;  // the render side's stops the game half had applied (StopDrawing)
		};
		friend ::Snapshot::VersionHolds::Record* HoldsOf(const InstalledFrame& a_frame) { return a_frame.publication ? HoldsOf(*a_frame.publication) : nullptr; }
		template <::Snapshot::VersionHolds::SiteName Site>
		using HeldInstalledFrame = ::Snapshot::VersionHolds::Held<InstalledFrame, Site>;
		/** @brief Game half, at its frame start's end: the copy its ticket carries. */
		std::shared_ptr<const InstalledFrame> TakeInstalledFrame();
		/** @brief Render half, frame start: the ticket's installed frame. Null (a frame on one thread) keeps reading the members. */
		void AdoptInstalledFrame(std::shared_ptr<const InstalledFrame> a_frame);
		/** @brief 0 before the first publication. A reader that keeps data checks it against EngineReleases::Alive. */
		std::uint64_t InstalledSequence() const;
		/** @brief For a reader whose slot indices must outlive the frame. */
		std::shared_ptr<const RetirementNode> InstalledRetirement() const;

		/**
		 * @brief The four textures a ProjectedUV draw binds, at pixel slots 3, 8, 10 and 11. Engine globals that only the
		 * ReloadProjectedUVTextures console command changes.
		 */
		struct ProjectedTextures
		{
			static constexpr std::array<std::uint32_t, 4> kSlots{ 3, 8, 10, 11 };
			static constexpr std::int32_t kNoise = 3;  // kSlots' index of the noise texture
			std::array<ID3D11ShaderResourceView*, 4> views{};
			bool valid = false;

			/** @brief The textures the graphics state holds, not valid while one is missing. Reads the engine. */
			static ProjectedTextures Of(const RE::BSGraphics::State* a_state);
		};
		/** @brief Latched by each commit into its frame blocks. */
		struct FrameCapture
		{
			// Read by DCLF_BINDLESS draws from PS b13. A change here alone versions no pipeline.
			std::array<float, 24> lighting{};
			// Read by the DCLF_BINDLESS vertex stage from VS b13.
			std::array<float, 12> fog{};
		};
		struct PublicationStats
		{
			std::uint64_t installed = 0, kept = 0, skipped = 0;
		};
		/**
		 * @brief On the first sighting of a load screen, withdraws the set and raises Channels::loadingSeen. a_loading is the frame's
		 * value: the game half's capture, or LoadingScreenInFrame at Present. Returns a_loading.
		 */
		bool NoteLoadingScreen(bool a_loading);
		/** @brief Game thread, in the game half, not during a load. */
		void ServeFrameRequests();
		/**
		 * @brief NiSwitchNode::OnVisible's catch-up (AE 70590), run outside the cull. True when it ran.
		 * Game thread only, since engine code writes the subtree's transforms.
		 */
		static bool CatchUpSwitch(RE::NiSwitchNode& a_switch);
		/** @brief Game thread, in the game half. The coordinator's listed switches, each caught up unless its selection is current. */
		void CatchUpSwitches(const Scene::SwitchCatchUp& a_request);
		/** @brief The switches are keys, never dereferenced. True when the caller must reread every switch. */
		bool TakeSwitchChanges(std::vector<const RE::NiAVObject*>& a_out);
		/**
		 * @brief Nothing may walk the scene graph while a load screen is up. The loading menu a load's hold keeps open does not count,
		 * because the load is done and the world's frames under it build the tables.
		 */
		static bool IsLoadingScreenUp();
		/**
		 * @brief The loading menu is open, held by a load's hold or not. Any thread: it reads Util::MenuState's flag, which the menu's
		 * open and close events write, never the UI's menu map, whose entries the UI's message processing replaces.
		 */
		static bool LoadingMenuOpen();
		/** @brief The loading menu is open in a_frame, held by a load's hold or not. */
		static bool LoadingMenuIn(const Snapshot::FrameSnapshot* a_frame);
		/**
		 * @brief Render side: IsLoadingScreenUp as the frame sees it: from the adopted snapshot's menus (captured by the game
		 * side, its own for a loading screen's frame).
		 */
		static bool LoadingScreenInFrame();
		/** @brief LoadingScreenInFrame for a_frame, the snapshot of the half that asks. */
		static bool LoadingScreenIn(const Snapshot::FrameSnapshot* a_frame);
		/**
		 * @brief LoadingScreenIn, or a load's hold keeps the world off the screen. Run-comparable frame counters must not advance then.
		 * a_frame is the snapshot of the half that asks: the render side passes Snapshot::Current(), the game half Snapshot::Building().
		 */
		static bool LoadShownIn(const Snapshot::FrameSnapshot* a_frame);
		/** @brief LoadShownIn from the live UI: game side only (a capture). */
		static bool LoadShownNow();
		/**
		 * @brief Render thread. Evaluates the ticket's frame globals.
		 */
		void RefreshFrameConstants();
		/** @brief Never the coordinator's tables. Empty before the first publication. */
		const Tables& GetTables() const { return View(); }
		/** @brief Render thread, frame start, before any build. */
		void SyncFrameTables()
		{
			const Tables& view = View();
			frameTables.SyncPipelines(view.pipelines, view.pipelineBindingVersion, GetTablesGeneration(), view.pipelinesStamp);
		}
		/** @brief Render thread, EarlyPrepass. Does no scene work, the next scene pass takes the inputs. */
		void PostAccumulateInputs();
		/** @brief Render thread, Prepass. Posted latest-wins. */
		void PostPipelineFrame(const GeometryPort::PipelineFrame& a_frame);
		/** @brief The first installation applies the claims whole, since none is held before it. */
		void InstallClaims();
		/** @brief Any thread. Null during a load or before the first installation. Immutable and swapped whole. */
		std::shared_ptr<const SetSnapshot> FrameClaims() const { return RenderSide() ? renderClaims.Load() : frameClaims.Load(); }
		bool HasInstalled() const { return RenderSide() ? renderFrame->publication != nullptr : installed != nullptr; }
		const ScenePublication* InstalledPublication() const { return RenderSide() ? renderFrame->publication.get() : installed.get(); }
		/**
		 * @brief Render thread. The world map hides the world this frame: every view skips the objects marked kObjectMapHidden. When the
		 * map opens, that waits for a scene that was judged with the map open, since that one has the map's LOD. When it closes, the world
		 * shows at once.
		 */
		bool MapHidesWorld() const;
		/**
		 * @brief True before DCLF's first covered frame, and after an adoption stopped it (StopDrawing) until its next covered frame.
		 * Its epochs draw nothing then. While DCLF draws the claims stay: the adopted snapshot stays
		 * in use until a Begin adopts a newer current one. The render side reads its adopted frame's value; a stop it asked after
		 * that frame's game half counts at once.
		 */
		bool NotDrawingYet() const
		{
			if (RenderSide())
				return renderFrame->notDrawing || stopsAsked.load(std::memory_order_acquire) > renderFrame->stops;
			return !drawingStarted.load(std::memory_order_acquire) || stopped;
		}
		/** @brief Any thread. How many times the render side stopped DCLF (StopDrawing). */
		std::uint64_t StopsAsked() const { return stopsAsked.load(std::memory_order_acquire); }
		/** @brief Game half: the stops it applied, after its frame start's hand-over. */
		std::uint64_t StopsApplied() const { return stopsApplied; }
		/** @brief Any thread. Whether DCLF ever drew in the session. What its graphs are built for may not change after that. */
		bool EverDrew() const { return drawingStarted.load(std::memory_order_acquire); }
		/**
		 * @brief The render owner, inside a Begin's adoption point. A frame revision left DCLF's scene on old versions, so DCLF stops
		 * drawing. Every claim is withdrawn, as at a load, until the next covered frame installs them again whole. The render side's
		 * claims go at once. The claims state is the game half's: it applies the stop at its next frame start
		 * (HandOverAtFrameStart). A game half, or a side with no adopted frame, applies it here.
		 */
		void StopDrawing();
		/** @brief Game half, when the world ends (FrameDriver::LeaveWorld): returns the installed publication and drops what came with
		 * it. */
		void LeaveWorldGameSide();
		/**
		* @brief Main thread, at each update out of the world: lets go of the publication log's entries, which only a world frame's
		* handover reads. A pass after the world's end still appends them, and their plans name the world's geometries.
		*/
		void DropLeftWorldDeltas();
		/** @brief Render side, when the world ended: the installed frame goes through the frame lane. */
		void LeaveWorldRenderSide();
		/** @brief Game thread, in the game half. The deltas are by component, oldest first, cleared by ClearAdoptedDeltas. */
		const SetSnapshot* AdoptedClaims() const;
		std::span<const std::vector<std::shared_ptr<const void>>> AdoptedDeltas() const { return frameComponentDeltas; }
		void ClearAdoptedDeltas();
		PublicationStats TakePublicationStats() { return std::exchange(publicationStats, PublicationStats{}); }
		/** @brief Game thread, in the game half. Reads no coordinator state. Installs a_adopted when it is newer. */
		void HandOverAtFrameStart(std::shared_ptr<const void> a_adopted);
		const std::shared_ptr<const Tables>& AcceptedTables() const { return RenderSide() ? renderFrame->tables.Shared() : acceptedTables.Shared(); }
		const FrameCapture& GetFrameCapture() const { return frameCapture; }
		/** @brief 0 before the first. Moves on a slot table reset or InvalidateVerdicts. */
		std::uint32_t GetTablesGeneration() const { return RenderSide() ? renderFrame->tablesGeneration : frameTablesGeneration; }
		std::shared_ptr<const EntrySpace> GetEntryCandidates() const { return RenderSide() ? renderFrame->entryCandidates : frameEntryCandidates; }
		/** @brief Made by the scene lane and immutable. */
		const Lookups& GetLookups() const
		{
			const auto& lookups = RenderSide() ? renderFrame->lookups : frameLookups;
			return lookups ? *lookups : EmptyLookups();
		}
		static const Lookups& EmptyLookups()
		{
			static const Lookups empty;
			return empty;
		}
		bool IsMember(std::int32_t a_object) const
		{
			const auto& resident = View().residentSlot;
			return a_object >= 0 && static_cast<std::size_t>(a_object) < resident.size() && resident[a_object] != 0;
		}
		/**
		 * @brief Game thread, in the game half. The frame reads only its own state, immutable publications and the log.
		 * Everything else arrives as a message.
		 */
		void BeginFrame();
		/** @brief The set phases the frame's set has a_object in, 0 for none. */
		std::uint8_t SetPhasesOf(std::int32_t a_object) const
		{
			const auto& phases = View().setPhases;
			return a_object >= 0 && static_cast<std::size_t>(a_object) < phases.size() ? phases[a_object] : std::uint8_t{ 0 };
		}
		/** @brief An occlusion map DCLF draws leaves joining objects out, and nothing else draws them. */
		std::uint32_t SetLacking(std::uint8_t a_phase) const
		{
			const auto& lacking = Extensions::ResolvedViewBits().lackingPhases;
			const auto* publication = InstalledPublication();
			if (!publication || !a_phase)
				return 0;
			const auto& counts = publication->lackingCount;
			if (a_phase == lacking[0])
				return counts[0];
			if (a_phase == lacking[1])
				return counts[1];
			return (a_phase & lacking[2]) == a_phase ? counts[2] : 0u;
		}
		/** @brief Game thread, in the game half. Posted latest-wins for the next scene pass. */
		void PostOwnedRoots(const std::vector<const void*>& a_roots)
		{
			// No wake. The frame's next pass takes it.
			channels.ownedRootsPosted.Post(std::make_unique<std::vector<const void*>>(a_roots));
		}
		/** @brief How many references the held category captures pin each of a_keys. Tells DCLF's holds from the engine's. */
		void CapturePinsOf(std::span<const void* const> a_keys, std::span<std::uint32_t> a_counts) const
		{
			std::ranges::fill(a_counts, 0u);
			if (a_keys.empty())
				return;
			ankerl::unordered_dense::map<const void*, std::size_t> index;
			index.reserve(a_keys.size());
			for (std::size_t i = 0; i < a_keys.size(); ++i)
				index.try_emplace(a_keys[i], i);
			for (const auto& capture : categoryCapturesHeld)
				for (const auto& pin : capture->pins)
					if (const auto it = index.find(pin.get()); it != index.end())
						++a_counts[it->second];
		}
		/**
		 * @brief Import leases of cleared geometry slots, held until the GPU retires the execution. In-flight frames read those
		 * buffers by device address, which holds no reference, so the memory would otherwise be reused.
		 * Any thread. Each lease goes to exactly one taker.
		 */
		std::vector<std::shared_ptr<const void>> TakeRetiredImports()
		{
			std::vector<std::shared_ptr<const void>> imports;
			retiredImports.Drain([&](RetiredImports* a_taken) {
				const std::unique_ptr<RetiredImports> taken(a_taken);
				retiredImportCount.fetch_sub(taken->imports.size(), std::memory_order_relaxed);
				imports.insert(imports.end(), std::make_move_iterator(taken->imports.begin()), std::make_move_iterator(taken->imports.end()));
			});
			return imports;
		}
		std::vector<FadeSeedItem> TakeComponentSeeds(Api::CoordinatorComponentId a_component)
		{
			return a_component.index < frameComponentSeeds.size() ? std::exchange(frameComponentSeeds[a_component.index], {}) : std::vector<FadeSeedItem>{};
		}
		const std::shared_ptr<const FrameGlobals>& FrameGlobalsOfFrame() const { return frameGlobals; }
		std::vector<ShadingItem> TakeShadingItems() { return std::exchange(frameShading, {}); }
		std::span<const ShadingItem> ShadingChanges() const { return frameShading; }
		/** @brief The newest publication's tables, or null. Held until the next install. */
		const Tables* NewestTables() const;
		/** @brief Oldest first. FrameValues draws with the newest. */
		std::vector<std::shared_ptr<const PlacementPlan>> TakePlacementPlans() { return std::exchange(framePlans, {}); }
		/** @brief Call when a classification toggle changes or the feature comes back on. */
		void RequestVerdictsInvalidated() { ++verdictsRequested; }

	private:
		Channels& channels = Channels::Get();
		void CaptureCategories(bool a_force);
		/** @brief Game half, when the world ended. Posts an empty category set and lets go of the captures held. */
		void LeaveWorldCategories();
		void CaptureLightingShader();
		/** @brief Posts the projected textures when they changed. Game half. */
		void CaptureProjectedTextures();
		/** @brief Posts only when the map's generation moves. */
		void PostAncestorMap();
		void PostFrameInputs();
		void PostPipelineConstants(std::uint32_t a_slot);
		const Tables& View() const
		{
			const auto& tables = AcceptedTables();
			return tables ? *tables : EmptyTables();
		}
		/** @brief Whether the caller reads the adopted installed frame: off the game side (GameSide) once one is adopted. */
		bool RenderSide() const { return !GameSide() && renderFrame != nullptr; }
		static const Tables& EmptyTables()
		{
			static const Tables empty;
			return empty;
		}
		void PublishFrameClaims(std::shared_ptr<const SetSnapshot> a_claims);
		/** @brief The coordinator drops it. */
		void ReturnPublication(std::shared_ptr<const ScenePublication>&& a_publication);
		FrameCapture frameCapture;  // GetFrameCapture
		FrameTables frameTables;    // the frame's values, out of the tables (render thread)
		// The category captures and their counters are the game half's alone.
		std::shared_ptr<const CategoryCapture> categoryCapture;  // the newest made
		std::deque<std::shared_ptr<const CategoryCapture>> categoryCapturesHeld;
		std::uint64_t categoryCaptures = 0;  // the last capture's generation
		std::uint64_t captureNs = 0, categoryCaptureNs = 0, categoryCapturesMade = 0, captureFrames = 0;
		std::uint64_t categoryMirrorCaptures = 0, categoryMirrorRecords = 0;  // CaptureCategories' captures for the mirror
		std::shared_ptr<const FrameGlobals> frameGlobals;
		std::uint64_t ancestorMapPostedGeneration = ~0ull;  // render thread: the ancestor map's generation last posted
		// The first frame after a load catches up every switch and forces a category capture.
		bool categoryCapturePending = false;
		std::shared_ptr<const EntrySpace> frameEntryCandidates;
		std::uint32_t frameTablesGeneration = 0;  // GetTablesGeneration
		std::vector<const RE::NiAVObject*> frameSwitchChanges;
		bool frameSwitchResync = true;
		bool switchResyncNext = false;  // NoteLoadingScreen: EntryOwnership rereads every switch from the next frame start
		// The game half's frame start pushes them. The render thread's commits and the end of a world take them all.
		struct RetiredImports
		{
			std::vector<std::shared_ptr<const void>> imports;
			RetiredImports* next = nullptr;
		};
		org::runtime::IntrusiveStack<RetiredImports, &RetiredImports::next> retiredImports;
		std::atomic<std::size_t> retiredImportCount{ 0 };  // for the holder table
		std::vector<std::shared_ptr<const PlacementPlan>> framePlans;
		std::vector<ShadingItem> frameShading;
		std::vector<std::vector<FadeSeedItem>> frameComponentSeeds;  // by coordinator component
		std::shared_ptr<const Lookups> frameLookups;
		std::shared_ptr<const PipelineCatalog> frameCatalog;
		HeldTables<"the game half's tables"> acceptedTables;
		bool loadingPosted = false;        // the load's marker is posted
		std::uint64_t loadEpochNoted = 0;  // Snapshot::LoadEpoch at the last NoteLoadingScreen
		bool loadSinceCapture = false;     // a load came since the last category capture (the next one is full)
		std::vector<std::vector<std::shared_ptr<const void>>> frameComponentDeltas;
		HeldPublication<"the game half's publication"> installed;
		// Render side (native): the installed frame its ticket carried, and its claims for FrameClaims from any thread.
		HeldInstalledFrame<"the render side's installed frame"> renderFrame;
		org::async::PublishedValue<const SetSnapshot> renderClaims;
		// The last node of the log the frames took. Null means the log's first node.
		org::async::PublicationLog<PublicationDeltas>::Node* deltasCursor = nullptr;
		std::vector<std::vector<const RE::BSGeometry*>> installNotes;
		bool installPending = false;
		// Written by the game half through PublishFrameClaims, read from any thread.
		org::async::PublishedValue<const SetSnapshot> frameClaims;
		PublicationStats publicationStats;
		std::atomic<bool> drawingStarted{ false };  // the first claims installed (InstallClaims; NotDrawingYet until then), never cleared
		bool stopped = false;                       // game half: an adoption stopped DCLF and no covered frame installed the claims since
		// Stops the render side asked (StopDrawing), and those the game half applied (ApplyAskedStops).
		std::atomic<std::uint64_t> stopsAsked{ 0 };
		std::uint64_t stopsApplied = 0;
		/** @brief Game half: withdraws every claim for the stops asked since the last call. */
		void ApplyAskedStops();
		std::optional<GeometryPort::PipelineFrame> geometryPortFrame;
		std::uint32_t verdictsRequested = 0;  // game half: bumped by each request to drop the classifications
		// SceneStep. The game half's step is written only by the game half; the render's only by the render owner.
		std::atomic<std::uint32_t> stepCounter{ 0 };
		std::uint32_t gameStep = 0;
		std::uint32_t renderStep = 0;
		std::atomic<std::uint64_t> renderSerial{ 0 };
		std::atomic<std::uint32_t> postedStep{ 0 };  // PostedStep: written by PostFrameInputs
		static inline thread_local bool t_gameHalf = false;
		struct GeometryStats
		{
			std::uint64_t frames = 0, full = 0, samples = 0, changed = 0, lightingVersions = 0;
		} geometryStats;
		std::atomic<std::uint64_t> pipelinesPosted{ 0 };  // taken by the coordinator's report
		std::uint64_t shadingFrames = 0;
	};
}
