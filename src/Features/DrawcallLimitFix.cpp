// The feature shell. Lifecycle points forward to SceneRenderer/Render/FrameDriver, whose game half runs on the game thread and whose render
// half runs on the render thread.
#include "DrawcallLimitFix.h"
#include "DrawcallLimitFix/Diagnostics/Capture/CaptureSections.h"
#include "Snapshot/PrecipitationOcclusion.h"
#include "Snapshot/Publication.h"

#include "DrawcallLimitFix/Diagnostics/Install.h"
#include "DrawcallLimitFix/Diagnostics/PlayerParity.h"
#include "DrawcallLimitFix/Diagnostics/Reports/FrameSummary.h"
#include "DrawcallLimitFix/Diagnostics/TelemetryProfile.h"
#include "DrawcallLimitFix/Diagnostics/TestHarness.h"
#include "DrawcallLimitFix/Features/Reflection/ReflectionFaces.h"
#include "EnginePorts/Skeleton/Skeleton.h"
#include "Features/DrawcallLimitFix/Features/FeatureList.h"
#include "Features/DrawcallLimitFix/Features/HiddenNodes/HiddenNodes.h"
#include "Features/DrawcallLimitFix/Features/LocalLights/LocalShadowLights.h"
#include "Features/DrawcallLimitFix/Features/MenuViews/MenuScenes.h"
#include "Features/DrawcallLimitFix/Features/MenuViews/MenuViews.h"
#include "Features/DrawcallLimitFix/Features/RayScene/RayScene.h"
#include "Features/DrawcallLimitFix/Features/Shadows/Native/NativeCasters.h"
#include "Features/DrawcallLimitFix/Features/Water/Port/WaterPort.h"
#include "Features/DrawcallLimitFix/Integrations/IntegrationList.h"
#include "Features/DrawcallLimitFix/Native/RenderDepth.h"
#include "Features/DrawcallLimitFix/Schedule/Schedule.h"
#include "Features/Skylighting.h"
#include "HangWatchdog.h"
#include "I18n/I18n.h"
#include "Menu.h"
#include "Menu/CaptureControls.h"
#include "RemoteControl/GpuCounters.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/Frame/FrameDriver.h"
#include "RenderGraph/Frame/Variables.h"
#include "RenderGraph/Native/Native.h"
#include "RenderGraph/Native/RenderScene.h"
#include "RenderGraph/Native/SceneClient.h"
#include "RenderGraph/Native/WaterEffects.h"
#include "SceneRenderer/Api/MaterialWrites.h"
#include "SceneRenderer/EngineAccess/Capture/SceneEvents.h"
#include "SceneRenderer/EngineAccess/Capture/SceneWriter.h"
#include "SceneRenderer/EngineAccess/EngineAccess.h"
#include "SceneRenderer/EngineAccess/HookSites.h"
#include "SceneRenderer/EngineAccess/RenderThreadBudget.h"
#include "SceneRenderer/Extensions/Registry.h"
#include "SceneRenderer/Extensions/ShadowViews.h"
#include "SceneRenderer/Extensions/Views.h"
#include "SceneRenderer/Gpu/BuildExecutor.h"
#include "SceneRenderer/Gpu/Pipelines/DeclaredTargets.h"
#include "SceneRenderer/Gpu/Pipelines/DrawPipelines.h"
#include "SceneRenderer/Gpu/Pipelines/FoliageVisibility.h"
#include "SceneRenderer/Gpu/ScenePublish.h"
#include "SceneRenderer/Gpu/SetupPrograms.h"
#include "SceneRenderer/Gpu/WriterPublish.h"
#include "SceneRenderer/Handoff/EntryOwnership.h"
#include "SceneRenderer/Render/CameraCuts.h"
#include "SceneRenderer/Render/Epochs/GraphConditions.h"
#include "SceneRenderer/Render/FrameTicket.h"
#include "SceneRenderer/Runtime/SceneScheduler.h"
#include "SceneRenderer/Shading/MaterialSources.h"
#include "SceneRenderer/Shading/MaterialWrites.h"
#include "ShaderCache.h"
#include "Utils/FileSystem.h"
#include "Utils/NativeHooks.h"
#include "Utils/VersionedRelocation.h"

#include "RenderGraph/MemoryWindow.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "RenderGraph/ScheduleWindow.h"
#include "SceneRenderer/EngineAccess/Capture/SceneTracker.h"
#include "SceneRenderer/EngineAccess/Family/EngineDrawFamily.h"
#include "SceneRenderer/EngineAccess/Family/EngineDrawProgram.h"
#include "SceneRenderer/Gpu/Pipelines/ShaderPrograms.h"
#include "SceneRenderer/Handoff/ShadowViews.h"
#include "SceneRenderer/Render/Direct/Sites.h"
#include "SceneRenderer/Render/FrameDriver.h"
#include "SceneRenderer/Render/IndirectDraws.h"
#include "SceneRenderer/Render/LoadHold.h"
#include "SceneRenderer/Render/Snapshot/ViewBatches.h"
#include "SceneRenderer/Scene/Coordinator/Coordinator.h"
#include "SceneRenderer/Scene/FrameView/FrameView.h"
#include "SceneRenderer/Settings/Switches.h"
#include "SceneRenderer/Settings/Toggles.h"
#include "SceneRenderer/Shading/LightingDescriptors.h"
#include "State.h"

#include "SceneRenderer/EngineAccess/Capture/LoadedCapture.h"

#include <ORGModuleServices/BackingPool.h>

#include <numeric>

namespace
{
	// The render graph's frame and CS's frame call DCLF through these, set before any frame runs.
	[[maybe_unused]] const bool clientHooksSet = [] {
		RenderGraph::Frame::Driver::wantsWideBackground = [] {
			return globals::features::drawcallLimitFix.loaded && globals::features::drawcallLimitFix.WantsWideBackground();
		};
		RenderGraph::Engine::Native::sceneClient = {
			.gameHalfStart = [] { globals::features::drawcallLimitFix.OnNativeGameHalfStart(); },
			.gameTicket = [] { return globals::features::drawcallLimitFix.NativeGameTicket(); },
			.gameHalfEnd = [] { globals::features::drawcallLimitFix.OnNativeGameHalfEnd(); },
			.capturePlainLights = [](const Snapshot::FrameSnapshot& a_snapshot) -> std::shared_ptr<const void> {
				return DCLF::LocalShadowLights::CapturePlainLights(&a_snapshot);
			},
			.adoptPlainLights = [](std::shared_ptr<const void> a_lights) { DCLF::LocalShadowLights::AdoptPlainLights(std::static_pointer_cast<const DCLF::PlainLights>(std::move(a_lights))); },
			.beginRenderHalf = [] { globals::features::drawcallLimitFix.BeginNativeRenderHalf(); },
			.depthPassDrawn = [] { globals::features::drawcallLimitFix.DepthPassDrawn(); },
			.ticketSuperseded = [](const std::shared_ptr<const void>& a_old, const std::shared_ptr<const void>& a_fresh) { globals::features::drawcallLimitFix.NativeTicketSuperseded(a_old, a_fresh); },
			.expectTicket = [](std::shared_ptr<const void> a_ticket) { globals::features::drawcallLimitFix.ExpectNativeTicket(std::move(a_ticket)); },
			.epochsRun = [] { return SceneRenderer::EpochsRun(); },
			.drawsShadowViews = [] { return SceneRenderer::ShadowViews::Get().DclfDraws(); },
		};
		return true;
	}();
}

void DrawcallLimitFix::PostLoad()
{
	// SceneWriterFramework's election. Without CS's, the engine's stores stay unpatched unless another plugin's SWF elects.
	SceneRenderer::SceneWriter::Elect();
}

namespace
{
	/** @brief The main menu opening ends the world, as a quit to it does: DCLF lets go of its last world scene. */
	class MainMenuSink final : public RE::BSTEventSink<RE::MenuOpenCloseEvent>
	{
	public:
		RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent* a_event, RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override
		{
			if (a_event && a_event->opening && a_event->menuName == RE::MainMenu::MENU_NAME) {
				// Loads captured and not attached hold references on their 3D, and no world update attaches or expires them now.
				SceneRenderer::LoadedCapture::Clear();
				SceneRenderer::FrameDriver::Get().LeaveWorld();
			}
			return RE::BSEventNotifyControl::kContinue;
		}
	};
}

void DrawcallLimitFix::DataLoaded()
{
	if (auto* ui = RE::UI::GetSingleton()) {
		static MainMenuSink sink;
		ui->GetEventSource<RE::MenuOpenCloseEvent>()->AddEventSink(&sink);
	}
	SceneRenderer::SceneWriter::CheckIntegrity();
	SceneRenderer::DeclaredTargets::InitShadows();
	DCLF::Features::HiddenNodes::InstallHairVisibility();
}

void DrawcallLimitFix::GameReset()
{
	SceneRenderer::LoadedCapture::Clear();
	// The old scene goes before the new world's cells come.
	SceneRenderer::FrameDriver::Get().LeaveWorld();
}

void DrawcallLimitFix::PreparePipelineStages()
{
	if (installed && RenderGraphRuntime::Get().IsActive())
		SceneRenderer::DrawPipelines::Get().PrepareStages();
}

void DrawcallLimitFix::StartPipelinePrecompile()
{
	if (!RenderGraphRuntime::Get().IsActive())
		return;
	// The shadow keys need the shadow map format and the Utility shader, which exist once the data has loaded.
	SceneRenderer::DeclaredTargets::InitShadows();
	SceneRenderer::DrawPipelines::Get().StartPrecompile();
}

DrawcallLimitFix::PipelinePrecompileProgress DrawcallLimitFix::GetPipelinePrecompileProgress() const
{
	if (!installed)
		return {};
	const auto progress = SceneRenderer::DrawPipelines::Get().GetPrecompileProgress();
	return { progress.pending, progress.total, progress.finished, progress.preparing, progress.stages, progress.stagesFinished };
}

DrawcallLimitFix::PlayPipelineProgress DrawcallLimitFix::GetPlayPipelineProgress() const
{
	if (!installed)
		return {};
	const auto progress = SceneRenderer::GetForegroundBuildProgress();
	return { progress.active, progress.total, progress.finished, progress.seconds };
}

SceneRenderer::Api::RaySceneAccess DrawcallLimitFix::GetRayScene()
{
	return DCLF::Features::RayScene::Access();
}

DrawcallLimitFix::PluginLocalMaps DrawcallLimitFix::GetPluginLocalMaps()
{
	const auto counts = DCLF::Features::MenuViews::Scenes::Native::PluginLocalMapCounts();
	return { counts.asked, counts.drawn };
}

DrawcallLimitFix::DrawCounts DrawcallLimitFix::GetDrawCounts()
{
	using SceneRenderer::Direct::ViewType;
	const auto& drawn = SceneRenderer::Direct::LastDrawn();
	const auto of = [&](ViewType a_view) { return drawn[static_cast<std::size_t>(a_view)]; };
	DrawCounts counts{ .main = of(ViewType::Main), .decals = of(ViewType::Decal), .forward = of(ViewType::Forward), .refraction = of(ViewType::Refraction), .water = of(ViewType::Water) };
	if (SceneRenderer::Draws::CpuPipelineForCell(SceneRenderer::ActiveToggles(), RenderGraph::Frame::Vars::Adopted(RenderGraph::Frame::Vars::Interior()))) {
		counts.sunShadows = of(ViewType::Sun);
		counts.localShadows = of(ViewType::Spot) + of(ViewType::Point);
		const auto sets = std::span(drawn).subspan(static_cast<std::size_t>(ViewType::ViewSetFirst), SceneRenderer::Api::kMaxViewSets);
		counts.otherViews = std::accumulate(sets.begin(), sets.end(), of(ViewType::SkyOccluder) + of(ViewType::PrecipOccluder));
	} else {
		const auto& stats = SceneRenderer::IndirectDraws::Get().GetStats();
		counts.main = stats.cullDrawn;
		counts.decals = stats.decalsDrawn;
	}
	return counts;
}

bool DrawcallLimitFix::LoadHeld() const
{
	return installed && SceneRenderer::LoadHold::Active();
}

bool DrawcallLimitFix::WantsWideBackground() const
{
	return installed && (SceneRenderer::LoadHold::PresentsHeld() || SceneRenderer::GetForegroundBuildProgress().active);
}

namespace
{
	void DrawSceneWriterPanel()
	{
		if (!ImGui::TreeNodeEx(T("feature.dclf.scene_writer.title", "Scene writer framework")))
			return;
		ImGui::TextWrapped(T("feature.dclf.scene_writer.provider", "Provider: %s"), SceneRenderer::SceneWriter::ProviderLine().c_str());
		ImGui::TextWrapped(T("feature.dclf.scene_writer.families", "Hook families: %s"), SceneRenderer::SceneWriter::CapsLine().c_str());
		const auto& changes = SceneRenderer::SceneWriter::IntegrityChanges();
		if (!SceneRenderer::SceneWriter::IntegrityChecked())
			ImGui::TextUnformatted(T("feature.dclf.scene_writer.integrity_pending", "Integrity: not checked yet (it runs once the game's data has loaded)."));
		else if (changes.empty())
			ImGui::TextUnformatted(T("feature.dclf.scene_writer.integrity_ok", "Integrity: every patch is as installed."));
		else {
			ImGui::TextWrapped(T("feature.dclf.scene_writer.integrity_changed",
								   "Integrity: %zu patch(es) rewritten by another plugin after install. A later hook that calls on still reaches SWF's; "
								   "one that does not hides those writes from DCLF."),
				changes.size());
			for (const auto& change : changes)
				ImGui::BulletText(T("feature.dclf.scene_writer.integrity_change", "%s +0x%x: now leads to %s"), change.family.c_str(), change.offset, change.module.empty() ? T("feature.dclf.scene_writer.no_module", "no module") : change.module.c_str());
		}
		ImGui::TreePop();
	}
}

void DrawcallLimitFix::PostPostLoad()
{
	SceneRenderer::SceneWriter::Connect();
	// Checked before any hook is written. Optional sites warn and skip at their own install.
	if (const auto missing = SceneRenderer::SceneWriter::MissingReason(); !missing.empty())
		RenderGraph::Engine::Native::RequireDclf(missing);
	Hooks::Preflight();
	SceneRenderer::Extensions::PreflightFeatures(DCLF::Features::List());
	if (const auto conflicts = SceneRenderer::HookSites::Conflicts(); !conflicts.empty())
		RenderGraph::Engine::Native::RequireDclf(fmt::format("its hooks conflict with another plugin's ({})", conflicts));
	logger::info("[DCLF] hook preflight: {} sites checked, no conflicts", SceneRenderer::HookSites::Checked());
	// Declaring the engine's targets asks for the device's support, so this goes first.
	SceneRenderer::FoliageVisibility::Plan();
	SceneRenderer::SceneTracker::Get().Install();
	SceneRenderer::Scene::InstallSceneEvents();
	SceneRenderer::LoadHold::Install();
	// These must go in before DCLF's own engine side reads what they change, and before DCLF's threads start.
	SceneRenderer::Extensions::InstallEarlyHooks(DCLF::Features::List());
	DCLF::Diagnostics::Install();
	SceneRenderer::MaterialWrites::Install();
	// Built now, so the render thread's first frame does not pay for it.
	(void)SceneRenderer::MaterialSources::FramePSFloats();
	(void)SceneRenderer::MaterialSources::FrameVSFloats();
	SceneRenderer::EntryOwnership::Get().Install();
	// Registered before DCLF's threads start and read-only after.
	SceneRenderer::Extensions::InstallFeatures(DCLF::Features::List(), DCLF::Integrations::List(), DCLF::Schedule::Frame());
	// Both before the render graph initializes, which turns the scene's segments into lane-only build epochs.
	SceneRenderer::RegisterSceneSource();
	{
		const auto& orders = SceneRenderer::Extensions::ScheduledFrameOrders();
		RenderGraphRuntime::ConfigureFrame({ orders.epochOrder, orders.revisionEpochs });
	}
	// Starts DCLF's threads and state graph.
	(void)SceneRenderer::SceneScheduler::Graph();
	Hooks::Install();
	installed = true;
	DCLF::RegisterTestCommands();
	// Every toggle is seeded by now.
	ApplySavedSettings();
	// The pump's passes only apply events until the first frame runs DCLF.
	SceneRenderer::Scene::Coordinator::Get().SetScenePassMode(false);
	SceneRenderer::Scene::Coordinator::Get().StartScenePump();
	// Logged always, since a silent log looks the same as a switch that never reached the game.
	logger::info("[DCLF] switches: {}", SceneRenderer::SwitchSummary());
	if (const auto reduced = SceneRenderer::ReducedFeatures(); reduced.empty())
		logger::info("[DCLF] featureset: full (every feature on)");
	else
		logger::warn("[DCLF] featureset: REDUCED by {}; this run does not exercise DCLF's full featureset", reduced);
	// A hook can pass the preflight and still fail to attach.
	if (const auto failed = SceneRenderer::HookSites::Conflicts(); !failed.empty())
		RenderGraph::Engine::Native::RequireDclf(fmt::format("its hooks did not all install ({})", failed));
}

void DrawcallLimitFix::SetupResources()
{
	auto& graph = RenderGraphRuntime::Get();
	if (graph.IsActive())
		SceneRenderer::ShaderPrograms::Get().StartPrecompile();
	// The hooks went in before any device existed, so its support is checked here.
	if (!graph.Host())
		RenderGraph::Engine::Native::RequireDclf("the render graph has no host");
	if (!SceneRenderer::DrawPipelines::Get().Enabled())
		RenderGraph::Engine::Native::RequireDclf(
			"the GPU or driver lacks the indirect pipelines DCLF draws with (see the [DCLF] Indirect pipelines line)");
	// CS's setup join builds these before the first frame.
	SceneRenderer::SetupPrograms::Queue();
}

void DrawcallLimitFix::BeforePresent()
{
	SceneRenderer::FrameDriver::Get().BeforePresent();
}

void DrawcallLimitFix::Reset()
{
	DCLF::Diagnostics::TelemetryFrame();
	// At every Present, menus included: the coordinator's queues hold references to attached subtrees and must not grow while no world is drawn.
	{
		SceneRenderer::RenderThreadBudget::Hook budget(SceneRenderer::RenderThreadBudget::Site::Present);
		SceneRenderer::FrameDriver::Get().EndFrame();
	}
	SceneRenderer::RenderThreadBudget::Get().EndFrame();
}

Feature::BootToggleLock DrawcallLimitFix::GetBootToggleLock() const
{
	return { T("feature.dclf.graph_mode_locked", "Locked by the render graph"),
		T("feature.dclf.graph_mode_locked_tooltip",
			"The render graph draws the world through Drawcall Limit Fix, so it cannot be turned off.") };
}

void DrawcallLimitFix::Hooks::Main_Update_Entry::thunk(void* a_stages)
{
	NativeHooks::Fired<Main_Update_Entry>();
	func(a_stages);
	SceneRenderer::EntryOwnership::Get().AtUpdateEntry();
	SceneRenderer::Scene::FrameView::Get().DropLeftWorldDeltas();
}

std::int64_t DrawcallLimitFix::Hooks::Main_Draw_Early::thunk(void*)
{
	NativeHooks::Fired<Main_Draw_Early>();
	// The capture ran Main::SetupSunAndSky's game half and queued water work (Native/WaterEffects.h), which is drawn here because nothing
	// draws between this point and Main::Draw's RenderWaterEffects call. In a routed update's game half (Native::Scene::PrepareFrame) only
	// DCLF's ticket is made, and the rest runs at the render's start (Native::Scene::RecordFrame).
	namespace Water = RenderGraph::Engine::Native::WaterEffects;
	if (RenderGraph::Engine::Native::Scene::InGameHalf()) {
		SceneRenderer::FrameDriver::Get().SceneGameStart();
	} else {
		globals::features::drawcallLimitFix.BeginSceneFrame();
		Water::Render();
	}
	return static_cast<std::int64_t>(Water::SunAndSkyResult());
}

void DrawcallLimitFix::BeginSceneFrame()
{
	SceneRenderer::RenderThreadBudget::Hook budget(SceneRenderer::RenderThreadBudget::Site::SceneFrame);
	WatchScenePump();
	SceneRenderer::FrameDriver::Get().SceneFrameStart();
}

void DrawcallLimitFix::WatchScenePump()
{
	// A pass for a game frame's inputs ends a frame or two after they are posted. The lag is measured from the newest posted step, not the
	// render's: a repeated render (while the game is paused or unfocused) takes a scene step of its own but posts nothing, so it owes no pass.
	// The bound leaves room for a slow pass at a load, and the clock leaves out the time the PC slept.
	constexpr std::uint64_t kLagMs = 30'000;
	const auto frame = SceneRenderer::Scene::FrameView::Get().PostedStep();
	const auto done = SceneRenderer::IndirectDraws::Get().ScenePassDoneFrame();
	std::string reason;
	if (frame > done) {
		const auto now = HangWatchdog::AwakeMs();
		if (!std::exchange(pumpLagging, true) || std::exchange(pumpLagDone, done) != done)
			pumpLagSince = now;
		else if (now - pumpLagSince > kLagMs)
			reason = fmt::format("no scene pass has ended for {:.0f} s (the last for frame {}, inputs posted for frame {})", static_cast<double>(now - pumpLagSince) / 1000.0, done, frame);
	} else
		pumpLagging = false;
	if (reason.empty())
		return;
	// The hang report shows whether a pass is stuck, the lane lost its wake or no worker ran it.
	logger::error("[DCLF] {}", reason);
	const auto pump = SceneRenderer::Scene::Coordinator::Get().DescribeScenePump();
	logger::error("[DCLF] {}", pump.text);
	HangWatchdog::WriteReport(fmt::format("DCLF: {}", reason), pump.passThread);
	RenderGraph::Fatal("Drawcall Limit Fix", fmt::format("{}. The world is drawn through DCLF alone, so it cannot switch off", reason));
}

void DrawcallLimitFix::BeforeShadowMaps()
{
	SceneRenderer::RenderThreadBudget::Hook budget(SceneRenderer::RenderThreadBudget::Site::BeforeShadowMaps);
	// Before anything reads the shadow view list.
	DCLF::Features::Shadows::Native::AdoptShadowViews();
	SceneRenderer::FrameDriver::Get().BeforeShadowMaps();
}

void DrawcallLimitFix::AfterShadowMaps()
{
	SceneRenderer::RenderThreadBudget::Hook budget(SceneRenderer::RenderThreadBudget::Site::AfterShadowMaps);
	SceneRenderer::FrameDriver::Get().AfterShadowMaps();
}

void DrawcallLimitFix::EarlyPrepass()
{
	SceneRenderer::RenderThreadBudget::Hook budget(SceneRenderer::RenderThreadBudget::Site::EarlyPrepass);
	SceneRenderer::FrameDriver::Get().EarlyPrepass();
}

bool DrawcallLimitFix::OcclusionReady(OcclusionMap a_map)
{
	SceneRenderer::RenderThreadBudget::Hook budget(SceneRenderer::RenderThreadBudget::Site::Occlusion);
	static_assert(kSkyOcclusion == static_cast<std::uint32_t>(SceneRenderer::Api::OcclusionMap::Sky) &&
				  kPrecipitationOcclusion == static_cast<std::uint32_t>(SceneRenderer::Api::OcclusionMap::Precipitation));
	return SceneRenderer::FrameDriver::Get().OcclusionReady(a_map);
}

bool DrawcallLimitFix::OcclusionDrawn(OcclusionMap a_map)
{
	SceneRenderer::RenderThreadBudget::Hook budget(SceneRenderer::RenderThreadBudget::Site::Occlusion);
	return SceneRenderer::FrameDriver::Get().OcclusionDrawn(a_map);
}

void DrawcallLimitFix::OcclusionView(OcclusionMap a_map)
{
	SceneRenderer::RenderThreadBudget::Hook budget(SceneRenderer::RenderThreadBudget::Site::Occlusion);
	const auto& map = SceneRenderer::Extensions::OcclusionMapOf(a_map);
	if (!map.camera)
		return;
	SceneRenderer::Api::OcclusionCamera camera;
	map.camera(camera);
	if (!camera.valid)
		return;
	SceneRenderer::IndirectDraws::Get().OcclusionView(a_map, camera.world, camera.frustum, camera.port);
}

namespace
{
	/** @brief Whether the engine would render the precipitation mask this update, from the capture. */
	bool EngineMask()
	{
		const auto* block = Snapshot::PrecipitationOcclusion::Current();
		return block && block->engineMask && block->mask.valid;
	}
}

void DrawcallLimitFix::RenderPrecipitationAtShadowMaps()
{
	// Skylighting sets up the maps itself.
	if (globals::features::skylighting.loaded)
		return;
	// The capture has placed the mask's camera and set the rain emitter's projection.
	if (EngineMask() && OcclusionReady(kPrecipitationOcclusion))
		OcclusionView(kPrecipitationOcclusion);
}

void DrawcallLimitFix::Hooks::Main_Precipitation_RenderOcclusion::thunk()
{
	NativeHooks::Fired<Main_Precipitation_RenderOcclusion>();
	if (EngineMask())
		(void)globals::features::drawcallLimitFix.OcclusionDrawn(kPrecipitationOcclusion);
}

void DrawcallLimitFix::Prepass()
{
	SceneRenderer::RenderThreadBudget::Hook budget(SceneRenderer::RenderThreadBudget::Site::Prepass);
	SceneRenderer::FrameDriver::Get().Prepass();
}

void DrawcallLimitFix::Hooks::Main_RenderDepth::thunk(bool a_firstPerson, bool a_a2)
{
	NativeHooks::Fired<Main_RenderDepth>();
	const RenderGraph::Engine::Skeleton::DepthPassScope scope;
	RenderGraph::Engine::Native::RenderDepth(a_firstPerson, a_a2);
}

void DrawcallLimitFix::DepthPassDrawn()
{
	SceneRenderer::RenderThreadBudget::Hook budget(SceneRenderer::RenderThreadBudget::Site::ZPrepass);
	// The world camera is still current, and the kPOST_ZPREPASS_COPY at the end of the pass will include DCLF's objects.
	SceneRenderer::FrameDriver::Get().DepthCommitted();
}

namespace
{
	std::uintptr_t DepthPassSite() { return REL::RelocationID(35560, 36559).address() + Util::VersionedRelocation::Select(0x395, 0x395, 0x3B3); }
	std::uintptr_t ScenePhaseSite() { return REL::RelocationID(35560, 36559).address() + 0xD3; }
	std::uintptr_t PrecipitationMaskSite() { return REL::RelocationID(35560, 36559).address() + Util::VersionedRelocation::Select(0x3A1, 0x3A1, 0x3BF); }
}

void DrawcallLimitFix::Hooks::Preflight()
{
	// DCLF's thunks never call on, so a hook another plugin put at one of these calls is skipped with it.
	SceneRenderer::HookSites::RequireSkippingCall("Main::Draw's depth pass call", DepthPassSite(), "while CS draws the game");
	SceneRenderer::HookSites::RequireSkippingCall("Main::Draw's first call", ScenePhaseSite(), "while CS draws the game");
	// Skylighting takes the mask's call itself.
	if (!globals::features::skylighting.loaded)
		SceneRenderer::HookSites::RequireSkippingCall("Main::Draw's precipitation mask call", PrecipitationMaskSite(), "while CS draws the game");
}

void DrawcallLimitFix::Hooks::Install()
{
	stl::write_thunk_call<Main_RenderDepth>(DepthPassSite());
	stl::write_thunk_call<Main_Draw_Early>(ScenePhaseSite());
	NativeHooks::Reached<Main_RenderDepth, Main_Draw_Early, Main_Update_Entry>();
	logger::info("[DCLF] scene phase hook installed on Main::Draw");
	// A detour on the function, so that a plugin's hook on the call itself (ShadowBoost's, or .NET Script Framework's frame event, which
	// rewrites the call into a jump) stays outside it.
	// Without this hook nothing takes the decoder's write lists, which stalls the retirement chain and keeps every released engine reference.
	stl::detour_thunk<Main_Update_Entry>(REL::Offset(SceneRenderer::Engine::Address::kStagesReset).address());
	if (!Main_Update_Entry::func.address())
		RenderGraph::Fatal("Drawcall Limit Fix", "Main::Update's first call's function could not be detoured");
	if (!globals::features::skylighting.loaded) {
		stl::write_thunk_call<Main_Precipitation_RenderOcclusion>(PrecipitationMaskSite());
		NativeHooks::Reached<Main_Precipitation_RenderOcclusion>();
		logger::info("[DCLF] precipitation mask hook installed on Main::Draw (without Skylighting)");
	}
	// The game update is over at its capture, so a detach still waiting for a re-attach is a removal.
	Snapshot::RegisterCapture([](Snapshot::Builder&) { SceneRenderer::SceneTracker::Get().PushHeldDetaches(); });
	// The water port's game values, after the water update the capture ran.
	Snapshot::RegisterCapture(&DCLF::Features::Water::Port::CaptureGame);
}

void DrawcallLimitFix::OnNativeGameHalfStart()
{
	SceneRenderer::FrameDriver::Get().GameHalfStart();
}

void DrawcallLimitFix::ExpectNativeTicket(std::shared_ptr<const void> a_ticket)
{
	SceneRenderer::FrameDriver::Get().ExpectTicket(std::static_pointer_cast<const SceneRenderer::FrameTicket>(std::move(a_ticket)));
}

void DrawcallLimitFix::BeginNativeRenderHalf()
{
	SceneRenderer::RenderThreadBudget::Hook budget(SceneRenderer::RenderThreadBudget::Site::SceneFrame);
	WatchScenePump();
	SceneRenderer::FrameDriver::Get().SceneRenderStart();
	SceneRenderer::CameraCuts::NoteDrawn();
}

std::shared_ptr<const void> DrawcallLimitFix::NativeGameTicket() const
{
	return SceneRenderer::FrameDriver::Get().GameTicket();
}

void DrawcallLimitFix::NativeTicketSuperseded(const std::shared_ptr<const void>& a_old, const std::shared_ptr<const void>& a_fresh)
{
	if (a_old)
		SceneRenderer::FrameDriver::Get().TicketSuperseded(*static_cast<const SceneRenderer::FrameTicket*>(a_old.get()), static_cast<const SceneRenderer::FrameTicket*>(a_fresh.get()));
}

void DrawcallLimitFix::OnNativeGameHalfEnd()
{
	SceneRenderer::FrameDriver::Get().GameHalfEnd();
}

void DrawcallLimitFix::BeforeOpaquePass()
{
	SceneRenderer::RenderThreadBudget::Hook budget(SceneRenderer::RenderThreadBudget::Site::BeforeOpaque);
	SceneRenderer::FrameDriver::Get().BeforeOpaquePass();
}

void DrawcallLimitFix::AfterOpaquePass()
{
	SceneRenderer::RenderThreadBudget::Hook budget(SceneRenderer::RenderThreadBudget::Site::AfterOpaque);
	SceneRenderer::FrameDriver::Get().AfterOpaquePass();
}

void DrawcallLimitFix::DrawMembranes()
{
	DCLF::Features::MenuViews::DrawWorldMembranes();
}

#define I18N_KEY_PREFIX "feature.dclf."
namespace
{
	/** @brief The rule violations a release build kept running past (Frame::Driver::ViolationWarnings), until the game exits. */
	void DrawViolationWarning()
	{
		const auto kinds = RenderGraph::Frame::Driver::ViolationWarnings();
		if (kinds.empty())
			return;
		std::string list;
		for (const auto& kind : kinds)
			list += fmt::format("{}{}", list.empty() ? "" : ", ", kind);
		const auto folder = logger::log_directory();
		const auto& theme = Menu::GetSingleton()->GetTheme();
		ImGui::PushTextWrapPos(0.0f);
		ImGui::TextColored(theme.StatusPalette.Warning, "%s",
			T(TKEY("violation_title"), "Community Shaders found a rendering error and kept the game running. Some effects may be missing until you restart."));
		ImGui::TextColored(theme.StatusPalette.Warning, "%s",
			I18n::GetSingleton()->Format(TKEY("violation_kinds"), { { "kinds", list } }, "Error: {kinds}").c_str());
		ImGui::TextColored(theme.StatusPalette.Warning, "%s",
			I18n::GetSingleton()
				->Format(TKEY("violation_logs"), { { "folder", folder ? Util::PathHelpers::ToUtf8(*folder) : std::string() } },
					"Please send your logs to the Community Shaders developers: CommunityShaders.log, which also holds the DCLF log, from the SKSE "
					"log folder ({folder}). This warning stays until you exit the game.")
				.c_str());
		ImGui::PopTextWrapPos();
		ImGui::Separator();
	}
}
#undef I18N_KEY_PREFIX

void DrawcallLimitFix::DrawSettings()
{
	DrawViolationWarning();
	const auto drawTools = [] {
		if (Util::Button(T("feature.dclf.tools.reload_shaders", "Reload shaders")))
			RenderGraphRuntime::RequestShaderReload();
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted(T("feature.dclf.tools.reload_shaders_tooltip",
				"Builds every live render graph pipeline (DCLF's graphics pipelines, every compute program) again from Data/Shaders as it is now. The "
				"current pipelines draw until every graph is built again with the new ones; one that fails to compile keeps its previous "
				"pipeline (the log names the error)."));
		ImGui::SameLine();
		if (Util::Button(T("feature.dclf.tools.schedule", "Render graph schedule")))
			RenderGraphSchedule::OpenWindow();
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted(T("feature.dclf.tools.schedule_tooltip",
				"Opens the persistent schedule inspector: each executable's batches per queue, their passes, the barriers before each pass and "
				"every cross-queue wait with its cause. The graph traces its schedule while the window is open."));
		ImGui::SameLine();
		if (Util::Button(T("feature.dclf.tools.vram", "VRAM attribution")))
			RenderGraphMemory::OpenWindow();
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted(T("feature.dclf.tools.vram_tooltip",
				"Opens VRAM attribution: every render graph resource (DCLF's tables, pools and targets among them) "
				"with its owner and the size of its allocation, reconciled against the driver's heap usage."));
	};
	// First, because a problem report needs it.
	CaptureControls::DrawLink();
	DCLF::Diagnostics::PlayerParity::DrawPanel();
	DrawSceneWriterPanel();
	// An edit takes effect with the revision that carries it.
	auto toggles = SceneRenderer::Toggles::Get().Requested();
	if (ImGui::TreeNodeEx(T("feature.dclf.draws.title", "How DCLF draws"), ImGuiTreeNodeFlags_DefaultOpen)) {
		ImGui::TextWrapped("%s", T("feature.dclf.draws.intro", "Each takes effect at the next frame, and Save Settings keeps it."));
		int cull = std::to_underlying(toggles.cullMode);
		const char* const cullModes[] = { T("feature.dclf.draws.culling_off", "Off"), T("feature.dclf.draws.culling_frustum", "Frustum"),
			T("feature.dclf.draws.culling_occlusion", "Frustum and occlusion") };
		if (ImGui::Combo(T("feature.dclf.draws.gpu_culling", "GPU culling"), &cull, cullModes, static_cast<int>(std::size(cullModes))))
			toggles.cullMode = static_cast<SceneRenderer::CullMode>(cull);
		int pipeline = static_cast<int>(toggles.pipeline);
		const char* const pipelines[] = { T("feature.dclf.draws.pipeline_auto", "Auto"), T("feature.dclf.draws.pipeline_gpu", "GPU-driven"),
			T("feature.dclf.draws.pipeline_cpu", "CPU-driven") };
		if (ImGui::Combo(T("feature.dclf.draws.pipeline", "Pipeline"), &pipeline, pipelines, static_cast<int>(std::size(pipelines))))
			toggles.pipeline = static_cast<SceneRenderer::Pipeline>(pipeline);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted(T("feature.dclf.draws.pipeline_tooltip",
				"GPU-driven: the draws culled and recorded on the GPU. CPU-driven: culled on DCLF's worker threads and drawn with direct draws "
				"recorded into the frame's command lists. Auto draws exteriors GPU-driven and interiors CPU-driven. Takes "
				"effect at the next graph build (entering or leaving an interior builds it); Save Settings keeps it (CS_DCLF_PIPELINE seeds it)."));
		ImGui::Text(SceneRenderer::Draws::AttachedGraphConditions().cpuPipeline ? T("feature.dclf.draws.now_cpu", "Now: CPU-driven (%s)") : T("feature.dclf.draws.now_gpu", "Now: GPU-driven (%s)"),
			SceneRenderer::Draws::AttachedGraphConditions().interior ? T("feature.dclf.draws.interior", "interior") : T("feature.dclf.draws.exterior", "exterior"));
		if (SceneRenderer::Draws::GpuPipelineSupported() == SceneRenderer::Draws::GpuPipelineSupport::None)
			ImGui::TextWrapped("%s", T("feature.dclf.draws.cpu_forced", "This GPU or driver has no counted indirect draws: every cell draws CPU-driven."));
		ImGui::Checkbox(T("feature.dclf.draws.plain_snow_sparkle", "Sparkle on plain snow layers"), &toggles.plainSnowSparkle);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::TextUnformatted(T("feature.dclf.draws.plain_snow_sparkle_tooltip",
				"Glacier and ice snow layers carry a material without sparkle values, so the engine reads whatever memory follows it (in practice no "
				"sparkle). On: DCLF gives them the snow material's default sparkle. Off: no sparkle."));
			const auto name = SceneRenderer::SwitchName(SceneRenderer::Switch::PlainSnowSparkle);
			const auto& seed = SceneRenderer::SwitchValue(SceneRenderer::Switch::PlainSnowSparkle);
			ImGui::TextDisabled("%.*s%s", static_cast<int>(name.size()), name.data(), seed.empty() ? "" : fmt::format(" = {} (set: it seeds this toggle, not the saved setting)", seed).c_str());
		}
		// Committing the same set does nothing.
		SceneRenderer::Toggles::Get().Commit(toggles, "menu");
		ImGui::TreePop();
	}
	if (!ImGui::TreeNodeEx(T("feature.dclf.advanced", "Advanced")))
		return;
	drawTools();
	if (ImGui::TreeNodeEx(T("feature.dclf.this_frame", "This frame"), ImGuiTreeNodeFlags_DefaultOpen)) {
		// The first line, the active toggles, is long.
		const auto lines = DCLF::Reports::FrameSummary();
		for (std::size_t i = 0; i < lines.size(); ++i) {
			if (i == 0)
				ImGui::TextWrapped("%s", lines[i].c_str());
			else
				ImGui::TextUnformatted(lines[i].c_str());
		}
		ImGui::TreePop();
	}
	ImGui::TreePop();
}

namespace
{
	/**
	 * @brief Every setting SaveSettings writes, at the code's default. The seeded toggles won't do: State asks before DCLF installs, and a
	 * switch may have set them for this run.
	 */
	json DefaultSettings()
	{
		const SceneRenderer::ToggleSet defaults;
		json toggles = json::object();
		toggles[std::string(SceneRenderer::kPlainSnowSparkleName)] = defaults.plainSnowSparkle;
		json settings = json::object();
		settings["Toggles"] = std::move(toggles);
		settings["CullMode"] = std::to_underlying(defaults.cullMode);
		settings["Pipeline"] = std::string(SceneRenderer::PipelineName(defaults.pipeline));
		if constexpr (DCLF::Diagnostics::PlayerParity::kBuilt)
			settings["CompatibilityMonitor"] = false;
		return settings;
	}
}

void DrawcallLimitFix::SaveSettings(json& o_json)
{
	// There are no toggles to read yet.
	if (!installed) {
		o_json = savedSettings.is_null() ? DefaultSettings() : savedSettings;
		return;
	}
	const auto requested = SceneRenderer::Toggles::Get().Requested();
	const auto& seeded = SceneRenderer::Toggles::Get().Seeded();
	const json saved = savedSettings.is_object() ? savedSettings : json::object();
	// A value that only a set switch gave isn't the user's choice, so what they saved before stays.
	const auto write = [](json& o_to, const json& a_saved, const std::string& a_key, SceneRenderer::Switch a_switch, bool a_seeded, json a_value) {
		if (!a_seeded || SceneRenderer::SwitchValue(a_switch).empty())
			o_to[a_key] = std::move(a_value);
		else if (const auto kept = a_saved.find(a_key); kept != a_saved.end())
			o_to[a_key] = *kept;
		else
			o_to.erase(a_key);
	};
	json toggles = json::object();
	const json savedToggles = saved.value("Toggles", json::object());
	write(toggles, savedToggles, std::string(SceneRenderer::kPlainSnowSparkleName), SceneRenderer::Switch::PlainSnowSparkle,
		requested.plainSnowSparkle == seeded.plainSnowSparkle, requested.plainSnowSparkle);
	o_json["Toggles"] = std::move(toggles);
	write(o_json, saved, "CullMode", SceneRenderer::Switch::Cull, requested.cullMode == seeded.cullMode, std::to_underlying(requested.cullMode));
	write(o_json, saved, "Pipeline", SceneRenderer::Switch::CpuPipeline, requested.pipeline == seeded.pipeline, std::string(SceneRenderer::PipelineName(requested.pipeline)));
	if constexpr (DCLF::Diagnostics::PlayerParity::kBuilt) {
		const bool monitor = DCLF::Diagnostics::PlayerParity::Requested();
		write(o_json, saved, "CompatibilityMonitor", SceneRenderer::Switch::PlayerParity, monitor == SceneRenderer::SwitchEnabled(SceneRenderer::Switch::PlayerParity), monitor);
	}
	savedSettings = o_json;
}

void DrawcallLimitFix::LoadSettings(json& o_json)
{
	savedSettings = o_json;
	if (installed)
		ApplySavedSettings();
}

void DrawcallLimitFix::RestoreDefaultSettings()
{
	savedSettings = json::object();
	if (installed)
		ApplySavedSettings();
}

void DrawcallLimitFix::ApplySavedSettings()
{
	if (!savedSettings.is_object())
		return;
	// A setting the saved ones leave out goes back to its default.
	auto requested = SceneRenderer::Toggles::Get().Seeded();
	std::string applied;
	if (const auto toggles = savedSettings.find("Toggles"); toggles != savedSettings.end() && toggles->is_object()) {
		const auto saved = toggles->find(std::string(SceneRenderer::kPlainSnowSparkleName));
		if (saved != toggles->end() && saved->is_boolean() && SceneRenderer::SwitchValue(SceneRenderer::Switch::PlainSnowSparkle).empty() &&
			saved->get<bool>() != requested.plainSnowSparkle) {
			requested.plainSnowSparkle = saved->get<bool>();
			applied = fmt::format("{} {}", SceneRenderer::kPlainSnowSparkleName, requested.plainSnowSparkle ? 1 : 0);
		}
	}
	if (const auto cull = savedSettings.find("CullMode"); cull != savedSettings.end() && cull->is_number_unsigned() && SceneRenderer::SwitchValue(SceneRenderer::Switch::Cull).empty() &&
														  cull->get<std::uint32_t>() <= 2 && cull->get<std::uint8_t>() != std::to_underlying(requested.cullMode)) {
		requested.cullMode = static_cast<SceneRenderer::CullMode>(cull->get<std::uint8_t>());
		applied += fmt::format("{}cull {}", applied.empty() ? "" : ", ", std::to_underlying(requested.cullMode));
	}
	if (const auto saved = savedSettings.find("Pipeline"); saved != savedSettings.end() && saved->is_string() && SceneRenderer::SwitchValue(SceneRenderer::Switch::CpuPipeline).empty())
		if (const auto pipeline = SceneRenderer::PipelineOf(saved->get<std::string>()); pipeline && *pipeline != requested.pipeline) {
			requested.pipeline = *pipeline;
			applied += fmt::format("{}pipeline {}", applied.empty() ? "" : ", ", SceneRenderer::PipelineName(*pipeline));
		}
	if constexpr (DCLF::Diagnostics::PlayerParity::kBuilt) {
		bool on = SceneRenderer::SwitchEnabled(SceneRenderer::Switch::PlayerParity);
		if (const auto saved = savedSettings.find("CompatibilityMonitor"); saved != savedSettings.end() && saved->is_boolean() && SceneRenderer::SwitchValue(SceneRenderer::Switch::PlayerParity).empty())
			on = saved->get<bool>();
		if (on != DCLF::Diagnostics::PlayerParity::Requested())
			applied += fmt::format("{}compatibility monitor {}", applied.empty() ? "" : ", ", on ? 1 : 0);
		DCLF::Diagnostics::PlayerParity::Request(on);
	}
	if (!applied.empty())
		logger::info("[DCLF] from the saved settings (where no switch is set): {}", applied);
	SceneRenderer::Toggles::Get().Commit(requested, "saved settings");
}

void DrawcallLimitFix::ClearShaderCache()
{
	RenderGraphRuntime::RequestShaderReload();
	// These programs compile with CS's shader defines, which may have changed (Effects 11 on or off).
	SceneRenderer::Family::RebuildAll();
}

void DrawcallLimitFix::NoteMaterialWritten(const RE::BSShaderMaterial* a_material)
{
	SceneRenderer::Api::NoteMaterialWritten(a_material);
}

namespace
{
	/** @brief False when no plugin hosts SceneWriterFramework, and the caller must store. */
	bool SceneWrite(std::uint32_t a_kind, void* a_object, std::uint64_t a_value)
	{
		const auto* api = SceneRenderer::SceneWriter::Api();
		if (!api)
			return false;
		if (const auto result = api->Write(a_kind, a_object, a_value); result != SWF_OK)
			RenderGraph::Fatal("Drawcall Limit Fix", fmt::format("SceneWriterFramework refused a scene write of kind {} (result {})", a_kind, result));
		return true;
	}
}

void DrawcallLimitFix::WriteHidden(RE::NiAVObject* a_object, bool a_hidden)
{
	if (a_object && !SceneWrite(SWF_WRITE_HIDDEN, a_object, a_hidden ? 1 : 0))
		a_object->SetAppCulled(a_hidden);
}

void DrawcallLimitFix::WriteShaderProperty(RE::BSGeometry* a_geometry, RE::BSShaderProperty* a_property)
{
	if (a_geometry && !SceneWrite(SWF_WRITE_SHADER_PROPERTY, a_geometry, reinterpret_cast<std::uintptr_t>(a_property)))
		a_geometry->GetGeometryRuntimeData().shaderProperty = RE::NiPointer(a_property);
}

void DrawcallLimitFix::WriteAlphaFlags(RE::NiAlphaProperty* a_alpha, std::uint16_t a_flags)
{
	if (a_alpha && !SceneWrite(SWF_WRITE_ALPHA_FLAGS, a_alpha, a_flags))
		a_alpha->alphaFlags = a_flags;
}

bool DrawcallLimitFix::HasShaderStages(const RE::BSShader& a_shader)
{
	return SceneRenderer::ShaderPrograms::Precompiles(a_shader);
}

DrawcallLimitFix::StageOutcome DrawcallLimitFix::PrecompileShader(const RE::BSShader& a_shader, bool a_pixel, std::uint32_t a_descriptor)
{
	const auto outcome = SceneRenderer::ShaderPrograms::Get().Precompile(a_shader, a_pixel, a_descriptor);
	// The sky's, the water's, the screen blood's and the shadow masks' stages.
	SceneRenderer::Family::PrecompileStages(a_shader, a_pixel, a_descriptor);
	return { outcome.built, outcome.fromStore };
}

void DrawcallLimitFix::PrecompileFamilyStages(const RE::BSShader& a_shader, bool a_pixel, std::uint32_t a_descriptor)
{
	// A program family's pipelines need the shader object, and with a warm cache no compile task may ever get it.
	SceneRenderer::ShaderPrograms::NoteFamilyShader(a_shader);
	SceneRenderer::Family::PrecompileStages(a_shader, a_pixel, a_descriptor);
}

void DrawcallLimitFix::QueueProgramStages(const RE::BSShader& a_shader, bool a_pixel, std::uint32_t a_descriptor)
{
	const auto type = a_shader.shaderType.get();
	if (type == RE::BSShader::Type::Lighting || type == RE::BSShader::Type::Utility)
		SceneRenderer::ShaderPrograms::Get().QueuePrecompile(a_shader, a_pixel, a_descriptor);
}

void DrawcallLimitFix::PrecompileDerivedStages(const RE::BSShader& a_utility)
{
	SceneRenderer::ShaderPrograms::Get().PrecompileDerivedStages(a_utility);
}

void DrawcallLimitFix::PostSetupResources()
{
	// Deferred has made its targets and the engine target set is declared, so the formats are final.
	SceneRenderer::DeclaredTargets::Init();
	// Their clients register before the setup's graph build, so they are in their anchors' graphs before the first world frame.
	SceneRenderer::Family::RunSetups();
}

bool DrawcallLimitFix::DrawsExteriorsOnGpu() const
{
	return !SceneRenderer::Draws::CpuPipelineForCell(SceneRenderer::ActiveToggles(), false);
}

void DrawcallLimitFix::InstallPublishers()
{
	SceneRenderer::WriterPublish::InstallActors();
	SceneRenderer::WriterPublish::InstallObjects();
	SceneRenderer::ScenePublish::InstallScene();
}

void DrawcallLimitFix::InstallCaptureSections() { DCLF::CaptureSections::Install(); }

bool DrawcallLimitFix::PresentsHeld() { return SceneRenderer::LoadHold::PresentsHeld(); }

std::string DrawcallLimitFix::DescribeLoadHold() { return SceneRenderer::LoadHold::DescribeWaiting(); }

void DrawcallLimitFix::UpdateWaterReflection(RE::TESWaterReflections* a_reflection) { DCLF::Features::Reflection::ReflectionFaces::UpdateReflection(a_reflection); }

std::uint32_t DrawcallLimitFix::SelectLightingTechnique(std::uint64_t a_flags) { return SceneRenderer::SelectLightingTechnique(a_flags); }
