#include "SceneRenderer/Render/FrameDriver.h"
#include "EnginePorts/Targets/EngineTargetSet.h"
#include "RenderGraph/Native/DeviceLoss.h"
#include "RenderGraph/Native/RenderThread.h"
#include "RenderGraph/Native/WorldPass.h"
#include "SceneRenderer/EngineAccess/Family/EngineDrawFamily.h"
#include "SceneRenderer/Render/CameraCuts.h"
#include "SceneRenderer/Render/FrameTicket.h"
#include "SceneRenderer/Render/LoadHold.h"
#include "Snapshot/Holders.h"
#include "StallProbe.h"
#include "Utils/Zones.h"

#include "Deferred.h"
#include "EnginePorts/Textures/GpuTextures.h"
#include "Globals.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/Frame/FrameDriver.h"
#include "RenderGraph/Frame/Variables.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "SceneRenderer/EngineAccess/Capture/AlwaysRender.h"
#include "SceneRenderer/EngineAccess/Capture/LoadedCapture.h"
#include "SceneRenderer/EngineAccess/EngineAccess.h"
#include "SceneRenderer/EngineAccess/RenderThreadBudget.h"
#include "SceneRenderer/Extensions/ClassifyInputs.h"
#include "SceneRenderer/Extensions/CoordinatorComponents.h"
#include "SceneRenderer/Extensions/DrawFamilies.h"
#include "SceneRenderer/Extensions/EngineEvents.h"
#include "SceneRenderer/Extensions/PrimaryView.h"
#include "SceneRenderer/Extensions/RootStates.h"
#include "SceneRenderer/Extensions/ShadingFields.h"
#include "SceneRenderer/Extensions/ShadowEpochs.h"
#include "SceneRenderer/Extensions/ShadowViews.h"
#include "SceneRenderer/Extensions/Triggers.h"
#include "SceneRenderer/Extensions/Views.h"
#include "SceneRenderer/Gpu/FrameData.h"
#include "SceneRenderer/Gpu/FrameValues.h"
#include "SceneRenderer/Gpu/Pipelines/DrawPipelines.h"
#include "SceneRenderer/Gpu/ShadowEvents.h"
#include "SceneRenderer/Handoff/EntryOwnership.h"
#include "SceneRenderer/LatePoses/LatePoseOverrides.h"
#include "SceneRenderer/Observe/Hooks.h"
#include "SceneRenderer/Observe/ReportEvents.h"
#include "SceneRenderer/Observe/ReportSchedule.h"
#include "SceneRenderer/Render/Direct/Cull.h"
#include "SceneRenderer/Render/Direct/Sites.h"
#include "SceneRenderer/Render/Epochs/ScheduleExecutor.h"
#include "SceneRenderer/Render/Epochs/Segments.h"
#include "SceneRenderer/Render/IndirectDraws.h"
#include "SceneRenderer/Scene/Coordinator/Coordinator.h"
#include "SceneRenderer/Scene/Model/Publication.h"
#include "SceneRenderer/Scene/SceneWake.h"
#include "SceneRenderer/Settings/Toggles.h"
#include "SceneRenderer/Shading/FrameGlobals.h"
#include "SceneRenderer/Shading/LightingDescriptors.h"
#include "Snapshot/CopyGroup.h"
#include "Snapshot/EngineReads.h"
#include "Snapshot/Publication.h"
#include "Snapshot/Retire.h"
#include "State.h"
#include "Testing/Testing.h"

#include <chrono>
#include <span>

namespace SceneRenderer
{
	namespace
	{
		// The stall probe records the game half's parts from 1 ms.
		constexpr std::uint32_t kPartUs = 1000;

		double MillisecondsSince(std::chrono::steady_clock::time_point a_start)
		{
			return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a_start).count();
		}
	}

	namespace
	{
		// The frame whose build point already ran at Renderer::Begin.
		std::uint64_t s_buildPointFrame = 0;
		// Render owner: IndirectDraws::SceneRecordedFrames at the last Begin.
		std::uint64_t s_sceneRecordedSeen = 0;

		// Set while a LatePost posts again, so its scene is let go this time.
		thread_local bool t_reposting = false;

		/** @brief CS_HOLDERS_STRESS: posts a stale scene again after the stress frames, like a make that finished after the world's end. */
		struct LatePost
		{
			std::optional<RenderGraph::Frame::Revision::Fragment> fragment;
			~LatePost()
			{
				if (!fragment)
					return;
				t_reposting = true;
				RenderGraph::Frame::Revision::PublishFragment(std::move(*fragment));
				t_reposting = false;
			}
		};

		/** @brief The scene source's stale path, for a scene of an ended world. */
		void StaleScene(RenderGraph::Frame::Revision::Fragment&& a_fragment)
		{
			if (const auto stress = ::Snapshot::Holders::StressFrames(); stress && !t_reposting) {
				auto late = std::make_shared<LatePost>();
				late->fragment = std::move(a_fragment);
				Snapshot::Retire::Push(Snapshot::Retire::Lane::Frame, std::move(late), Snapshot::Retire::NewestFrame() + 2 * stress);
				return;
			}
			FrameDriver::Get().PassOver(std::move(a_fragment));
		}

		/**
		 * @brief The newest scene serial a Begin took, and the scenes retired tickets returned to the post or let go. Never destroyed: a
		 * ticket can retire during process teardown.
		 */
		struct SceneReturns
		{
			std::atomic<std::uint64_t> taken{ 0 }, returned{ 0 }, released{ 0 };
		};
		SceneReturns& Returns()
		{
			static auto* returns = new SceneReturns;
			return *returns;
		}

		void NoteTaken(std::uint64_t a_serial)
		{
			auto& taken = Returns().taken;
			for (std::uint64_t seen = taken.load(std::memory_order_acquire); a_serial > seen && !taken.compare_exchange_weak(seen, a_serial, std::memory_order_acq_rel);) {
			}
		}
	}

	FrameTicket::~FrameTicket()
	{
		// The game half took the scene out of the post, but no Begin was handed it. The builder makes the next scene only once this one was
		// taken, and a frame revision with DCLF's epochs waits for a fragment recorded for it, so dropping it would leave both waiting forever.
		// It goes back to the post, unless a newer scene was taken or posted.
		if (!scene || sceneHanded.exchange(true, std::memory_order_acq_rel))
			return;
		auto& returns = Returns();
		const bool returned = scene->serial > returns.taken.load(std::memory_order_acquire) &&
		                      RenderGraph::Frame::Revision::ReturnPostedFragment(std::move(*scene));
		(returned ? returns.returned : returns.released).fetch_add(1, std::memory_order_relaxed);
	}

	FrameDriver::TicketCounts FrameDriver::TakeTicketCounts()
	{
		auto& returns = Returns();
		return { ticketsMade.exchange(0), ticketsUnrendered.exchange(0), ticketsUnpaired.exchange(0), ticketScenesCarried.exchange(0),
			returns.returned.exchange(0), returns.released.exchange(0) };
	}

	// Defined in Scene/FrameView/FrameView.cpp. Whether DCLF's first claims are installed. Render thread.
	bool DrawsWorld();

	namespace
	{
		/**
		 * @brief Render thread, inside a revision's adoption point, after its versions. A resize gives the engine's target views new versions
		 * but keeps the views, so DCLF's imports of them still name the old images. Marks them changed, so every binding looks them up again.
		 */
		void FollowEngineTargetVersions()
		{
			namespace Vars = RenderGraph::Frame::Vars;
			namespace Targets = RenderGraph::Engine::Targets;
			static Targets::ShapeTable s_seen{};
			const auto table = Vars::Adopted(Vars::EngineTargetShapes());
			// A frame placement's layout replaces a target at the same shape, so each target's current texture counts too.
			static std::array<std::uint64_t, Targets::kColourSlots> s_colours{}, s_copies{};
			static std::array<std::uint64_t, Targets::kDepthSlots> s_depths{};
			const auto changed = [](std::uint64_t& a_seen, const Targets::TargetRef& a_ref) {
				const auto texture = Targets::Unbacked(a_ref) ? FrameAnchors::Texture() : Targets::Slot(a_ref);
				const auto current = texture ? texture.Current() : nullptr;
				const auto id = current ? current->GetGlobalResourceID() : 0;
				return std::exchange(a_seen, id) != id;
			};
			if (auto* renderer = CS_ENGINE_READ(Renderer, RecordTime, globals::game::renderer)) {
				auto& textures = DCLF::GpuTextures::Get();
				auto& colours = renderer->GetRuntimeData().renderTargets;
				for (std::size_t i = 0; i < std::size(colours) && i < table.colours.size(); ++i) {
					const bool shape = !(table.colours[i] == s_seen.colours[i]);
					const auto index = static_cast<std::uint32_t>(i);
					if (changed(s_colours[i], Targets::Colour(index)) || shape)
						textures.NoteViewChanged(REX::W32::AsReal(colours[i].SRV));
					if (changed(s_copies[i], Targets::ColourCopy(index)) || shape)
						textures.NoteViewChanged(REX::W32::AsReal(colours[i].SRVCopy));
				}
				auto& depths = renderer->GetDepthStencilData().depthStencils;
				for (std::size_t i = 0; i < std::size(depths) && i < table.depths.size(); ++i)
					if (changed(s_depths[i], Targets::Depth(static_cast<std::uint32_t>(i))) || !(table.depths[i] == s_seen.depths[i])) {
						textures.NoteViewChanged(REX::W32::AsReal(depths[i].depthSRV));
						textures.NoteViewChanged(REX::W32::AsReal(depths[i].stencilSRV));
					}
			}
			s_seen = table;
		}
	}

	void RegisterSceneSource()
	{
		namespace Revision = RenderGraph::Frame::Revision;
		Revision::FragmentSource source;
		source.name = "DCLF's scene";
		// The GPU traces add an epoch to the feature its label names.
		const auto label = [](RenderGraphRuntime::Segment a_segment) -> std::pair<std::string, std::string> {
			using S = RenderGraphRuntime::Segment;
			switch (a_segment) {
			case S::ZPrepass:
				return { "CS DCLF: Z-prepass", "CS DCLF: Z-prepass inputs" };
			case S::MainOpaque:
				return { "CS DCLF: main opaque", "CS DCLF: main opaque inputs" };
			case S::ShadowView:
				return { "CS DCLF: shadow view", "CS DCLF: shadow view inputs" };
			case S::SkyOcclusion:
				return { "CS DCLF: Skylighting occlusion", "CS DCLF: Skylighting occlusion inputs" };
			case S::Reflection:
				return { "CS DCLF: reflection faces", "CS DCLF: reflection faces inputs" };
			case S::Forward:
				return { "CS DCLF: forward", "CS DCLF: forward inputs" };
			case S::FirstPersonDepth:
				return { "CS DCLF: first-person depth", "CS DCLF: first-person depth inputs" };
			case S::FirstPerson:
				return { "CS DCLF: first person", "CS DCLF: first-person inputs" };
			case S::TerrainBake:
				return { "CS DCLF: terrain bake", "CS DCLF: terrain bake inputs" };
			default:
				return { "CS DCLF", "CS DCLF: inputs" };
			}
		};
		for (std::uint32_t segment = 0; segment < static_cast<std::uint32_t>(RenderGraphRuntime::Segment::Count); ++segment)
			if (IsDclfSegment(static_cast<RenderGraphRuntime::Segment>(segment))) {
				source.segments.push_back(segment);
				source.labels.push_back(label(static_cast<RenderGraphRuntime::Segment>(segment)));
			}
		source.taken = [](const std::shared_ptr<const void>& a_scene) {
			IndirectDraws::Get().SceneTaken(a_scene);
			NoteTaken(IndirectDraws::SerialOf(a_scene));
		};
		source.adopt = [](const std::shared_ptr<const void>& a_scene) { IndirectDraws::Get().InstallScene(a_scene); };
		source.drop = [](const std::shared_ptr<const void>& a_scene, Revision::FragmentDrop a_why, std::string_view a_text, std::span<const std::uint32_t> a_epochs) {
			IndirectDraws::Get().DropScene(a_scene, a_why, a_text, a_epochs);
		};
		// Whether a frame ran a DCLF epoch since the last Begin. A menu without a scene pass or a load screen posts no scene, so a revision
		// with DCLF's epochs then adopts without one, and DCLF stops (left).
		source.drawing = [] {
			const std::uint64_t runs = IndirectDraws::Get().SceneRecordedFrames();
			const bool ran = std::exchange(s_sceneRecordedSeen, runs) != runs;
			return ran && !Scene::FrameView::Get().NotDrawingYet();
		};
		// A revision left DCLF's scene on old versions, so DCLF draws nothing until its next scene covers a frame.
		source.left = [](std::uint64_t) {
			auto& view = Scene::FrameView::Get();
			if (!view.NotDrawingYet())
				logger::info("[DCLF] frame {}: a frame revision left DCLF's scene on old versions, so nothing of it draws until DCLF's next scene", view.SceneStep());
			view.StopDrawing();
			FrameDriver::Get().NoteStoppedDrawing();
		};
		source.take = [](std::optional<Revision::Fragment>& a_given) { return FrameDriver::Get().TakeAtBegin(a_given); };
		source.current = [](std::uint64_t a_stamp) { return ::Snapshot::Holders::Current(a_stamp); };
		source.stale = &StaleScene;
		source.afterAdoption = [] {
			TracyCZoneN(afterScene, "CS.DCLF.AfterSceneStep", true);
			FrameDriver::Get().NoteAdopted(IndirectDraws::Get().AdoptedPublication());
			IndirectDraws::Get().AfterSceneStep();
			IndirectDraws::Get().PublishFamilyRenderState();
			TracyCZoneEnd(afterScene);
		};
		// BeginFrame then skips the build point.
		source.frameStart = [](std::uint64_t a_frame) {
			IndirectDraws::Get().BuildPoint();
			s_buildPointFrame = a_frame;
		};
		source.drawsWorld = [] { return DrawsWorld(); };
		Revision::RegisterFragmentSource(std::move(source));
		Revision::OnVersionsAdopted([] { FollowEngineTargetVersions(); });
	}

	namespace
	{
		std::array<TicketPartCapture, kTicketParts> s_ticketParts{};   // set at install
		std::array<TicketPartFold, kTicketParts> s_ticketPartFolds{};  // set at install
	}

	void RegisterTicketPart(TicketPart a_part, TicketPartCapture a_capture, TicketPartFold a_fold)
	{
		s_ticketParts[static_cast<std::size_t>(a_part)] = a_capture;
		s_ticketPartFolds[static_cast<std::size_t>(a_part)] = a_fold;
	}

	namespace
	{
		/** @brief The rendered ticket. The game half may read it only on the thread that renders. */
		const FrameTicket* RenderedTicket()
		{
			if (Scene::FrameView::InGameHalf() && !::FrameAnchors::IsRenderOwner() && RenderGraph::Frame::Driver::MismatchFatal())
				::RenderGraph::Fatal("Drawcall Limit Fix", "the game half read the rendered ticket, which the render thread replaces meanwhile");
			return FrameDriver::Get().Ticket();
		}
	}

	const void* TicketPartOf(TicketPart a_part)
	{
		const auto* ticket = RenderedTicket();
		return ticket ? ticket->parts[static_cast<std::size_t>(a_part)].get() : nullptr;
	}

	std::shared_ptr<const void> TicketPartHeld(TicketPart a_part)
	{
		const auto* ticket = RenderedTicket();
		return ticket ? ticket->parts[static_cast<std::size_t>(a_part)] : nullptr;
	}

	bool TicketUtilityShader()
	{
		const auto* ticket = RenderedTicket();
		return ticket && ticket->utilityShader;
	}

	void IndirectDraws::NoteInputChanged(std::string_view a_what)
	{
		RenderGraph::Frame::Driver::NoteTapError(RenderGraph::Frame::Driver::TapError::ClientInputChanged, RenderGraph::Frame::SegmentId::Count,
			fmt::format("DCLF: {}", a_what));
	}

	FrameDriver& FrameDriver::Get()
	{
		static FrameDriver driver;
		return driver;
	}

	namespace
	{
		/** @brief Render owner. The adopted publication's sequence, 0 for none. */
		std::uint64_t AdoptedSequence()
		{
			const auto adopted = std::static_pointer_cast<const ScenePublication>(IndirectDraws::Get().AdoptedPublication());
			return adopted ? adopted->sequence : 0;
		}
	}

	RenderGraph::Frame::Revision::FragmentTake FrameDriver::TakeAtBegin(std::optional<RenderGraph::Frame::Revision::Fragment>& a_given)
	{
		using Take = RenderGraph::Frame::Revision::FragmentTake;
		if (expected) {
			// A repeat of the ticket takes nothing.
			if (!expected->sceneHanded.exchange(true, std::memory_order_acq_rel))
				a_given = std::exchange(expected->scene, std::nullopt);
			return Take::Given;
		}
		const auto& snapshot = Snapshot::Current();
		if (snapshot && (snapshot->kind == Snapshot::FrameKind::Loading || snapshot->kind == Snapshot::FrameKind::Movie))
			return Take::Skip;
		// A scene posted before the world ended would bring it back. The next world update's ticket takes it.
		if (OutOfWorld())
			return Take::Skip;
		return Take::Newest;
	}

	void FrameDriver::NoteAdopted(std::shared_ptr<const void> a_publication)
	{
		renderAdopted.Publish(std::move(a_publication));
	}

	void FrameDriver::NoteStoppedDrawing()
	{
		coveredLast.store(0, std::memory_order_release);
	}

	std::string FrameDriver::DescribeClaimsGate() const
	{
		const auto& view = Scene::FrameView::Get();
		return fmt::format("not drawing yet {}, installed {}, last coverage {} (stops asked {}, applied {}); {}", view.NotDrawingYet(), view.HasInstalled(),
			coveredLast.load(std::memory_order_acquire), view.StopsAsked(), view.StopsApplied(), IndirectDraws::Get().CoverageState());
	}

	void FrameDriver::SceneFrameStart()
	{
		// The posts below wake the coordinator once, at the scope's end.
		ScenePassWakeBatch wakes;
		// A frame on one thread, after its Begin.
		MakeTicket(Snapshot::LastGameId(), TicketScene::Adopted);
		EndWorldBefore(*gameTicket);
		RenderTicket(gameTicket);
		// The rest of the game half reads the update's globals, not the render side's adopted ones.
		FrameGlobals::BeginGameHalf(ticket->globals);
		BeginFrame();
	}

	void FrameDriver::SceneGameStart()
	{
		const StallProbe::SlowScope slow("dclf: game start", nullptr, kPartUs);
		ScenePassWakeBatch wakes;
		MakeTicket(Snapshot::LastGameId(), TicketScene::Taken);
		FrameGlobals::BeginGameHalf(gameTicket->globals);
	}

	namespace
	{
		void FoldTicketParts(const FrameTicket& a_old, const FrameTicket& a_fresh)
		{
			for (std::size_t part = 0; part < kTicketParts; ++part)
				if (const auto fold = s_ticketPartFolds[part])
					a_fresh.parts[part] = fold(a_old.parts[part], a_fresh.parts[part]);
		}
	}

	void FrameDriver::TicketSuperseded(const FrameTicket& a_old, const FrameTicket* a_fresh)
	{
		if (!a_fresh) {
			// The scene goes back to the post when a_old retires.
			a_old.partsLeft.store(true, std::memory_order_release);
			return;
		}
		FoldTicketParts(a_old, *a_fresh);
		// The game thread owns both scenes until the publish. A revision may wait for exactly the old one's fragment, so the fresh ticket takes
		// it when it brought none.
		if (a_old.sceneHanded.exchange(true, std::memory_order_acq_rel) || !a_old.scene)
			return;
		if (!a_fresh->scene) {
			a_fresh->scene = std::exchange(a_old.scene, std::nullopt);
			ticketScenesCarried.fetch_add(1, std::memory_order_relaxed);
		}
	}

	void FrameDriver::EndWorldBefore(const FrameTicket& a_ticket)
	{
		namespace H = ::Snapshot::Holders;
		if (H::EndsDue(H::Scope::World, H::Side::Render) && H::Current(a_ticket.world))
			H::RunEnds(H::Scope::World, H::Side::Render);
	}

	void FrameDriver::ExpectTicket(std::shared_ptr<const FrameTicket> a_ticket)
	{
		// Before this render's Begin adopts the new world's first scene, which the ends would drop with the old one's.
		if (a_ticket)
			EndWorldBefore(*a_ticket);
		expected = std::move(a_ticket);
	}

	void FrameDriver::SceneRenderStart()
	{
		if (!expected)
			::RenderGraph::Fatal("Drawcall Limit Fix", "a routed render's frame start without its ticket");
		RenderTicket(std::exchange(expected, nullptr));
		BeginFrame();
	}

	void FrameDriver::RenderTicket(std::shared_ptr<const FrameTicket> a_ticket)
	{
		if (ticket == a_ticket)
			return;
		// It may be the ticket's last reference, and hold a publication's.
		if (ticket)
			Snapshot::Retire::AfterThisFrame(Snapshot::Retire::Lane::Frame, std::move(ticket));
		ticket = std::move(a_ticket);
	}

	void FrameDriver::MakeTicket(std::uint64_t a_snapshot, TicketScene a_scene)
	{
		::Snapshot::Holders::Begin(::Snapshot::Holders::Scope::World);
		auto previous = std::move(gameTicket);
		{
			const StallProbe::SlowScope slow("dclf: ticket", nullptr, kPartUs);
			gameTicket = GameFrameStart(a_snapshot, a_scene);
		}
		ticketsMade.fetch_add(1, std::memory_order_relaxed);
		if (!previous)
			return;
		if (previous->partsLeft.exchange(false, std::memory_order_acq_rel))
			FoldTicketParts(*previous, *gameTicket);
		// It may hold a publication's last reference, so it goes after the newest frame that may have rendered it.
		if (!previous->rendered.load(std::memory_order_acquire))
			ticketsUnrendered.fetch_add(1, std::memory_order_relaxed);
		Snapshot::Retire::AfterThisFrame(Snapshot::Retire::Lane::Frame, std::move(previous));
	}

	std::shared_ptr<const FrameTicket> FrameDriver::GameFrameStart(std::uint64_t a_snapshot, TicketScene a_scene)
	{
		const Snapshot::EngineReads::CaptureScope capture;
		auto t = std::make_shared<FrameTicket>();
		t->snapshot = a_snapshot;
		t->world = ::Snapshot::Holders::WorldStamp();
		// Start a load's hold before anything checks whether a load screen is up.
		LoadHold::OnFrameStart();
		LoadedCapture::Update();
		AlwaysRender::Update();
		DCLF::Diagnostics::Notify(DCLF::Diagnostics::FrameBegin{});
		auto& scene = Scene::Coordinator::Get();
		auto& view = Scene::FrameView::Get();
		auto& draws = IndirectDraws::Get();
		// The update's copy group takes the engine reads from here to the seal.
		Snapshot::CopyGroup::Open();
		scene.SetScenePassMode(true);
		// Classifications follow the objects' events, not these inputs, so a change drops them all.
		static Extensions::ClassifyInputSet inputsSeen = Extensions::SampleClassifyInputs();
		if (const auto inputs = Extensions::SampleClassifyInputs(); inputs != std::exchange(inputsSeen, inputs))
			view.RequestVerdictsInvalidated();
		ScopedPerfEvent event("CS DCLF: scene tables");
		{
			DCLF_ZONE("CS.DCLF.BF.ViewBeginFrame");
			const StallProbe::SlowScope slow("dclf: view begin frame", nullptr, kPartUs);
			RenderThreadBudget::Part captures(RenderThreadBudget::Bucket::SceneCaptures);
			view.BeginFrame();
		}
		t->globals = view.FrameGlobalsOfFrame();
		t->sceneStep = view.SceneStep();
		const FrameGlobals::Scope globals(t->globals);
		TracyCZoneN(bfCamera, "CS.DCLF.BF.Camera", true);
		CameraCuts::NoteUpdate();
		TracyCZoneEnd(bfCamera);
		t->loading = Scene::FrameView::IsLoadingScreenUp();
		t->utilityShader = CS_ENGINE_READ(Shaders, CapturePoint, globals::game::utilityShader) != nullptr;
		{
			// A routed update runs before its render's Begin, so it takes the newest posted fragment for it. Without one the publication the
			// render side adopted last stays.
			DCLF_ZONE("CS.DCLF.BF.Adopt");
			const StallProbe::SlowScope slow("dclf: hand over", nullptr, kPartUs);
			RenderThreadBudget::Part exchange(RenderThreadBudget::Bucket::Exchange);
			std::shared_ptr<const void> publication;
			if (a_scene == TicketScene::Taken) {
				t->scene = RenderGraph::Frame::Revision::TakePostedFragment();
				publication = t->scene ? draws.PublicationOf(t->scene->value) : renderAdopted.Load();
			} else
				publication = draws.AdoptedPublication();
			view.HandOverAtFrameStart(publication);
		}
		t->publication = view.InstalledSequence();
		// What the views read of the engine for the render half.
		{
			const StallProbe::SlowScope slow("dclf: view work", nullptr, kPartUs);
			RunViewWork(Api::ViewPoint::FrameStartGame);
		}
		{
			DCLF_ZONE("CS.DCLF.BF.Claims");
			const StallProbe::SlowScope slow("dclf: claims", nullptr, kPartUs);
			// The first installation, and the first after a stop, waits for a render that covered DCLF's claims epochs since the last stop.
			// Until then nothing of DCLF's scene draws.
			RenderThreadBudget::Part exchange(RenderThreadBudget::Bucket::Exchange);
			if (view.HasInstalled() && (!view.NotDrawingYet() || coveredLast.load(std::memory_order_acquire) == view.StopsApplied() + 1))
				view.InstallClaims();
			DCLF::Diagnostics::Notify(DCLF::Diagnostics::GateReleasesReport{ view.SceneStep() });
			// Release the LOD gates the installed publications flipped.
			Extensions::ComponentsAdopt(view.SceneStep(), view.AdoptedClaims(), view.AdoptedDeltas());
			view.ClearAdoptedDeltas();
		}
		// Switch catch-ups write engine memory, so they go before the culls.
		{
			const StallProbe::SlowScope slow("dclf: frame requests", nullptr, kPartUs);
			if (!view.NoteLoadingScreen(t->loading))
				view.ServeFrameRequests();
		}
		TracyCZoneN(bfFamilies, "CS.DCLF.BF.SourcesAndFamilies", true);
		{
			DCLF_ZONE("CS.DCLF.BF.ShadowSourcesFrameStart");
			const StallProbe::SlowScope slow("dclf: shadow sources", nullptr, kPartUs);
			Extensions::ShadowSourcesFrameStart(view.SceneStep());
		}
		// Before the frame values' inputs are taken.
		{
			DCLF_ZONE("CS.DCLF.BF.DecideDrawFamilies");
			const StallProbe::SlowScope slow("dclf: draw families", nullptr, kPartUs);
			draws.DecideDrawFamilies(view.SceneStep());
		}
		TracyCZoneEnd(bfFamilies);
		{
			DCLF_ZONE("CS.DCLF.BF.TakeFrameValueInputs");
			const StallProbe::SlowScope slow("dclf: frame value inputs", nullptr, kPartUs);
			// Before TakeShadingItems, which empties the changes this reads.
			std::vector<Api::ShadingFieldValue> fields;
			{
				const StallProbe::SlowScope slowPart("dclf: shading fields", nullptr, kPartUs);
				fields = Extensions::CaptureShadingFields(view);
			}
			{
				const StallProbe::SlowScope slowPart("dclf: late poses", nullptr, kPartUs);
				t->latePlan = LatePoses::PrepareFrame();
			}
			auto plans = view.TakePlacementPlans();
			auto shading = view.TakeShadingItems();
			FrameValues::CaptureDeriveNodes(shading);
			// First person's rows and palettes must be taken before Main::Draw moves the skeleton into its root's space, whether or not
			// this frame's render covers the root views.
			bool rootViews = false;
			for (std::uint32_t i = 0; i < Extensions::Views().rootCount; ++i)
				rootViews = rootViews || Extensions::ViewRegistered(Extensions::Views().rootViews[i]);
			const auto claims = rootViews ? view.FrameClaims() : nullptr;
			std::shared_ptr<FrameValues::RootViews> samples;
			{
				const StallProbe::SlowScope slowPart("dclf: root views", nullptr, kPartUs);
				samples = FrameValues::Get().TakeRootViews(plans, claims.get());
			}
			// Every render's upload job comes after this one on the frame values' chain.
			const StallProbe::SlowScope slowKick("dclf: kick sample", nullptr, kPartUs);
			t->valuesSample = FrameValues::Get().KickSample(std::move(plans), std::move(shading), std::move(fields), t->globals, std::move(samples));
		}
		{
			const StallProbe::SlowScope slow("dclf: installed frame", nullptr, kPartUs);
			t->installed = view.TakeInstalledFrame();
			std::scoped_lock lock(recentTicketsMutex);
			recentTickets[recentTicketNext++ % recentTickets.size()] = t;
		}
		for (std::size_t part = 0; part < kTicketParts; ++part)
			if (const auto take = s_ticketParts[part]) {
				DCLF_ZONE("CS.DCLF.BF.TicketParts");
				const StallProbe::SlowScope slow("dclf: ticket part", nullptr, kPartUs);
				t->parts[part] = take();
			}
		return t;
	}

	void FrameDriver::BeginFrame()
	{
		// The live-read detector counts any engine read here.
		const Snapshot::EngineReads::FrameStartScope frameStartReads;
		const auto& t = *ticket;
		const bool first = !t.rendered.exchange(true, std::memory_order_acq_rel);
		// A ticket's fragment can be held for a revision still in preparation, or dropped. The render then draws the scene adopted before.
		const bool paired = AdoptedSequence() == t.publication;
		if (!paired)
			ticketsUnpaired.fetch_add(1, std::memory_order_relaxed);
		occlusionWanted = occlusionDrawn = occlusionTaken = occlusionAsked = 0;
		// Usually ran at Renderer::Begin already. No build may attach later than this.
		if (s_buildPointFrame != RenderGraph::Frame::Driver::Current().frame)
			IndirectDraws::Get().BuildPoint();
		auto& view = Scene::FrameView::Get();
		auto& draws = IndirectDraws::Get();
		// The epochs' once-a-frame guards and commits are keyed by the scene step.
		view.StepRender(t.sceneStep, first);
		view.AdoptInstalledFrame(t.installed);
		FrameGlobals::Adopt(t.globals);
		{
			DCLF_ZONE("CS.DCLF.BF.SyncFrameTables");
			view.SyncFrameTables();
		}
		draws.PostLookupInputs();
		{
			DCLF_ZONE("CS.DCLF.BF.ServeDrawFamilies");
			Extensions::ServeDrawFamilies(view.SceneStep());
		}
		// Before the coverage, which decides whether the views' members are drawn.
		RunViewWork(Api::ViewPoint::FrameStartBeforeCoverage);
		{
			DCLF_ZONE("CS.DCLF.BF.Coverage");
			// While DCLF draws, an uncovered frame is a tap error: the adopted snapshot stays current until a Begin adopts a newer one with
			// its builds.
			RenderThreadBudget::Part exchange(RenderThreadBudget::Bucket::Exchange);
			const bool covered = draws.DecideCoverage();
			coveredLast.store(covered ? view.StopsAsked() + 1 : 0, std::memory_order_release);
			if (!(covered && view.HasInstalled()) && !view.NotDrawingYet() && !t.loading && paired) {
				// A timeline that reads UINT64_MAX ("GPU completion timeline failed") also means a removed device.
				if (::RenderGraph::Engine::Native::DeviceLoss::Seen()) {
					Testing::ReportDeviceLost("the device was lost at DCLF's frame start", 0, "", "");
					// Waits for the device's report and tells the player.
					::RenderGraph::Fatal("Drawcall Limit Fix", fmt::format("the GPU device was lost before frame {}", view.SceneStep()));
				}
				if (!RenderGraphRuntime::Get().IsActive())
					::RenderGraph::Fatal("Drawcall Limit Fix", fmt::format("the render graph stopped before frame {}, and DCLF draws only through it once it draws", view.SceneStep()));
				RenderGraph::Frame::Driver::NoteTapError(RenderGraph::Frame::Driver::TapError::Uncovered, RenderGraph::Frame::SegmentId::Count,
					fmt::format("DCLF: frame {} is not covered by the scene it adopted at its Begin: {}", view.SceneStep(), draws.CoverageState()));
			}
		}
		TracyCZoneN(bfKicks, "CS.DCLF.BF.AheadAndKicks", true);
		{
			DCLF_ZONE("CS.DCLF.BF.PostAheadContext");
			draws.PostAheadContext();
		}
		{
			DCLF_ZONE("CS.DCLF.BF.RootStatesKick");
			Extensions::RootStatesKick();
		}
		{
			DCLF_ZONE("CS.DCLF.BF.KickVisibilityReadback");
			draws.KickVisibilityReadback();
		}
		TracyCZoneEnd(bfKicks);
		{
			DCLF_ZONE("CS.DCLF.BF.ViewWorkAfterTreeLod");
			RunViewWork(Api::ViewPoint::FrameStartAfterTreeLod);
		}
		{
			DCLF_ZONE("CS.DCLF.BF.FrameValuesKick");
			FrameValues::Get().SetLatePoses(t.latePlan);
			// A repeated render uploads again.
			(void)FrameValues::Get().Kick(t.globals, t.valuesSample);
			if (ShadowEvents::On()) {
				const auto* batches = FrameValues::Get().ViewBatches();
				ShadowEvents::BeginRender(t.valuesSample, FrameValues::Get().LastUpload(), batches ? batches->casterSerial : 0);
			}
		}
		{
			DCLF_ZONE("CS.DCLF.BF.MakeFramePayload");
			(void)draws.MakeFramePayload();
		}
	}

	void FrameDriver::DepthCommitted()
	{
		Extensions::TriggerScope trigger(Draws::CoreTriggerOf(Draws::CoreTrigger::DepthCommitted));
		// Late poses are parts a plugin hid after the shadow maps. Each upload starts on the plain rows, so every render of the ticket
		// applies them, before the depth epoch.
		if (ticket && ticket->latePosesConfirmed)
			FrameValues::Get().UseLatePoses();
		// The depth epoch hosts the view passes, so they draw after its index pool copies. Against the previous frame's pool, a reused slot
		// would read old indices with new vertices and fault the device. If it did not commit, the views run after it with stale inputs and
		// draw nothing.
		bool ran = false;
		const std::function<void()> work = [&] {
			ran = true;
			RunViewWork(Api::ViewPoint::DepthCommitted);
		};
		IndirectDraws::Get().CaptureDepthPass(work);
		if (!ran)
			RunViewWork(Api::ViewPoint::DepthCommitted);
		RunViewWork(Api::ViewPoint::DepthSubmitted);
	}

	void FrameDriver::RunViewWork(Api::ViewPoint a_point)
	{
		const auto& frame = Scene::FrameView::Get();
		const Api::ViewPointContext context{ frame.SceneStep(), &frame.GetTables(), FrameCatalog() };
		const auto point = static_cast<std::size_t>(a_point);
		for (const auto& view : Extensions::Views().views)
			for (const auto run : view.work[point])
				run(context);
	}

	void FrameDriver::BeforePresent()
	{
		// After the present it would ride the next frame's command list.
		Direct::QueueFrameSignal();
	}

	void FrameDriver::GameHalfStart()
	{
		Scene::FrameView::SetGameHalf(true);
	}

	void FrameDriver::GameHalfEnd()
	{
		const Snapshot::EngineReads::CaptureScope capture;
		const bool confirmed = LatePoses::ConfirmFrame();
		if (gameTicket)
			gameTicket->latePosesConfirmed = confirmed;
		Scene::FrameView::SetGameHalf(false);
		FrameGlobals::EndGameHalf();
	}

	void FrameDriver::PassOver(RenderGraph::Frame::Revision::Fragment&& a_fragment)
	{
		const std::uint64_t serial = IndirectDraws::SerialOf(a_fragment.value);
		IndirectDraws::Get().ScenePassedOver(a_fragment.value);
		NoteTaken(serial);
		Snapshot::Retire::AfterThisFrame(Snapshot::Retire::Lane::Frame, std::make_shared<RenderGraph::Frame::Revision::Fragment>(std::move(a_fragment)));
	}

	void FrameDriver::LeaveWorld()
	{
		if (::Snapshot::Holders::End(::Snapshot::Holders::Scope::World))
			logger::info("[DCLF] the world ended: DCLF lets go of its last world scene");
	}

	bool FrameDriver::OutOfWorld()
	{
		return ::Snapshot::Holders::Left(::Snapshot::Holders::Scope::World);
	}

	namespace
	{
		/** @brief Counts an ended world's scene as taken, unless a Begin or a newer ticket got it first. The builder makes no new one until then. */
		void PassOverSceneOf(const FrameTicket& a_ticket)
		{
			if (!a_ticket.sceneHanded.exchange(true, std::memory_order_acq_rel) && a_ticket.scene)
				FrameDriver::Get().PassOver(*std::exchange(a_ticket.scene, std::nullopt));
		}
	}

	void FrameDriver::EndGameTickets()
	{
		auto& driver = Get();
		{
			std::scoped_lock lock(driver.recentTicketsMutex);
			driver.leftTickets = std::exchange(driver.recentTickets, {});
		}
		if (driver.gameTicket) {
			PassOverSceneOf(*driver.gameTicket);
			Snapshot::Retire::AfterThisFrame(Snapshot::Retire::Lane::Frame, std::move(driver.gameTicket));
		}
	}

	void FrameDriver::EndSceneFragment()
	{
		// The world's stamp ended, so this hands the posted scene to the stale path.
		(void)RenderGraph::Frame::Revision::TakePostedFragment();
	}

	namespace
	{
		/** @brief Render side, once the world ended. Drops a ticket's installed frame and scene fragment. */
		void DropWorldOf(const FrameTicket& a_ticket)
		{
			PassOverSceneOf(a_ticket);
			if (a_ticket.installed)
				Snapshot::Retire::AfterThisFrame(Snapshot::Retire::Lane::Frame, a_ticket.installed.Take());
			// A scene already counted as taken.
			if (a_ticket.scene) {
				Snapshot::Retire::AfterThisFrame(Snapshot::Retire::Lane::Frame, std::make_shared<RenderGraph::Frame::Revision::Fragment>(std::move(*a_ticket.scene)));
				a_ticket.scene.reset();
			}
		}
	}

	void FrameDriver::EndRenderTickets()
	{
		auto& driver = Get();
		// No render reads these tickets again before a new world's.
		RecentTickets left;
		{
			std::scoped_lock lock(driver.recentTicketsMutex);
			left = std::exchange(driver.leftTickets, {});
		}
		// Snapshots a parked render thread holds may still keep these.
		for (const auto& ticket : left)
			if (const auto held = ticket.lock())
				DropWorldOf(*held);
		for (auto* held : { &driver.ticket, &driver.expected })
			if (*held) {
				DropWorldOf(**held);
				Snapshot::Retire::AfterThisFrame(Snapshot::Retire::Lane::Frame, std::move(*held));
			}
		driver.renderAdopted.Publish(nullptr);
		driver.coveredLast.store(0, std::memory_order_release);
	}

	void FrameDriver::EndCullFrame()
	{
		Family::RecentOwners::ReleaseAll();
		// These keep the scene's draws and tables until something replaces them, which would last through the menu.
		if (auto cull = Direct::LatestCullFrame()) {
			Direct::DropCullFrame();
			Snapshot::Retire::AfterThisFrame(Snapshot::Retire::Lane::Frame, std::move(cull));
		}
		FrameValues::Get().SetViewBatches(nullptr);
		Direct::KickCpuFrameState(nullptr);
	}

	void FrameDriver::EndWakeScene()
	{
		// Pushed last, so it wakes the scene lane once the frame lane has dropped everything above and returned the leases and references.
		struct WakeScene
		{
			~WakeScene() { Scene::Coordinator::Get().WakeLeftWorld(); }
		};
		Snapshot::Retire::AfterThisFrame(Snapshot::Retire::Lane::Frame, std::make_shared<const WakeScene>());
	}

	void FrameDriver::EndFrame()
	{
		// Only after a frame that draws no world, since a world frame still running may read the scene.
		if (::Snapshot::Holders::EndsDue(::Snapshot::Holders::Scope::World, ::Snapshot::Holders::Side::Render)) {
			const auto kind = RenderGraph::Frame::Driver::Current().kind;
			if (kind != RenderGraph::Frame::Kind::World && kind != RenderGraph::Frame::Kind::FrozenWorld)
				::Snapshot::Holders::RunEnds(::Snapshot::Holders::Scope::World, ::Snapshot::Holders::Side::Render);
		}
		LoadHold::OnFrameEnd();
		Family::RecentOwners::EndFrame();
		const auto start = std::chrono::steady_clock::now();
		// First, so the retirement points bound below cover the CPU pipeline's frame.
		Direct::EndFrame();
		TracyCZoneN(efBind, "CS.DCLF.EF.BindAdoptedAndValues", true);
		IndirectDraws::Get().BindAdopted();
		FrameValues::Get().EndFrame();
		FrameData::EndFrame();
		TracyCZoneEnd(efBind);
		TracyCZoneN(efReports, "CS.DCLF.EF.Reports", true);
		// Menus and loads hold the frame number still while Presents continue.
		static std::uint32_t reportedFrame = ~0u;
		if (const std::uint32_t frame = Scene::FrameView::Get().SceneStep(); std::exchange(reportedFrame, frame) != frame)
			DCLF::Diagnostics::Notify(DCLF::Diagnostics::RenderThreadReport{ frame });
		// On the render thread each ticket's game half notes it, since it owns the scene pass's load state.
		if (!RenderGraph::Engine::Native::RenderThread::OnRenderThread())
			Scene::FrameView::Get().NoteLoadingScreen(Scene::FrameView::LoadingScreenInFrame());
		TracyCZoneEnd(efReports);
		counters.timing.eventsMs += MillisecondsSince(start);
	}

	void FrameDriver::ShadowCastersSelected()
	{
		ShadowViews::Get().Rebuild();
	}

	void FrameDriver::BeforeShadowMaps()
	{
		ScopedPerfEvent event("CS DCLF: shadow views");
		const auto start = std::chrono::steady_clock::now();
		IndirectDraws::Get().NoteRevisionInputs();
		if (const auto* epochs = Extensions::ShadowEpochs())
			epochs->beforeShadowMaps();
		const double ms = MillisecondsSince(start);
		counters.timing.sceneMs += ms;
		counters.timing.sceneMaxMs = std::max(counters.timing.sceneMaxMs, ms);
	}

	void FrameDriver::AfterShadowMaps()
	{
		const std::uint32_t wanted = std::exchange(occlusionWanted, 0u);
		occlusionTaken = wanted;
		const auto* epochs = Extensions::ShadowEpochs();
		occlusionDrawn = epochs ? epochs->afterShadowMaps(wanted) : 0u;
	}

	void FrameDriver::EarlyPrepass()
	{
		// Reads none of the coordinator's state.
		ScopedPerfEvent event("CS DCLF: accumulator tables and pipelines");
		const auto start = std::chrono::steady_clock::now();
		auto& view = Scene::FrameView::Get();
		view.PostAccumulateInputs();
		const double ms = MillisecondsSince(start);
		counters.timing.buildMs += ms;
		counters.timing.buildMaxMs = std::max(counters.timing.buildMaxMs, ms);
		++counters.timing.frames;
	}

	void FrameDriver::Prepass()
	{
		Scene::FrameView::Get().RefreshFrameConstants();
	}

	bool FrameDriver::OcclusionReady(std::uint32_t a_map)
	{
		if (a_map >= Extensions::kOcclusionMaps || !Extensions::OcclusionOn(a_map))
			return false;
		occlusionAsked |= 1u << a_map;
		const std::uint8_t phase = Extensions::OcclusionMapOf(a_map).phase;
		auto& view = Scene::FrameView::Get();
		const auto set = view.FrameClaims();
		std::string_view missing;
		bool ready = false;
		if (const auto* epochs = Extensions::ShadowEpochs(); !set || !(set->drawn & phase))
			missing = "the frame's set does not draw its occluders";
		else if (epochs)
			ready = epochs->occlusionReady(a_map, missing);
		if (!missing.empty())
			LoadHold::NoteUndrawable(LoadHold::View::Occlusion, fmt::format("occlusion map {} cannot be drawn: {}", a_map, missing));
		// Occluders still joining the map's phase are left out until they join.
		occlusionFrames.joining[a_map] += ready && view.SetLacking(phase) > 0 ? 1 : 0;
		occlusionWanted |= ready ? 1u << a_map : 0u;
		return ready;
	}

	bool FrameDriver::OcclusionDrawn(std::uint32_t a_map)
	{
		if (a_map >= Extensions::kOcclusionMaps || !Extensions::OcclusionOn(a_map))
			return false;
		const std::uint32_t bit = 1u << a_map;
		if (occlusionDrawn & bit)
			return true;
		++occlusionFrames.empty[a_map];
		// OcclusionReady already named what a map it did not take lacks.
		const bool taken = occlusionTaken & bit;
		if (taken || !(occlusionAsked & bit))
			LoadHold::NoteUndrawable(LoadHold::View::Occlusion,
				fmt::format("occlusion map {} was {}", a_map, taken ? "taken for the shadow epoch, which did not draw it" : "not set up at the shadow maps"));
		return false;
	}

	FrameDriver::OcclusionFrames FrameDriver::TakeOcclusionFrames()
	{
		auto frames = std::exchange(occlusionFrames, OcclusionFrames{});
		for (std::uint32_t map = 0; map < Extensions::kOcclusionMaps; ++map)
			frames.lacking[map] = Scene::FrameView::Get().SetLacking(Extensions::OcclusionMapOf(map).phase);
		return frames;
	}

	void FrameDriver::BeforeOpaquePass()
	{
		if (const auto* view = Extensions::PrimaryView())
			view->beforeOpaque();
	}

	void FrameDriver::AfterOpaquePass()
	{
		if (const auto* view = Extensions::PrimaryView())
			view->afterOpaque();
	}
}

namespace SceneRenderer
{
	bool FrameDriver::RegisterHolders()
	{
		namespace H = ::Snapshot::Holders;
		H::Register({ .name = "DCLF.FrameTickets", .bound = H::Bound::World, .side = H::Side::Any, .count = [] { return H::Count{ .items = H::Live<FrameTicket>::Alive() }; }, .holds = "a frame ticket: its installed frame, scene and late-pose plan", .end = &EndRenderTickets, .endSide = H::Side::Render, .order = H::EndOrder::RenderTickets });
		H::Register({ .name = "DCLF.FrameDriver.GameTicket", .bound = H::Bound::World, .side = H::Side::Game, .count = [] { return H::Count{ .items = Get().gameTicket ? 1u : 0u }; }, .holds = "the game side's newest ticket", .end = &EndGameTickets, .order = H::EndOrder::GameTickets });
		H::Register({ .name = "DCLF.FrameDriver.RenderTickets", .bound = H::Bound::World, .side = H::Side::Render, .count = [] { return H::Count{ .items = (Get().ticket ? 1u : 0u) + (Get().expected ? 1u : 0u) }; }, .holds = "the render side's ticket and the routed render's expected one", .end = &EndRenderTickets, .endSide = H::Side::Render, .order = H::EndOrder::RenderTickets });
		H::Register({ .name = "DCLF.SceneFragment", .bound = H::Bound::World, .side = H::Side::Any, .count = [] { return H::Count{ .items = RenderGraph::Frame::Revision::FragmentPosted() ? 1u : 0u }; }, .holds = "a posted scene snapshot and its publication, not taken", .end = &EndSceneFragment, .order = H::EndOrder::SceneFragment });
		H::Register({ .name = "DCLF.ScenePublication", .bound = H::Bound::World, .side = H::Side::Any, .count = [] { return H::Count{ .items = H::Live<ScenePublication>::Alive() }; }, .holds = "a scene publication: tables, lookups, claims, catalog and its retirement hold", .end = &EndWakeScene, .endSide = H::Side::Render, .order = H::EndOrder::WakeScene });
		return true;
	}

	namespace
	{
		[[maybe_unused]] const bool g_frameDriverHolders = FrameDriver::RegisterHolders();
	}
}
