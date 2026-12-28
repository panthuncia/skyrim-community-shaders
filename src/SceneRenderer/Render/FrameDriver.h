#pragma once

// FrameDriver runs DCLF's work at each engine point of the frame: the game half on the game thread, the rest on the render thread.
// The feature's hooks call it. It reads the scene through Scene::FrameView and drives IndirectDraws.

#include "RenderGraph/Frame/Revision.h"
#include "SceneRenderer/Api/Views.h"

#include <ORGModuleServices/Async/PublishedValue.h>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>
#include <utility>

namespace SceneRenderer
{
	struct FrameTicket;

	/**
	 * @brief Registers DCLF's scene as a fragment source of the frame revision, like any other client. Main thread, once, before the
	 * render graph initializes. The frame revision takes DCLF's scene at the render owner's Begins, as the source's take allows (it
	 * can skip a Begin), adopts it alone or with the revision it was recorded against, and BeginFrame hands its publication over.
	 */
	void RegisterSceneSource();

	/** @brief Render thread. Whether the engine's utility shader existed at the frame's ticket. False before the first ticket. */
	bool TicketUtilityShader();

	/** @brief A feature's values in the frame ticket: taken of the engine by the game half, read by the render half. */
	enum class TicketPart : std::uint8_t
	{
		WaterScene,     // the tracked water shapes (Features/Water/WaterNative.cpp)
		SkyRoot,        // the sky root's objects (Features/Sky/SkyNative.cpp)
		Fades,          // the fade update's engine inputs (Features/Fades/FadeState.cpp)
		AnimatedFades,  // the animation job's fade updates (Features/Fades/FadeWriters.cpp)
		FirstPerson,    // the first-person latch and skeleton walk (Features/FirstPerson/FirstPersonView.cpp)
		Portals,        // the main camera's portal programs (Features/Portals/PortalsFeature.cpp)
		Membranes,      // the shader effects' membrane geometry, the world's and first person's (Features/MenuViews/MenuScenesMembranes.cpp)
		Precipitation,  // the rain and snow geometry (Features/Precipitation/PrecipitationNative.cpp)
		TreeLodAtlas,   // the worldspace's tree LOD atlas, held (Features/TreeLod/TreeLodTables.cpp)
		LocalMap,       // the local map another plugin asked for (Features/MenuViews/MenuScenesLocalMapRender.cpp)
		Count
	};
	inline constexpr std::size_t kTicketParts = static_cast<std::size_t>(TicketPart::Count);

	/** @brief Takes a part's values in the game half, inside its capture scope. Null leaves the part empty. */
	using TicketPartCapture = std::shared_ptr<const void> (*)();

	/**
	 * @brief Folds a superseded ticket's part into the fresh ticket's, for values every game update adds to. Game thread, before the
	 * fresh ticket is published. Either may be null.
	 */
	using TicketPartFold = std::shared_ptr<const void> (*)(const std::shared_ptr<const void>& a_older, const std::shared_ptr<const void>& a_fresh);

	/** @brief At install, before the first frame. One capture per part. Without a fold, a superseded ticket's part is dropped. */
	void RegisterTicketPart(TicketPart a_part, TicketPartCapture a_capture, TicketPartFold a_fold = nullptr);

	/**
	 * @brief Render thread: the rendered ticket's part, or null (before the first ticket, or when its capture took nothing).
	 * Never the game half beside a render: the ticket is replaced meanwhile. A development build stops there.
	 */
	const void* TicketPartOf(TicketPart a_part);
	/** @brief Like TicketPartOf, for a reader that keeps the part past the render (a frame-value producer). */
	std::shared_ptr<const void> TicketPartHeld(TicketPart a_part);

	/**
	 * @brief DCLF's points of a frame. A game update makes one ticket. The render side draws it once, more than once (a repeated
	 * snapshot) or not at all.
	 *
	 * Order. Game thread: GameHalfStart, then SceneGameStart makes the ticket, ShadowCastersSelected lists its shadow views, GameHalfEnd
	 * confirms its late poses, and the snapshot's publish hands it over. Render thread, for each render: ExpectTicket, the Begin of the
	 * frame revision (TakeAtBegin), SceneRenderStart, the draw points (BeforeShadowMaps to AfterOpaquePass), BeforePresent, EndFrame. A
	 * frame drawn on the main thread runs both halves at one point (SceneFrameStart), after its Begin.
	 *
	 * Once per game update (GameFrameStart): the engine's reads and writes, the installed publication and its claims, the late poses'
	 * plan, the frame values' sampling job, the features' parts.
	 *
	 * Every render (BeginFrame and the draw points): the scene step, coverage, the views' work, the frame values' upload, the epochs'
	 * commits.
	 *
	 * Once per ticket: the first render's Begin takes its scene fragment (FrameTicket::sceneHanded), and a repeat takes nothing. A
	 * ticket no render took gives its fragment and the parts that add up to the newer one (TicketSuperseded). With no newer one, the
	 * fragment goes back to the post with the ticket, and the next ticket made folds the parts in (FrameTicket::partsLeft).
	 *
	 * Neither side waits for the other. The game half reads the last coverage (coveredLast) and the last adopted publication
	 * (renderAdopted) as the render side published them.
	 */
	class FrameDriver
	{
	public:
		static FrameDriver& Get();
		/** @brief Start-up: the frame driver's rows in the holder table (Snapshot/Holders.h). */
		static bool RegisterHolders();

		/** @brief The render half's time in DCLF's frame points since the last report. */
		struct Counters
		{
			struct Timing
			{
				double eventsMs = 0.0;  // Present
				double buildMs = 0.0;
				double buildMaxMs = 0.0;
				double sceneMs = 0.0;  // shadow view points only. Scene passes are timed by the coordinator's pump.
				double sceneMaxMs = 0.0;
				std::uint32_t frames = 0;
			} timing;
		};
		Counters& ReportCounters() { return counters; }

		/** @brief Occlusion map frame counts since the last take. */
		struct OcclusionFrames
		{
			// Per occlusion view: maps left empty because the shadow epoch did not draw them, and frames DCLF drew a map while some
			// occluder was not yet a member.
			std::array<std::uint32_t, 2> empty{};
			std::array<std::uint32_t, 2> joining{};
			// Per occlusion view, now: members of the map's phase the frame's set lacks.
			std::array<std::uint32_t, 2> lacking{};
		};
		/** @brief Render thread. Returns and resets the occlusion map counts. */
		OcclusionFrames TakeOcclusionFrames();

		/**
		 * @brief Main::Draw's early point (SetupSunAndSky), when the world is drawn on the main thread: for a menu's frozen background. Makes
		 * the game update's ticket (GameFrameStart), then runs the render half (BeginFrame) from it.
		 */
		void SceneFrameStart();
		/**
		 * @brief Game thread: a routed update's game half (Native::Scene::PrepareRouted, at the SetupSunAndSky point). Takes DCLF's
		 * newest posted scene fragment into a new ticket and installs its claims (none new: the publication the render side adopted
		 * last). The render half renders the ticket later (SceneRenderStart).
		 */
		void SceneGameStart();
		/** @brief Game thread: the ticket the last game half made, null before the first. */
		const std::shared_ptr<const FrameTicket>& GameTicket() const { return gameTicket; }
		/**
		 * @brief Render owner, before the render's Renderer::Begin: the ticket this render renders. At its first render the Begin's frame
		 * revision adopts the ticket's scene fragment, and nothing else of DCLF's scene; a repeat takes nothing.
		 */
		void ExpectTicket(std::shared_ptr<const FrameTicket> a_ticket);
		/** @brief Render owner: a routed render's frame start, the render half (BeginFrame) of the ticket ExpectTicket named. */
		void SceneRenderStart();
		/** @brief The scene source's take at a Begin (Revision::FragmentSource::take). Render owner. */
		RenderGraph::Frame::Revision::FragmentTake TakeAtBegin(std::optional<RenderGraph::Frame::Revision::Fragment>& a_given);
		/** @brief Inside the adoption point: the publication the frame revision has adopted after it. */
		void NoteAdopted(std::shared_ptr<const void> a_publication);
		/** @brief Inside the adoption point: a revision left DCLF's scene, so no coverage counts until a render decides it again. */
		void NoteStoppedDrawing();
		/** @brief Where the claims' installation gate stands (drawing, the last coverage, the stops), for the load hold's stall line. */
		std::string DescribeClaimsGate() const;
		/** @brief Render thread. The ticket the frame renders, null before the first. */
		const FrameTicket* Ticket() const { return ticket.get(); }
		/**
		 * @brief Since the last take: the tickets made, those no render took, renders whose ticket's scene was not the one the frame
		 * revision had adopted (they draw the scene adopted before), scenes a superseded ticket handed on, and scenes a ticket that retired without
		 * handing its scene put back in the post (returned) or let go for a newer one (released).
		 */
		struct TicketCounts
		{
			std::uint64_t made = 0, unrendered = 0, unpaired = 0, carried = 0, returned = 0, released = 0;
		};
		TicketCounts TakeTicketCounts();
		/**
		 * @brief Game thread, at a publish: a_old's snapshot was never rendered (the cadence dropped it, or a newer publish
		 * replaced it before a render took it). Its scene fragment goes to a_fresh when a_fresh took none, and its parts fold into it.
		 * a_fresh is null when the newer snapshot brought no ticket (a menu that freezes its background, a loading screen, a movie):
		 * the next ticket made takes the parts then.
		 */
		void TicketSuperseded(const FrameTicket& a_old, const FrameTicket* a_fresh);
		/**
		 * @brief Main thread, when the world ends (a loading screen starts, or the main menu opens). Lets go of DCLF's last world scene.
		 * Until the next world frame nothing replaces it, so without this the publication, its tables' geometry leases and the engine
		 * references handed back since would keep the whole world in memory. Holders::End runs the World rows' game-side ends here; the
		 * render side runs its own at its next frame end that draws no world, the scene lane at its next pass.
		 */
		void LeaveWorld();
		/** @brief Any thread. True from LeaveWorld until the next world update makes a ticket. */
		static bool OutOfWorld();
		/**
		 * @brief Render side, the cull frame's World end (Holders::EndOrder::CullFrame): the newest cull frame, the frame values' view
		 * batches, the CPU frame state and the draw families' recent owners, which keep the world's draws and tables.
		 */
		static void EndCullFrame();
		/** @brief Any thread: counts a_fragment as taken and lets it go through the frame lane, as a scene no world frame draws. */
		void PassOver(RenderGraph::Frame::Revision::Fragment&& a_fragment);
		/** @brief Before Present, in menus too. Queues the CPU pipeline's frame signal, so that it reaches the device before the present. */
		void BeforePresent();
		/** @brief After Present, in menus too. Ends the frame and writes its report. */
		void EndFrame();
		/**
		 * @brief Game thread: the start of CS's frame driver's game half, every render. From DCLF's frame start to GameHalfEnd
		 * the rest of the game half reads the ticket's frame globals (FrameGlobals::BeginGameHalf).
		 */
		void GameHalfStart();
		/**
		 * @brief Main thread: the end of CS's frame driver's game half, every render. The late poses are confirmed here: the
		 * render half changes no scene graph, so the depth commit would see the same nodes.
		 */
		void GameHalfEnd();
		/** @brief Game half, after CS's caster selection. Lists the frame's shadow views. */
		void ShadowCastersSelected();
		void BeforeShadowMaps();
		void AfterShadowMaps();
		/** @brief Main::RenderDepth's world-drawn point. Runs the depth commit with the hosted view work inside it. */
		void DepthCommitted();
		void EarlyPrepass();
		void Prepass();
		/**
		 * @brief At the shadow maps, whether this frame's shadow epoch draws the map. One it cannot draw is held during a load's hold,
		 * and else is a tap error that names what is missing.
		 */
		bool OcclusionReady(std::uint32_t a_map);
		/** @brief At the engine's occlusion point, whether the shadow epoch drew the map. One it did not draw is left without occluders. */
		bool OcclusionDrawn(std::uint32_t a_map);
		/** @brief Start of the main pass's opaque batches: captures the main view. */
		void BeforeOpaquePass();
		/** @brief End of the opaque batches. Runs the main view's colour epoch. */
		void AfterOpaquePass();

	private:
		/** @brief Which scene a ticket's game half installs. */
		enum class TicketScene : std::uint8_t
		{
			Adopted,  // the one the frame revision adopted at this frame's Begin
			Taken,    // the newest posted one, taken by the game half before the render's Begin (routed updates)
		};
		/** @brief Makes the next ticket. The last one retires, unused when no render took it. */
		void MakeTicket(std::uint64_t a_snapshot, TicketScene a_scene);
		/**
		 * @brief The game half: everything the frame start reads or writes of the engine, once per game update.
		 */
		std::shared_ptr<const FrameTicket> GameFrameStart(std::uint64_t a_snapshot, TicketScene a_scene);
		/** @brief Render owner, before a_ticket's render: lets go of an ended world that no frame without a world followed. */
		static void EndWorldBefore(const FrameTicket& a_ticket);
		/** @brief Makes a_ticket the one the render side renders. */
		void RenderTicket(std::shared_ptr<const FrameTicket> a_ticket);
		/** @brief The render half, once per render: reads only the ticket, the snapshot and CS's frame. */
		void BeginFrame();
		/** @brief Runs every view's work at a_point, in slot order. */
		void RunViewWork(Api::ViewPoint a_point);

		Counters counters;
		OcclusionFrames occlusionFrames;    // lacking is read at the take
		std::uint32_t occlusionAsked = 0;   // the maps OcclusionReady was asked for, this frame
		std::uint32_t occlusionWanted = 0;  // until AfterShadowMaps
		std::uint32_t occlusionTaken = 0;   // the maps AfterShadowMaps asked the shadow epoch for, this frame
		std::uint32_t occlusionDrawn = 0;
		std::shared_ptr<const FrameTicket> gameTicket;  // game side: the newest ticket made
		std::shared_ptr<const FrameTicket> ticket;      // render side: the ticket the frame renders
		std::shared_ptr<const FrameTicket> expected;    // render side: the routed render's ticket, from ExpectTicket to its frame start
		// Render side: the publication the frame revision adopted last. The game half installs it when no newer fragment was posted.
		org::async::PublishedValue<const void> renderAdopted;
		// The last render's coverage of DCLF's claims epochs: the render half publishes it, the game half reads the latest (never waits).
		// 1 + the stops the render side had asked (FrameView::StopsAsked) when its last render was covered; 0 when it was not. A render
		// covered before a stop never lets the game half install the claims again after it.
		std::atomic<std::uint64_t> coveredLast{ 0 };
		// The last few tickets of a world: those that the snapshots of a parked render thread may still hold.
		static constexpr std::size_t kRecentTickets = 8;
		using RecentTickets = std::array<std::weak_ptr<const FrameTicket>, kRecentTickets>;
		// The newest tickets with an installed frame, which the render side drops once the world ended. The game thread adds one per
		// update, and the render side takes the list once per world. The lock is held for one copy or swap only.
		std::mutex recentTicketsMutex;
		RecentTickets recentTickets, leftTickets;  // leftTickets: the world's, taken when it ended
		std::size_t recentTicketNext = 0;
		std::atomic<std::uint64_t> ticketsMade{ 0 }, ticketsUnrendered{ 0 }, ticketsUnpaired{ 0 }, ticketScenesCarried{ 0 };
		// The World rows' ends (Holders::EndOrder), registered with the rows in RegisterHolders.
		static void EndGameTickets();
		static void EndSceneFragment();
		static void EndRenderTickets();
		static void EndWakeScene();
	};
}
