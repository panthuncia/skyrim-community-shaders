#pragma once

// The frame's view of the scene: the publication it installed, the publication log up to it, the frame's captures and the requests it
// serves for the coordinator, which it reaches only through Scene::Channels. The game half installs and serves, the render half reads
// what its ticket carried.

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

	/** @brief Render thread. False when a load hold started inside the frame, before its first clear: DCLF submits no epochs then. */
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
		static bool RegisterHolders();
		/**
		 * @brief DCLF's scene step, not the CS frame (RenderGraph::FrameClock). It moves once per world render while DCLF runs, and at an update
		 * the cadence renders nothing for. Every step comes from one counter, so steps are unique and grow on each side. The game side
		 * (GameSide) reads the game half's step, everyone else the render's.
		 */
		std::uint32_t SceneStep() const { return GameSide() ? gameStep : renderStep; }
		/**
		 * @brief Render half. A ticket's first render keeps the ticket's step when no step was taken since, as always on one thread. Otherwise,
		 * and for a repeated render, it takes the next.
		 */
		void StepRender(std::uint32_t a_ticketStep, bool a_first);
		/**
		 * @brief Renders since the start. Any thread. Buffers that alternate per render pick their slot from it, since scene steps skip the
		 * numbers game halves take.
		 */
		std::uint64_t RenderSerial() const { return renderSerial.load(std::memory_order_acquire); }
		/** @brief The newest step whose frame inputs went to the scene pump. It stands still while the game is paused. Any thread. */
		std::uint32_t PostedStep() const { return postedStep.load(std::memory_order_acquire); }
		/** @brief At a CS Begin, before DCLF's BeginFrame. On one thread it is the step the beginning frame runs. */
		std::uint32_t NextSceneStep() const { return stepCounter.load(std::memory_order_acquire) + 1; }
		/** @brief From FrameDriver::GameHalfStart to GameHalfEnd, which no scope spans. */
		static void SetGameHalf(bool a_in) { t_gameHalf = a_in; }
		static bool InGameHalf() { return t_gameHalf; }
		/**
		 * @brief Whether the caller reads the game half's state: inside the game half, or on the game thread while the render thread runs, for
		 * the Main::Update hooks outside it (EntryOwnership::AtUpdateEntry, the tree list loop).
		 */
		static bool GameSide();
		/**
		 * @brief What the frame start installed. The game half installs into the members and hands a copy to its ticket (TakeInstalledFrame),
		 * which the render half adopts (AdoptInstalledFrame). The accessors below read the members inside the game half or while no frame is
		 * adopted, and the adopted frame anywhere else.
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
			ToggleSet toggles{};
			bool notDrawing = true;   // as the game half left it
			std::uint64_t stops = 0;  // the render side's stops the game half had applied
		};
		friend ::Snapshot::VersionHolds::Record* HoldsOf(const InstalledFrame& a_frame) { return a_frame.publication ? HoldsOf(*a_frame.publication) : nullptr; }
		template <::Snapshot::VersionHolds::SiteName Site>
		using HeldInstalledFrame = ::Snapshot::VersionHolds::Held<InstalledFrame, Site>;
		/** @brief Game half, at the end of its frame start. */
		std::shared_ptr<const InstalledFrame> TakeInstalledFrame();
		/** @brief Render half, frame start. Null, for a frame on one thread, keeps reading the members. */
		void AdoptInstalledFrame(std::shared_ptr<const InstalledFrame> a_frame);
		/** @brief 0 before the first publication. A reader that keeps data checks it against EngineReleases::Alive. */
		std::uint64_t InstalledSequence() const;
		/** @brief For a reader whose slot indices must outlive the frame. */
		std::shared_ptr<const RetirementNode> InstalledRetirement() const;

		/** @brief A ProjectedUV draw's textures, for pixel slots 3, 8, 10 and 11. Only the ReloadProjectedUVTextures command changes them. */
		struct ProjectedTextures
		{
			static constexpr std::array<std::uint32_t, 4> kSlots{ 3, 8, 10, 11 };
			static constexpr std::int32_t kNoise = 3;  // index of the noise texture
			std::array<ID3D11ShaderResourceView*, 4> views{};
			bool valid = false;

			/** @brief Not valid while one is missing. Reads the engine. */
			static ProjectedTextures Of(const RE::BSGraphics::State* a_state);
		};
		struct FrameCapture
		{
			// DCLF_BINDLESS draws read it at PS b13.
			std::array<float, 24> lighting{};
			// The DCLF_BINDLESS vertex stage reads it at VS b13.
			std::array<float, 12> fog{};
		};
		struct PublicationStats
		{
			std::uint64_t installed = 0, kept = 0, skipped = 0;
		};
		/**
		 * @brief On the first sighting of a load screen, withdraws the set and raises Channels::loadingSeen. a_loading is the game half's
		 * capture, or LoadingScreenInFrame at Present, and is returned.
		 */
		bool NoteLoadingScreen(bool a_loading);
		/** @brief Game thread, in the game half, not during a load. */
		void ServeFrameRequests();
		/** @brief NiSwitchNode::OnVisible's catch-up (AE 70590) outside the cull, which writes the subtree's transforms. Game thread only. */
		static bool CatchUpSwitch(RE::NiSwitchNode& a_switch);
		/** @brief Game thread, in the game half. */
		void CatchUpSwitches(const Scene::SwitchCatchUp& a_request);
		/** @brief The switches are only keys. True when the caller must reread every switch. */
		bool TakeSwitchChanges(std::vector<const RE::NiAVObject*>& a_out);
		/**
		 * @brief Nothing may walk the scene graph while this is true. A loading menu that a load's hold keeps open does not count: the load is
		 * done, and the world's frames under it build the tables.
		 */
		static bool IsLoadingScreenUp();
		/**
		 * @brief Whether the loading menu is open, held or not. Any thread: it reads the flag that the menu's open and close events write,
		 * never the UI's menu map, whose entries the UI replaces.
		 */
		static bool LoadingMenuOpen();
		static bool LoadingMenuIn(const Snapshot::FrameSnapshot* a_frame);
		/** @brief IsLoadingScreenUp as the adopted snapshot has it. Render side. */
		static bool LoadingScreenInFrame();
		/** @brief a_frame is the snapshot of the half that asks. */
		static bool LoadingScreenIn(const Snapshot::FrameSnapshot* a_frame);
		/**
		 * @brief LoadingScreenIn, or a load's hold keeps the world off the screen. Run-comparable frame counters must not advance then. The
		 * render side passes Snapshot::Current(), the game half Snapshot::Building().
		 */
		static bool LoadShownIn(const Snapshot::FrameSnapshot* a_frame);
		/** @brief From the live UI, so only for a capture on the game side. */
		static bool LoadShownNow();
		/** @brief Render thread. Evaluates the ticket's frame globals. */
		void RefreshFrameConstants();
		/** @brief Empty before the first publication. */
		const Tables& GetTables() const { return View(); }
		/** @brief Render thread, frame start, before any build. */
		void SyncFrameTables()
		{
			const Tables& view = View();
			frameTables.SyncPipelines(view.pipelines, view.pipelineBindingVersion, GetTablesGeneration(), view.pipelinesStamp);
		}
		/** @brief Render thread, EarlyPrepass. The next scene pass takes them. */
		void PostAccumulateInputs();
		/** @brief Render thread, Prepass. Posted latest-wins. */
		void PostPipelineFrame(const GeometryPort::PipelineFrame& a_frame);
		void InstallClaims();
		/** @brief Any thread. Null during a load or before the first installation. */
		std::shared_ptr<const SetSnapshot> FrameClaims() const { return RenderSide() ? renderClaims.Load() : frameClaims.Load(); }
		bool HasInstalled() const { return RenderSide() ? renderFrame->publication != nullptr : installed != nullptr; }
		const ScenePublication* InstalledPublication() const { return RenderSide() ? renderFrame->publication.get() : installed.get(); }
		/**
		 * @brief Render thread. Whether every view skips the objects marked kObjectMapHidden this frame. An opening map waits for a scene
		 * judged with it open, which has the map's LOD. A closing one shows the world at once.
		 */
		bool MapHidesWorld() const;
		/**
		 * @brief Whether DCLF's epochs draw nothing: before its first covered frame, and from StopDrawing until the next covered one. A stop
		 * asked after the adopted frame's game half counts at once.
		 */
		bool NotDrawingYet() const
		{
			if (RenderSide())
				return renderFrame->notDrawing || stopsAsked.load(std::memory_order_acquire) > renderFrame->stops;
			return !drawingStarted.load(std::memory_order_acquire) || stopped;
		}
		std::uint64_t StopsAsked() const { return stopsAsked.load(std::memory_order_acquire); }
		/** @brief Game half, after its frame start's hand-over. */
		std::uint64_t StopsApplied() const { return stopsApplied; }
		/** @brief Any thread. What DCLF's graphs are built for may not change after it drew once. */
		bool EverDrew() const { return drawingStarted.load(std::memory_order_acquire); }
		/**
		 * @brief The render owner, inside a Begin's adoption point, when a frame revision left the scene on old versions. Withdraws every claim
		 * until the next covered frame installs them whole. The render side's go at once, the game half's at its next frame start
		 * (HandOverAtFrameStart), or here when this is the game half or no frame is adopted.
		 */
		void StopDrawing();
		/** @brief Game half, from FrameDriver::LeaveWorld. */
		void LeaveWorldGameSide();
		/**
		 * @brief Main thread, at each update out of the world. Only a world frame's handover reads the publication log, but passes still append
		 * to it, and their plans name the world's geometries.
		 */
		void DropLeftWorldDeltas();
		/** @brief Render side. The installed frame goes through the frame lane. */
		void LeaveWorldRenderSide();
		/** @brief Game thread, in the game half. The deltas are by component, oldest first. */
		const SetSnapshot* AdoptedClaims() const;
		std::span<const std::vector<std::shared_ptr<const void>>> AdoptedDeltas() const { return frameComponentDeltas; }
		void ClearAdoptedDeltas();
		PublicationStats TakePublicationStats() { return std::exchange(publicationStats, PublicationStats{}); }
		/** @brief Game thread, in the game half. Installs a_adopted when it is newer. Reads no coordinator state. */
		void HandOverAtFrameStart(std::shared_ptr<const void> a_adopted);
		const std::shared_ptr<const Tables>& AcceptedTables() const { return RenderSide() ? renderFrame->tables.Shared() : acceptedTables.Shared(); }
		const FrameCapture& GetFrameCapture() const { return frameCapture; }
		/** @brief Moves on a slot table reset or InvalidateVerdicts. 0 before the first. */
		std::uint32_t GetTablesGeneration() const { return RenderSide() ? renderFrame->tablesGeneration : frameTablesGeneration; }
		std::shared_ptr<const EntrySpace> GetEntryCandidates() const { return RenderSide() ? renderFrame->entryCandidates : frameEntryCandidates; }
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
		/** @brief Game thread, in the game half. It reads only its own state, immutable publications, the log and messages. */
		void BeginFrame();
		std::uint8_t SetPhasesOf(std::int32_t a_object) const
		{
			const auto& phases = View().setPhases;
			return a_object >= 0 && static_cast<std::size_t>(a_object) < phases.size() ? phases[a_object] : std::uint8_t{ 0 };
		}
		/** @brief The objects an occlusion map DCLF draws leaves out, which nothing else draws. */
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
		/** @brief Game thread, in the game half. */
		void PostOwnedRoots(const std::vector<const void*>& a_roots)
		{
			// No wake: the frame's next pass takes it.
			channels.ownedRootsPosted.Post(std::make_unique<std::vector<const void*>>(a_roots));
		}
		/** @brief How many held category captures pin each key. It tells DCLF's holds from the engine's. */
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
		 * @brief Any thread. Leases of cleared geometry slots, each given to one taker, who holds it until the GPU retires the execution:
		 * in-flight frames read those buffers by address.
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
		/** @brief Null before the first. Held until the next install. */
		const Tables* NewestTables() const;
		/** @brief Oldest first. */
		std::vector<std::shared_ptr<const PlacementPlan>> TakePlacementPlans() { return std::exchange(framePlans, {}); }
		/** @brief For a classification toggle's change, or when the feature comes back on. */
		void RequestVerdictsInvalidated() { ++verdictsRequested; }

	private:
		Channels& channels = Channels::Get();
		void CaptureCategories(bool a_force);
		/** @brief Game half, when the world ended. Posts an empty category set. */
		void LeaveWorldCategories();
		void CaptureLightingShader();
		/** @brief Game half. Posts only a change. */
		void CaptureProjectedTextures();
		/** @brief Posts only a new generation. */
		void PostAncestorMap();
		void PostFrameInputs();
		void PostPipelineConstants(std::uint32_t a_slot);
		const Tables& View() const
		{
			const auto& tables = AcceptedTables();
			return tables ? *tables : EmptyTables();
		}
		bool RenderSide() const { return !GameSide() && renderFrame != nullptr; }
		static const Tables& EmptyTables()
		{
			static const Tables empty;
			return empty;
		}
		void PublishFrameClaims(std::shared_ptr<const SetSnapshot> a_claims);
		void ReturnPublication(std::shared_ptr<const ScenePublication>&& a_publication);
		FrameCapture frameCapture;
		FrameTables frameTables;  // render thread
		// The game half's alone.
		std::shared_ptr<const CategoryCapture> categoryCapture;
		std::deque<std::shared_ptr<const CategoryCapture>> categoryCapturesHeld;
		std::uint64_t categoryCaptures = 0;  // the last one's generation
		std::uint64_t captureNs = 0, categoryCaptureNs = 0, categoryCapturesMade = 0, captureFrames = 0;
		std::uint64_t categoryMirrorCaptures = 0, categoryMirrorRecords = 0;  // made for the mirror
		std::shared_ptr<const FrameGlobals> frameGlobals;
		std::uint64_t ancestorMapPostedGeneration = ~0ull;  // render thread
		// The first frame after a load catches up every switch and forces a category capture.
		bool categoryCapturePending = false;
		std::shared_ptr<const EntrySpace> frameEntryCandidates;
		std::uint32_t frameTablesGeneration = 0;
		std::vector<const RE::NiAVObject*> frameSwitchChanges;
		bool frameSwitchResync = true;
		bool switchResyncNext = false;  // EntryOwnership rereads every switch from the next frame start
		// Pushed at the game half's frame start, taken whole by the render thread's commits and the end of a world.
		struct RetiredImports
		{
			std::vector<std::shared_ptr<const void>> imports;
			RetiredImports* next = nullptr;
		};
		org::runtime::IntrusiveStack<RetiredImports, &RetiredImports::next> retiredImports;
		std::atomic<std::size_t> retiredImportCount{ 0 };  // for the holder table
		std::vector<std::shared_ptr<const PlacementPlan>> framePlans;
		std::vector<ShadingItem> frameShading;
		std::vector<std::vector<FadeSeedItem>> frameComponentSeeds;  // by component
		std::shared_ptr<const Lookups> frameLookups;
		std::shared_ptr<const PipelineCatalog> frameCatalog;
		HeldTables<"the game half's tables"> acceptedTables;
		bool loadingPosted = false;
		std::uint64_t loadEpochNoted = 0;  // Snapshot::LoadEpoch at the last NoteLoadingScreen
		bool loadSinceCapture = false;     // the next capture is full
		std::vector<std::vector<std::shared_ptr<const void>>> frameComponentDeltas;
		HeldPublication<"the game half's publication"> installed;
		// Render side.
		HeldInstalledFrame<"the render side's installed frame"> renderFrame;
		org::async::PublishedValue<const SetSnapshot> renderClaims;
		// The last node the frames took. Null means the log's first.
		org::async::PublicationLog<PublicationDeltas>::Node* deltasCursor = nullptr;
		std::vector<std::vector<const RE::BSGeometry*>> installNotes;
		bool installPending = false;
		// Written by the game half, read from any thread.
		org::async::PublishedValue<const SetSnapshot> frameClaims;
		PublicationStats publicationStats;
		std::atomic<bool> drawingStarted{ false };  // never cleared
		bool stopped = false;                       // game half: by StopDrawing, until a covered frame installs the claims
		// Stops the render side asked for, and those the game half applied.
		std::atomic<std::uint64_t> stopsAsked{ 0 };
		std::uint64_t stopsApplied = 0;
		void ApplyAskedStops();
		std::optional<GeometryPort::PipelineFrame> geometryPortFrame;
		std::uint32_t verdictsRequested = 0;  // game half
		// Each half writes only its own step.
		std::atomic<std::uint32_t> stepCounter{ 0 };
		std::uint32_t gameStep = 0;
		std::uint32_t renderStep = 0;
		std::atomic<std::uint64_t> renderSerial{ 0 };
		std::atomic<std::uint32_t> postedStep{ 0 };
		static inline thread_local bool t_gameHalf = false;
		struct GeometryStats
		{
			std::uint64_t frames = 0, full = 0, samples = 0, changed = 0, lightingVersions = 0;
		} geometryStats;
		std::atomic<std::uint64_t> pipelinesPosted{ 0 };  // taken by the coordinator's report
		std::uint64_t shadingFrames = 0;
	};
}
