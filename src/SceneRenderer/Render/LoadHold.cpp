
#include "SceneRenderer/Render/LoadHold.h"
#include "Snapshot/EngineReads.h"

#include "EnginePorts/CodeCheck.h"
#include "EnginePorts/Textures/GpuTextures.h"
#include "RenderGraph/Async/Lanes.h"
#include "RenderGraph/Frame/FrameDriver.h"
#include "RenderGraph/Frame/OneShot.h"
#include "RenderGraph/Frame/PostChain.h"
#include "RenderGraph/Frame/Revision.h"
#include "RenderGraph/FrameAnchors.h"
#include "SceneRenderer/EngineAccess/Capture/SceneCapture.h"
#include "SceneRenderer/EngineAccess/EngineAccess.h"
#include "SceneRenderer/EngineAccess/Family/EngineDrawProgram.h"
#include "SceneRenderer/EngineAccess/SceneClock.h"
#include "SceneRenderer/Gpu/Pipelines/DrawPipelines.h"
#include "SceneRenderer/Gpu/Pipelines/ShaderPrograms.h"
#include "SceneRenderer/Render/FrameDriver.h"
#include "SceneRenderer/Render/IndirectDraws.h"
#include "SceneRenderer/Render/SceneCoverage.h"
#include "SceneRenderer/Scene/FrameView/FrameView.h"
#include "SceneRenderer/Scene/Model/Publication.h"
#include "Snapshot/Publication.h"
#include "Testing/Testing.h"
#include "TextureStreaming/Streamer.h"
#include "Utils/GameThread.h"

#include <ORGModuleServices/Async/PublishedValue.h>
#include <fmt/ranges.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace SceneRenderer::LoadHold
{
	namespace
	{
		enum class HoldState : std::uint8_t
		{
			Idle,
			Closing,    // menu close kept, last loading screen iterations still present
			Holding,    // world frames run off screen
			Releasing,  // close on its way, menu open until the UI takes it
		};

		// The pass after the one that walked the load's cells joins the first frame's culls. Frame k's inputs are posted after frame k - 1's
		// culls, so a publication whose pass took them two frames later has seen the load. This is an ordering, not a wait.
		constexpr std::uint32_t kSettledFrames = 2;
		constexpr std::uint32_t kJoinFrames = 2;
		// No progress for this long ends the hold. There is no time cap, since a cold shader cache can build for minutes and a hold released
		// before the shadow epoch can record leaves the world without shadows.
		constexpr double kStallMs = 5000.0;
		// The same while builds are in flight. A cold build can take seconds.
		constexpr double kBuildStallMs = 30000.0;

		/**
		 * @brief The game side starts holds and numbers them, the render side ends them. The render side changes the state only while it is the
		 * one it judged, so it never ends a hold that began meanwhile.
		 */
		struct Now
		{
			std::uint32_t serial = 0;  // moves with every change by the game side
			HoldState state = HoldState::Idle;
			bool menu = false;         // the loading menu is kept open
			std::uint16_t unused = 0;  // no padding, which a compare would read
		};
		static_assert(sizeof(Now) == 8);
		std::atomic<Now> current{ Now{} };
		Now Current() { return current.load(std::memory_order_acquire); }
		/** @brief Any thread. Whether the loading menu's close is kept, or sent and not taken yet. */
		bool MenuKept()
		{
			const auto now = Current();
			return now.menu && now.state != HoldState::Idle;
		}

		/** @brief Published before the state that names it. */
		struct Start
		{
			std::uint32_t serial = 0;
			std::chrono::steady_clock::time_point since;
			std::uint64_t loadEpoch = 0;      // only its snapshots count
			std::uint64_t firstSequence = 0;  // SceneCapture::NextSequence at the world's first frame. What attaches later is not waited for
			const char* reentry = nullptr;    // null for a load's hold
		};
		org::async::PublishedValue<const Start> started;
		Start newest;  // game side

		// Noted by the frame's draws until the frame end takes them. heldViews is by View.
		std::array<std::atomic<std::uint32_t>, 3> heldViews{};
		std::atomic<bool> lagNoted{ false };

		// The loading model is the Mist Menu's, so held frames keep drawing it until the hold ends.
		enum class MistEnd : std::uint8_t
		{
			None,
			FadeOut,
			Hide,
		};
		std::atomic<MistEnd> mistEndKept{ MistEnd::None };
		bool mistHideArg = false;
		void PostMistEnd();

		void StartHold(Start a_start, HoldState a_state, bool a_menu)
		{
			const Now next{ .serial = Current().serial + 1, .state = a_state, .menu = a_menu };
			a_start.serial = next.serial;
			newest = a_start;
			started.Publish(std::make_shared<const Start>(a_start));
			// The hold first: the render side, ending the last comparison, takes the wish back and then looks for a hold.
			current.store(next, std::memory_order_seq_cst);
			SceneCoverage::Want(true);
			Testing::Holds::SetLoad(true);
		}

		/** @brief Render side. False when the game side changed the hold meanwhile. */
		bool MoveOn(Now a_from, HoldState a_state)
		{
			Now next = a_from;
			next.state = a_state;
			if (!current.compare_exchange_strong(a_from, next, std::memory_order_acq_rel))
				return false;
			if (a_state == HoldState::Idle) {
				Testing::Holds::SetLoad(false);
				// One may have started in between.
				if (Current().state != HoldState::Idle)
					Testing::Holds::SetLoad(true);
			}
			return true;
		}

		/** @brief Render side. */
		struct Hold
		{
			Start begun;
			std::chrono::steady_clock::time_point progress;
			std::chrono::steady_clock::time_point updated;                         // when a frame last counted
			std::uint32_t firstFrame = 0, lastScene = 0, frames = 0, settled = 0;  // frames: game updates under the hold
			bool mapSeen = false;
			std::uint32_t held = 0, heldOcclusion = 0, heldShadow = 0, heldReflection = 0;
			std::uint32_t best = ~0u;  // fewer than this is progress
			// The pool reuses claim objects, so compare by object and publication frame.
			const void* claims = nullptr;
			std::uint32_t claimsFrame = 0;
			bool heldThisFrame = false, lagThisFrame = false;
			// Frames each condition was unmet.
			std::uint32_t waitedPublication = 0, waitedObjects = 0, waitedClaims = 0, waitedFamilies = 0, waitedLags = 0, waitedViews = 0, waitedMissing = 0, waitedPrecompile = 0, waitedWindowCasters = 0, waitedRevision = 0;
			// The geometries in the world that the adopted scene does not hold.
			std::uint32_t peakMissing = 0;
			SceneCoverage::Result coverage;
			std::array<std::uint32_t, kSetWaitReasons> peakWaiting{}, waitedReasons{};
			std::uint64_t builds = 0;  // a change counts as progress, as for the next three
			std::uint32_t startupKeys = 0;
			std::uint64_t baseWindows = 0;
			std::uint64_t installed = 0;  // while none is the load's
			std::uint64_t variables = 0;  // the frame variables' change serial to be adopted, 0 until the rest settled
			bool closingLogged = false;
			// Nearby actors without 3D, at the hold's first world frame and at its release (~0u: not counted).
			std::uint32_t actorsWithout3DFirst = ~0u, actorsWithout3DLast = ~0u;
			// Frames that did not count, by the first reason.
			std::uint32_t skippedScene = 0, skippedSnapshot = 0, skippedRepeat = 0, skippedSub = 0, skippedEpoch = 0;
			std::uint64_t lastEpochSeen = 0;
			std::chrono::steady_clock::time_point lastStatus{};
		};
		Hold hold;

		// While a hold lasts, log what it waits on at most this often.
		constexpr double kHoldStatusMs = 10000.0;

		// Render thread. After a hold, log what still waits this often.
		constexpr double kAfterLogMs = 10000.0;
		// In the first such window a background job compares the world with the scene this often.
		constexpr double kCoverageEveryMs = 100.0;
		constexpr std::size_t kCoverageSamples = 12;
		struct Coverage
		{
			std::mutex lock;
			std::uint32_t hold = 0;      // the holds released so far. An older one's job says nothing
			std::uint64_t released = 0;  // SceneCapture::NextSequence at the release
			std::uint32_t checks = 0, missingChecks = 0, peak = 0;
			std::uint32_t laterChecks = 0, laterPeak = 0;  // for what attached after the release
			double lastMs = 0.0;                           // the last comparison with something missing
			std::vector<std::string> samples;
			ankerl::unordered_dense::set<const void*> seen;
			std::atomic<bool> running{ false };
		};
		// Never destroyed, since a job may still use it while the process tears down.
		Coverage& AfterCoverage()
		{
			static auto* coverage = new Coverage();
			return *coverage;
		}
		struct After
		{
			std::chrono::steady_clock::time_point since{}, compared{};
			bool comparing = false;  // the first window after a hold
			std::uint32_t frames = 0, familyFrames = 0;
			std::array<std::uint32_t, kSetWaitReasons> peakWaiting{};
			bool logged = false;  // log the next window even when quiet
			std::uint32_t actorsWithout3D = 0, actorFrames = 0;
		};
		After after;

		/** @brief Main thread. The enabled high-process actors whose queued 3D load has not finished. Logged only. */
		std::uint32_t ActorsWithout3D()
		{
			auto* lists = CS_ENGINE_READ(Data, CapturePoint, RE::ProcessLists::GetSingleton());
			if (!lists)
				return 0;
			std::uint32_t count = 0;
			for (const auto& handle : lists->highActorHandles) {
				const auto actor = handle.get();
				if (actor && !actor->IsDisabled() && !actor->IsDeleted() && !actor->Get3D())
					++count;
			}
			return count;
		}

		double MillisecondsSince(std::chrono::steady_clock::time_point a_start)
		{
			return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a_start).count();
		}

		bool MenuOpenInFrame()
		{
			return Scene::FrameView::LoadingMenuIn(Snapshot::Current().get());
		}

		// Counted by the game half, since the engine's jobs change its list beside the render.
		std::atomic<std::uint32_t> s_actorsWithout3D{ 0 };

		std::uint32_t ActorsWithout3DInFrame()
		{
			return s_actorsWithout3D.load(std::memory_order_relaxed);
		}

		/**
		 * @brief Main thread. Brings the references placed in two rooms into the world. A cell's attach queues them for the portal graph's
		 * always-render list, and the engine commits that queue in an update that the open loading menu stops. The commit takes the queue's
		 * own lock.
		 */
		void CommitSharedPieces()
		{
			using Commit = void (*)(RE::BSPortalGraph*);
			static REL::Relocation<Commit> commit{ REL::RelocationID(74417, 76141) };
			auto* sceneNode = CS_ENGINE_READ(ShaderManagerState, CapturePoint, RE::BSShaderManager::State::GetSingleton()).shadowSceneNode[0];
			if (auto* graph = sceneNode ? sceneNode->GetRuntimeData().portalGraph : nullptr)
				commit(graph);
		}

		/** @brief Main thread. True when the menu's close is kept. */
		bool Begin()
		{
			const bool menu = Scene::FrameView::LoadingMenuOpen();
			if (!menu)
				CommitSharedPieces();
			// Without a menu the main thread renders next.
			StartHold({ .since = std::chrono::steady_clock::now(), .loadEpoch = Snapshot::LoadEpoch(), .firstSequence = SceneCapture::NextSequence() },
				menu ? HoldState::Closing : HoldState::Holding, menu);
			logger::info("[DCLF] load hold: started ({})", menu ? "the loading menu kept open" : "no loading menu: the presents held, the last frame stays on screen");
			return menu;
		}

		/** @brief Main thread. Ends a running hold, since the new load posts its own close. */
		void OnLoadBegin()
		{
			// The new load shows the Mist Menu again.
			mistEndKept.store(MistEnd::None, std::memory_order_relaxed);
			const Now none{ .serial = Current().serial + 1 };
			if (current.exchange(none, std::memory_order_acq_rel).state == HoldState::Idle)
				return;
			Testing::Holds::SetLoad(false);
			logger::info("[DCLF] load hold: a load began during the hold, which ends ({:.0f} ms)", MillisecondsSince(newest.since));
		}

		std::string WaitingText(const ScenePublication* a_publication)
		{
			std::string text;
			if (a_publication)
				for (std::size_t why = 0; why < kSetWaitReasons; ++why)
					if (const auto count = a_publication->waiting[why])
						text += fmt::format("{}{} {}{}", text.empty() ? "" : ", ", kSetWaits[why].name, count, kSetWaits[why].transient ? "" : " (not waited for)");
			return text.empty() ? "none" : text;
		}

		std::string WaitedText()
		{
			std::string peaks;
			for (std::size_t why = 0; why < kSetWaitReasons; ++why)
				if (hold.peakWaiting[why])
					peaks += fmt::format("{}{} {} in {} frames", peaks.empty() ? "" : ", ", kSetWaits[why].name, hold.peakWaiting[why], hold.waitedReasons[why]);
			return fmt::format(
				"the load's publication {} frames, waiting objects {} frames (at most: {}), claims changing {} frames, draw families {} frames, a "
				"family's programs or textures {} frames, a view not covered {} frames, geometries not in the scene yet {} frames (at most {}), the startup pipeline step {} frames, window-clip casters {} frames, the map's frame revision {} frames",
				hold.waitedPublication, hold.waitedObjects, peaks.empty() ? "none" : peaks, hold.waitedClaims, hold.waitedFamilies, hold.waitedLags, hold.waitedViews,
				hold.waitedMissing, hold.peakMissing, hold.waitedPrecompile, hold.waitedWindowCasters, hold.waitedRevision);
		}

		std::string MissingText(const SceneCoverage::Missing& a_missing)
		{
			return fmt::format("'{}' ({:08X})", a_missing.name, a_missing.formID);
		}

		std::string Joined(const std::vector<std::string>& a_texts)
		{
			return a_texts.empty() ? "none" : fmt::format("{}", fmt::join(a_texts, "; "));
		}

		void BeginAfter()
		{
			after = {};
			after.since = std::chrono::steady_clock::now();
			after.actorsWithout3D = hold.actorsWithout3DLast;
			after.comparing = after.logged = true;
			auto& coverage = AfterCoverage();
			const std::scoped_lock lock(coverage.lock);
			++coverage.hold;
			coverage.released = SceneCapture::NextSequence();
			coverage.checks = coverage.missingChecks = coverage.peak = coverage.laterChecks = coverage.laterPeak = 0;
			coverage.lastMs = 0.0;
			coverage.samples.clear();
			coverage.seen.clear();
		}

		/** @brief Render thread. a_warn logs what still waits. */
		void Release(const Now& a_now, const char* a_why, bool a_warn)
		{
			const bool menu = a_now.menu;
			// The menu closes at the UI's next pass over its messages after the main thread posts the close.
			const bool closes = menu && MenuOpenInFrame();
			if (!MoveOn(a_now, closes ? HoldState::Releasing : HoldState::Idle))
				return;
			// The engine adds messages without a lock, so only its own thread posts one. A load that begins before the task runs moves the serial
			// and keeps its own menu open.
			if (closes)
				GameThread::Write(GameWrite::kLoadingMenuClose, [serial = a_now.serial] {
					if (Current().serial != serial)
						return;
					if (auto* queue = RE::UIMessageQueue::GetSingleton())
						queue->AddMessage(RE::BSFixedString(RE::LoadingMenu::MENU_NAME), RE::UI_MESSAGE_TYPE::kHide, nullptr);
				});
			const double ms = MillisecondsSince(hold.begun.since);
			const char* mode = menu ? "the loading menu kept open" : hold.begun.reentry ? "a re-entry, the presents held" :
			                                                                              "the presents held (no loading menu)";
			// A load that begins first drops the kept end (OnLoadBegin).
			if (mistEndKept.load(std::memory_order_acquire) != MistEnd::None)
				GameThread::Write(GameWrite::kMistMenuEnd, [] { PostMistEnd(); });
			hold.actorsWithout3DLast = ActorsWithout3DInFrame();
			if (!hold.coverage.first.empty()) {
				std::vector<std::string> texts;
				for (const auto& missing : hold.coverage.first)
					texts.push_back(MissingText(missing));
				logger::info("[DCLF] load hold: {} of the world's {} geometries were not in the scene yet at the last comparison, the first: {}", hold.coverage.missing,
					hold.coverage.world, Joined(texts));
			}
			BeginAfter();
			if (!a_warn) {
				logger::info(
					"[DCLF] load hold: {} frames, {:.0f} ms ({}), {}; {} frames with a view DCLF could not draw yet "
					"({} occlusion maps, {} without shadow views, {} without reflection faces{}{}); waited for: {}; actors without 3D: {} at "
					"the first world frame, {} now; the world's {} geometries are in the scene",
					hold.frames, ms, mode, a_why, hold.held, hold.heldOcclusion, hold.heldShadow, hold.heldReflection, hold.begun.reentry ? ": " : "",
					hold.begun.reentry ? hold.begun.reentry : "", WaitedText(), hold.actorsWithout3DFirst, hold.actorsWithout3DLast, hold.coverage.world);
				return;
			}
			const auto& view = Scene::FrameView::Get();
			const auto* publication = view.InstalledPublication();
			const auto claims = Scene::FrameView::Get().FrameClaims();
			logger::warn(
				"[DCLF] load hold: released after {} frames, {:.0f} ms ({}), {}. Still waiting: objects by reason: {}; "
				"draw families {}; startup pipeline keys {}; claims {}; the installed publication {} (built {}, committed at frame {}, the world's first frame {}); a view held this frame: "
				"{}; waited for: {}; actors without 3D: {} at the first world frame, {} now. What is not ready is not drawn until it is. Claims gate: {}",
				hold.frames, ms, mode, a_why, WaitingText(publication), IndirectDraws::Get().DrawFamiliesNotReady(), DrawPipelines::Get().PrecompileKeysHoldingLoads(),
				claims ? (hold.settled ? "installed, unchanged" : "installed, changing") : "not installed", publication ? publication->sequence : 0ull,
				publication && publication->built, publication ? publication->commitFrame : 0u, hold.firstFrame, hold.heldThisFrame ? "yes" : "no", WaitedText(),
				hold.actorsWithout3DFirst, hold.actorsWithout3DLast, FrameDriver::Get().DescribeClaimsGate());
			// The textures a material wait is stuck on.
			logger::warn("[DCLF] load hold: texture requests not answered: {}", DCLF::GpuTextures::Get().DescribeWaiting(8));
		}

		/**
		 * @brief Render thread, once all else settled. Whether a revision the map's opening asked for is still to be adopted. An interior's map
		 * shows the sky, whose passes join with a revision, and the local map keeps one picture of the world, so nothing can join later.
		 */
		bool MapRevisionPending()
		{
			const auto& snapshot = Snapshot::Current();
			if (!hold.begun.reentry || !snapshot || !snapshot->menus.map)
				return false;
			const auto mark = ::RenderGraph::Frame::Revision::Mark();
			if (!hold.variables)
				hold.variables = mark.takenVariables;
			return mark.running && mark.adoptedVariables < hold.variables;
		}

		/** @brief Render thread. a_familyPrograms: a draw family's program is still building. */
		bool Settled(std::uint32_t& a_waits, bool a_familyPrograms)
		{
			const auto* publication = Scene::FrameView::Get().InstalledPublication();
			const bool fresh = publication && publication->built && publication->passFrame >= hold.firstFrame + kJoinFrames;
			const std::uint32_t transient = publication ? publication->TransientWaiting() : 0u;
			const bool objectsSettled = publication && publication->settled;
			const auto claims = Scene::FrameView::Get().FrameClaims();
			const bool stable = claims && claims.get() == hold.claims && claims->frame == hold.claimsFrame;
			hold.claims = claims.get();
			hold.claimsFrame = claims ? claims->frame : 0u;
			// Counts a family with nothing to draw yet too, since the engine attaches its objects once the hold ended.
			const std::uint32_t families = IndirectDraws::Get().DrawFamiliesNotReady();
			// Not every frame draws every family's objects, so a program still building counts by itself.
			const bool lag = hold.lagThisFrame || a_familyPrograms;
			const bool precompiling = DrawPipelines::Get().PrecompileKeysHoldingLoads() != 0;
			// Interior Sun's window casters cast no shadow until their pipelines are built.
			const std::uint32_t windowCasters = IndirectDraws::Get().SunWindowCastersWaiting();
			const bool others = fresh && objectsSettled && stable && !families && !lag && !hold.heldThisFrame && !precompiling && !windowCasters;
			// Last, since it walks the world.
			const bool compared = others && publication->tracked;
			if (compared)
				hold.coverage = SceneCoverage::Compare(*publication->tracked, hold.begun.firstSequence, kCoverageSamples);
			const std::uint32_t missing = compared ? hold.coverage.missing : 0u;
			a_waits = transient + families + (lag ? 1u : 0u) + (hold.heldThisFrame ? 1u : 0u) + missing + (precompiling ? 1u : 0u) + windowCasters;
			hold.waitedPublication += fresh ? 0u : 1u;
			hold.waitedObjects += fresh && !objectsSettled ? 1u : 0u;
			hold.waitedClaims += stable ? 0u : 1u;
			hold.waitedFamilies += families ? 1u : 0u;
			hold.waitedLags += lag ? 1u : 0u;
			hold.waitedViews += hold.heldThisFrame ? 1u : 0u;
			hold.waitedMissing += missing ? 1u : 0u;
			hold.waitedPrecompile += precompiling ? 1u : 0u;
			hold.waitedWindowCasters += windowCasters ? 1u : 0u;
			hold.peakMissing = (std::max)(hold.peakMissing, missing);
			if (fresh)
				for (std::size_t why = 0; why < kSetWaitReasons; ++why)
					if (kSetWaits[why].transient) {
						hold.peakWaiting[why] = (std::max)(hold.peakWaiting[why], publication->waiting[why]);
						hold.waitedReasons[why] += publication->waiting[why] ? 1u : 0u;
					}
			// The load's objects are not in the tables yet, so the waits say nothing. A newer publication is progress.
			if (!fresh) {
				a_waits = ~0u;
				if (const auto sequence = publication ? publication->sequence : 0u; sequence != std::exchange(hold.installed, sequence))
					hold.progress = std::chrono::steady_clock::now();
			}
			if (!compared || missing)
				return false;
			const bool revision = MapRevisionPending();
			a_waits += revision ? 1u : 0u;
			hold.waitedRevision += revision ? 1u : 0u;
			return !revision;
		}
	}

	namespace
	{
		/** @brief Render thread, in the window after a hold. One comparison at a time. */
		void CompareAfterHold(const ScenePublication* a_publication)
		{
			auto& coverage = AfterCoverage();
			if (!a_publication || !a_publication->tracked || MillisecondsSince(after.compared) < kCoverageEveryMs || coverage.running.exchange(true, std::memory_order_acq_rel))
				return;
			after.compared = std::chrono::steady_clock::now();
			// Only the tracked keys cross, so the publication is never released on the job.
			const bool posted = ::RenderGraph::Frame::Detach(::RenderGraph::Frame::Executor::Background, "DCLF scene coverage",
				[tracked = a_publication->tracked, since = after.since, hold = coverage.hold, released = coverage.released] {
					auto& coverage = AfterCoverage();
					const double ms = MillisecondsSince(since);
					const auto result = SceneCoverage::Compare(*tracked, released, kCoverageSamples);
					{
						const std::scoped_lock lock(coverage.lock);
						if (coverage.hold == hold) {
							++coverage.checks;
							coverage.peak = (std::max)(coverage.peak, result.missing);
							coverage.laterPeak = (std::max)(coverage.laterPeak, result.later);
							coverage.laterChecks += result.later ? 1u : 0u;
							if (result.missing) {
								++coverage.missingChecks;
								coverage.lastMs = ms;
							}
							for (const auto& missing : result.first)
								if (coverage.samples.size() < kCoverageSamples && coverage.seen.insert(missing.geometry).second)
									coverage.samples.push_back(MissingText(missing));
						}
					}
					coverage.running.store(false, std::memory_order_release);
				});
			if (!posted)
				coverage.running.store(false, std::memory_order_release);
		}

		/** @brief Render thread. */
		void WatchAfterHold()
		{
			if (after.since == std::chrono::steady_clock::time_point{})
				after.since = std::chrono::steady_clock::now();
			++after.frames;
			after.familyFrames += IndirectDraws::Get().DrawFamiliesWaiting() ? 1u : 0u;
			const auto* publication = Scene::FrameView::Get().InstalledPublication();
			if (publication)
				for (std::size_t why = 0; why < kSetWaitReasons; ++why)
					after.peakWaiting[why] = (std::max)(after.peakWaiting[why], publication->waiting[why]);
			const double ms = MillisecondsSince(after.since);
			if (ms < kAfterLogMs) {
				if (after.comparing)
					CompareAfterHold(publication);
				return;
			}
			std::string peaks;
			for (std::size_t why = 0; why < kSetWaitReasons; ++why)
				if (after.peakWaiting[why])
					peaks += fmt::format("{}{} {}", peaks.empty() ? "" : ", ", kSetWaits[why].name, after.peakWaiting[why]);
			const bool any = !peaks.empty() || after.familyFrames;
			if (any || after.logged)
				logger::info("[DCLF] not ready, not drawn: objects waiting, at most: {}; {} of {} frames with a draw family waiting; last {:.0f} ms",
					peaks.empty() ? "none" : peaks, after.familyFrames, after.frames, ms);
			if (after.comparing) {
				SceneCoverage::Want(false);
				// A hold may have started in between.
				if (Current().state != HoldState::Idle)
					SceneCoverage::Want(true);
				auto& coverage = AfterCoverage();
				const std::scoped_lock lock(coverage.lock);
				if (coverage.missingChecks)
					logger::info("[DCLF] not in the scene yet after the load hold: at most {} of the geometries the world had at the release, in {} of {} comparisons, the last {:.0f} ms after it; the first: {}",
						coverage.peak, coverage.missingChecks, coverage.checks, coverage.lastMs, Joined(coverage.samples));
				else
					logger::info("[DCLF] after the load hold the scene held every geometry the world had at the release, in {} comparisons; of those attached since, at most {} were not in it yet, in {} of them",
						coverage.checks, coverage.laterPeak, coverage.laterChecks);
			}
			after = {};
			after.logged = any;
			after.since = std::chrono::steady_clock::now();
		}
	}

	namespace
	{
		/** @brief Game thread. Holds the presents for a camera cut the set was not culled for. a_frame: the update's snapshot. */
		void StartReentry(const char* a_why, const Snapshot::FrameSnapshot* a_frame)
		{
			const auto now = Current().state;
			if ((now == HoldState::Idle || now == HoldState::Releasing) && !Scene::FrameView::Get().NotDrawingYet() && !Scene::FrameView::LoadShownIn(a_frame)) {
				StartHold({ .since = std::chrono::steady_clock::now(), .loadEpoch = a_frame ? a_frame->loadEpoch : Snapshot::LoadEpoch(), .firstSequence = SceneCapture::NextSequence(), .reentry = a_why },
					HoldState::Holding, false);
				logger::info("[DCLF] load hold: started (a re-entry: {}): the presents held, the last frame stays on screen", a_why);
			}
			NoteHeld(View::Shadow);
		}

		bool mapOpen = false;

		/**
		 * @brief The world map opening is a camera cut. The map's LOD under TES::lodLandRoot is attached only in its first frames, so presents
		 * are held until the map camera's set settles. Closing needs no hold, since the world stayed in the set (FrameGlobals::mapHidesWorld).
		 */
		void WatchMapStart()
		{
			auto* ui = CS_ENGINE_READ(UI, CapturePoint, RE::UI::GetSingleton());
			const bool now = ui && ui->IsMenuOpen(RE::MapMenu::MENU_NAME);
			if (now && !mapOpen)
				StartReentry("the map menu opened (a camera cut: the map's LOD is not in the set culled with the world camera)", Snapshot::Building().get());
			mapOpen = now;
		}
	}

	bool Active() { return Current().state == HoldState::Holding; }

	std::string DescribeWaiting()
	{
		const auto* publication = Scene::FrameView::Get().InstalledPublication();
		if (!publication)
			return "no installed publication";
		const auto imports = DCLF::GpuTextures::Get().GetStats();
		const auto streaming = TextureStreaming::GetStats();
		return fmt::format(
			"publication {} (committed at scene frame {}, settled {}), objects waiting: {}; imports pending {}, answered {}; streamed textures {}, with a "
			"window {}, {} on screen coarser than asked for, graph windows {}, load failures {}",
			publication->sequence, publication->commitFrame, publication->settled, WaitingText(publication), imports.requestsPending, imports.requestsAnswered,
			streaming.textures, streaming.withWindow, streaming.behind, streaming.graphWindows, streaming.loadFailures);
	}

	bool MenuHeld()
	{
		const auto now = Current();
		return now.menu && (now.state == HoldState::Holding || now.state == HoldState::Releasing);
	}

	bool PresentsHeld()
	{
		// Under a kept loading menu no world is drawn, so those frames may be shown.
		const auto now = Current();
		return now.state == HoldState::Holding && !now.menu;
	}

	void NoteHeld(View a_view)
	{
		if (Active())
			heldViews[static_cast<std::size_t>(a_view)].fetch_add(1, std::memory_order_relaxed);
	}

	void NoteLag()
	{
		if (Active())
			lagNoted.store(true, std::memory_order_relaxed);
	}

	void NoteUndrawable(View a_view, std::string_view a_why)
	{
		if (Active()) {
			NoteHeld(a_view);
			return;
		}
		// Nothing is drawn yet.
		auto& view = Scene::FrameView::Get();
		if (view.NotDrawingYet() || Scene::FrameView::LoadShownIn(Snapshot::Current().get()))
			return;
		::RenderGraph::Frame::Driver::NoteTapError(::RenderGraph::Frame::Driver::TapError::Uncovered, ::RenderGraph::Frame::SegmentId::Count,
			fmt::format("DCLF: frame {}: {}", view.SceneStep(), a_why));
	}

	namespace
	{
		/** @brief Render thread, while holding. a_waits is ~0u when the frame did not count or the tables were not fresh. */
		void LogHoldStatus(bool a_compiling, std::uint32_t a_waits)
		{
			const auto now = std::chrono::steady_clock::now();
			if (hold.lastStatus != std::chrono::steady_clock::time_point{} &&
				std::chrono::duration<double, std::milli>(now - hold.lastStatus).count() < kHoldStatusMs)
				return;
			const bool first = hold.lastStatus == std::chrono::steady_clock::time_point{};
			hold.lastStatus = now;
			if (first)
				return;
			logger::info(
				"[DCLF] load hold: still held after {:.0f} ms: {} game updates counted; frames skipped: scene repeated {}, no snapshot {}, render "
				"repeat {}, sub-step {}, other load epoch {} (hold's {}, last seen {}); waits {} (best {}), {:.0f} ms since progress{}; unmet: "
				"publication {}, objects {}, claims {}, families {}, views {}, not in the scene {}, precompile {}, window-clip casters {}, frame revision {}; the snapshot "
				"builder waits for {}",
				MillisecondsSince(hold.begun.since), hold.frames, hold.skippedScene, hold.skippedSnapshot, hold.skippedRepeat, hold.skippedSub,
				hold.skippedEpoch, hold.begun.loadEpoch, hold.lastEpochSeen, a_waits == ~0u ? std::string("none") : std::to_string(a_waits),
				hold.best == ~0u ? std::string("none") : std::to_string(hold.best), MillisecondsSince(hold.progress),
				a_compiling ? ", compiling" : "", hold.waitedPublication, hold.waitedObjects, hold.waitedClaims, hold.waitedFamilies,
				hold.waitedViews, hold.waitedMissing, hold.waitedPrecompile, hold.waitedWindowCasters, hold.waitedRevision, IndirectDraws::Get().DescribeBuilderWait());
		}

		void LogHoldStatus(bool a_compiling) { LogHoldStatus(a_compiling, ~0u); }
	}

	void OnFrameStart()
	{
		WatchMapStart();
		const auto now = Current().state;
		if (now != HoldState::Idle || ActorsWithout3DInFrame())
			s_actorsWithout3D.store(ActorsWithout3D(), std::memory_order_relaxed);
		// The world's first frame under the kept menu.
		if (now == HoldState::Closing) {
			CommitSharedPieces();
			Start start = newest;
			start.firstSequence = SceneCapture::NextSequence();
			StartHold(start, HoldState::Holding, true);
			Testing::Holds::Set("dclf:load-hold-world", true);
			logger::info("[DCLF] load hold: the world's first frame under the kept loading menu, {:.0f} ms after the load's end", MillisecondsSince(newest.since));
		}
	}

	namespace
	{
		/** @brief Render thread, frame end. Takes up the newest hold and what the frame's draws noted. */
		void TakeNotes(const Now& a_now)
		{
			if (a_now.state != HoldState::Idle && hold.begun.serial != a_now.serial) {
				hold = {};
				hold.begun = *started.Load();
				hold.progress = hold.updated = hold.begun.since;
			}
			const auto take = [](View a_view) { return heldViews[static_cast<std::size_t>(a_view)].exchange(0, std::memory_order_relaxed); };
			const std::uint32_t occlusion = take(View::Occlusion), shadow = take(View::Shadow), reflection = take(View::Reflection);
			hold.heldOcclusion += occlusion;
			hold.heldShadow += shadow;
			hold.heldReflection += reflection;
			hold.heldThisFrame = occlusion || shadow || reflection;
			hold.held += hold.heldThisFrame ? 1u : 0u;
			hold.lagThisFrame = lagNoted.exchange(false, std::memory_order_relaxed);
		}

		/** @brief Render thread. Notes finished builds as the hold's progress. True while shaders or pipelines are still building. */
		bool NoteBuilds(std::uint64_t a_familyRequested, std::uint64_t a_familyDone)
		{
			// A cold shader cache builds for many seconds while the waits stand still. A pipeline waits for its SPIR-V stages first, so finished
			// programs count too.
			const auto pipelines = DrawPipelines::Get().GetStats();
			const auto programs = ShaderPrograms::Get().GetStats();
			const std::uint64_t programsDone =
				std::uint64_t(programs.ready) + programs.failed + programs.shadowReady + programs.shadowFailed + a_familyDone;
			// The stages cover the programs these counts leave out (the draw families' and the forward ones). A startup key counts by the
			// step's list, since a pipeline no object uses is let go without a ready count.
			const auto stages = ShaderPrograms::CountStages();
			const std::uint64_t builds =
				std::uint64_t(pipelines.ready) + pipelines.failed + pipelines.shadowReady + pipelines.shadowFailed + pipelines.playBuildsFinished + stages.finished + programsDone;
			const auto startupKeys = DrawPipelines::Get().PrecompileKeysHoldingLoads();
			const bool compiling = pipelines.buildsInFlight > 0 || startupKeys > 0 || stages.requested > stages.finished ||
			                       std::uint64_t(programs.requested) + programs.shadowRequested + a_familyRequested > programsDone;
			if (builds != std::exchange(hold.builds, builds) || startupKeys < std::exchange(hold.startupKeys, startupKeys))
				hold.progress = std::chrono::steady_clock::now();
			// A load posts hundreds of base windows, and on a slow disk a material's count stands still for seconds while they build.
			if (const auto windows = TextureStreaming::BaseWindowsBuilt(); windows != std::exchange(hold.baseWindows, windows))
				hold.progress = std::chrono::steady_clock::now();
			return compiling;
		}

		/** @brief Render thread. Fewer waits than ever before are progress. */
		void NoteWaits(std::uint32_t a_waits)
		{
			if (a_waits < hold.best) {
				hold.best = a_waits;
				hold.progress = std::chrono::steady_clock::now();
			}
		}

		/**
		 * @brief Render thread, for a frame that does not count, usually because the game made no update since the last one. Without this a
		 * held screen would stay for as long as the main thread stands still.
		 *
		 * The kept loading menu is not released here: the stopped main thread would close it over an unfinished world once it runs again. A
		 * load without a menu reads from disk in its updates, so it gets the longer time.
		 */
		void CheckSkippedFrame(const Now& a_now)
		{
			const auto familyPrograms = Family::EngineDrawPrograms::ProgramCounts();
			const bool compiling = NoteBuilds(familyPrograms.requested, familyPrograms.done);
			const double stallMs = compiling || !hold.begun.reentry ? kBuildStallMs : kStallMs;
			if (!a_now.menu && MillisecondsSince(hold.updated) >= stallMs && MillisecondsSince(hold.progress) >= stallMs)
				Release(a_now, "the game stopped updating", true);
			else
				LogHoldStatus(compiling);
		}
	}

	void OnFrameEnd()
	{
		const Now now = Current();
		TakeNotes(now);
		if (now.state == HoldState::Releasing) {
			if (!MenuOpenInFrame())
				(void)MoveOn(now, HoldState::Idle);
			return;
		}
		if (now.state != HoldState::Holding) {
			if (now.state == HoldState::Closing && MillisecondsSince(hold.begun.since) >= kBuildStallMs && !std::exchange(hold.closingLogged, true))
				logger::warn("[DCLF] load hold: the loading menu's close is kept for {:.0f} ms and no world frame came", MillisecondsSince(hold.begun.since));
			if (now.state == HoldState::Idle && !Scene::FrameView::LoadShownIn(Snapshot::Current().get())) {
				WatchAfterHold();
				if (after.actorsWithout3D) {
					++after.actorFrames;
					if (ActorsWithout3DInFrame() == 0) {
						logger::info("[DCLF] load hold: the last of the {} actors without 3D at the release got it {} frames later", after.actorsWithout3D,
							after.actorFrames);
						after.actorsWithout3D = 0;
					}
				}
			}
			return;
		}
		// A snapshot from before the load does not show its menu yet.
		if (now.menu && !MenuOpenInFrame() && Snapshot::Current() && Snapshot::Current()->loadEpoch == hold.begun.loadEpoch) {
			Release(now, "the loading menu closed by itself", true);
			return;
		}
		// The world is in the set, so nothing is left to wait for.
		if (hold.begun.reentry && Snapshot::Current()) {
			const bool map = Snapshot::Current()->menus.map;
			if (hold.mapSeen && !map) {
				Release(now, "the map closed", false);
				return;
			}
			hold.mapSeen |= map;
		}
		// A menu that freezes the world keeps one picture of it, which still misses what the hold waits for. So the next frame draws the
		// world again.
		if (::RenderGraph::Frame::Driver::Current().kind == ::RenderGraph::Frame::Kind::FrozenWorld)
			::RenderGraph::Frame::PostChain::MenuBackground().Request();
		// Only the first render of a game update's snapshot from the hold's load epoch counts, so the hold lasts the same number of updates
		// at any cadence.
		const std::uint32_t scene = Scene::FrameView::Get().SceneStep();
		const auto& snapshot = Snapshot::Current();
		const bool sceneSame = scene == 0 || scene == std::exchange(hold.lastScene, scene);
		// A menu that pauses the game stops the world, so what the hold waits for cannot arrive until it closes. The menu does not draw
		// through DCLF's set.
		if (sceneSame && scene != 0 && snapshot && snapshot->menus.paused && !now.menu) {
			Release(now, "the game paused under a menu", false);
			return;
		}
		if (sceneSame || !snapshot || Snapshot::Render().repeat || snapshot->sub != 0 || snapshot->loadEpoch != hold.begun.loadEpoch) {
			if (sceneSame)
				++hold.skippedScene;
			else if (!snapshot)
				++hold.skippedSnapshot;
			else if (Snapshot::Render().repeat)
				++hold.skippedRepeat;
			else if (snapshot->sub != 0)
				++hold.skippedSub;
			else {
				++hold.skippedEpoch;
				hold.lastEpochSeen = snapshot->loadEpoch;
			}
			CheckSkippedFrame(now);
			return;
		}
		if (!hold.firstFrame) {
			hold.firstFrame = scene;
			hold.actorsWithout3DFirst = ActorsWithout3DInFrame();
		}
		hold.frames += snapshot->events.gameUpdates;
		// Nothing can arrive while a game update runs, so one as long as a stall is not a stall.
		if (MillisecondsSince(std::exchange(hold.updated, std::chrono::steady_clock::now())) >= kStallMs)
			hold.progress = hold.updated;
		std::uint32_t waits = 0;
		const auto familyPrograms = Family::EngineDrawPrograms::ProgramCounts();
		hold.settled = Settled(waits, familyPrograms.requested > familyPrograms.done) ? hold.settled + 1 : 0;
		const bool compiling = NoteBuilds(familyPrograms.requested, familyPrograms.done);
		NoteWaits(waits);
		// Builds in flight and the load's first publication get longer before they count as a stall.
		const double stallMs = compiling || waits == ~0u ? kBuildStallMs : kStallMs;
		if (hold.settled >= kSettledFrames)
			Release(now, "settled", false);
		else if (MillisecondsSince(hold.progress) >= stallMs)
			Release(now, compiling ? "no build finished" : "no progress", true);
		else
			LogHoldStatus(compiling, waits);
	}

	namespace
	{
		/** @brief ServingThread::SetLoadingScreenActive(true) in the load coordinator (+0x11A). */
		struct LoadingScreenStart
		{
			static void thunk(bool a_active)
			{
				if (a_active) {
					OnLoadBegin();
					// Leaves the old scene now, so its memory is free for the area that loads. A load in one of the update's jobs keeps the
					// scene until its successor comes, since the ends run on the main thread only.
					if (::FrameAnchors::IsMainThread())
						FrameDriver::Get().LeaveWorld();
				}
				func(a_active);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		bool KeepsMistEnd(MistEnd a_end)
		{
			if (Current().state != HoldState::Closing)
				return false;
			mistEndKept.store(a_end, std::memory_order_release);
			logger::info("[DCLF] load hold: the Mist Menu's {} kept with the loading menu's close", a_end == MistEnd::FadeOut ? "fade-out" : "hide");
			return true;
		}

		/** @brief The coordinator's fade-out of the Mist Menu (+0x2E5). It hides itself once faded. */
		struct MistMenuFadeOut
		{
			static void thunk(std::uint64_t a1, std::uint64_t a2, std::uint64_t a3, std::uint64_t a4)
			{
				if (!KeepsMistEnd(MistEnd::FadeOut))
					func(a1, a2, a3, a4);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		/** @brief The coordinator's hide of the Mist Menu (+0x3C0). */
		struct MistMenuHide
		{
			static void thunk(const RE::BSFixedString& a_menu, RE::UI_MESSAGE_TYPE a_type, bool a_arg)
			{
				mistHideArg = a_arg;
				if (!KeepsMistEnd(MistEnd::Hide))
					func(a_menu, a_type, a_arg);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		void PostMistEnd()
		{
			switch (mistEndKept.exchange(MistEnd::None, std::memory_order_acq_rel)) {
			case MistEnd::FadeOut:
				MistMenuFadeOut::func(0, 0, 0, 0);
				break;
			case MistEnd::Hide:
				MistMenuHide::func(RE::BSFixedString(RE::MistMenu::MENU_NAME), RE::UI_MESSAGE_TYPE::kHide, mistHideArg);
				break;
			default:
				break;
			}
		}

		/**
		 * @brief Main thread, in the coordinator. The close at startup has no world behind it, so no world frame would ever end its hold, and
		 * the main menu may need the loading menu gone (a save with missing plugins first asks in a message box, which waits for that close).
		 */
		bool LoadedWorld()
		{
			auto* player = CS_ENGINE_READ(Player, CapturePoint, RE::PlayerCharacter::GetSingleton());
			if (!player || !player->GetParentCell())
				return false;
			if (player->Get3D2())
				return true;
			logger::info("[DCLF] load hold: none for this load, which ended without the player's 3D");
			return false;
		}

		/** @brief The coordinator's close of the loading menu (+0x211), kept for a hold. */
		struct LoadingMenuClose
		{
			static void thunk(RE::UIMessageQueue* a_queue, const RE::BSFixedString& a_menu, RE::UI_MESSAGE_TYPE a_type, RE::IUIMessageData* a_data)
			{
				if (a_type == RE::UI_MESSAGE_TYPE::kHide && a_menu.c_str() && std::string_view(a_menu.c_str()) == RE::LoadingMenu::MENU_NAME && LoadedWorld() && Begin())
					return;
				func(a_queue, a_menu, a_type, a_data);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		/**
		 * @brief UIMessageQueue's search for a queued message (SE 80060 / AE 82168). The HUD drops its messages while the loading menu is open,
		 * unless the menu's close is queued. The coordinator queues the HUD's refresh with the close, so a kept close still counts as queued.
		 */
		struct QueuedMessage
		{
			static bool thunk(RE::UIMessageQueue* a_queue, const RE::BSFixedString& a_menu, RE::UI_MESSAGE_TYPE a_type)
			{
				if (a_type == RE::UI_MESSAGE_TYPE::kHide && MenuKept() && a_menu.c_str() && std::string_view(a_menu.c_str()) == RE::LoadingMenu::MENU_NAME)
					return true;
				return func(a_queue, a_menu, a_type);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		/**
		 * @brief UI's test for an open menu that freezes the background (SE 79938 / AE 82075), for which Main::DrawFrame draws the world once.
		 * Open when the world first draws, it would freeze it before DCLF's objects are there and no later frame would end the hold.
		 */
		struct FreezeTest
		{
			static bool thunk(RE::UI* a_ui) { return func(a_ui) && !::Snapshot::WorldKeptLive(); }
			static inline REL::Relocation<decltype(thunk)> func;
		};
	}

	void Install()
	{
		::Snapshot::RegisterKeepWorldLive([] { return MenuKept(); });
		stl::detour_thunk<FreezeTest>(REL::RelocationID(79938, 82075));
		const auto coordinator = REL::RelocationID(13214, 13363).address();
		const auto start = coordinator + 0x11A, close = coordinator + 0x211, mistFade = coordinator + 0x2E5, mistHide = coordinator + 0x3C0;
		// Another plugin's hook at a site is called through, delayed to the hold's end where a hold keeps the call.
		namespace CodeCheck = ::RenderGraph::Engine::CodeCheck;
		CodeCheck::RequireChainedCall("load hold", "the loading screen's start", start, REL::RelocationID(34552, 35407).address());
		CodeCheck::RequireChainedCall("load hold", "the loading menu's close", close, REL::RelocationID(13530, 13631).address());
		CodeCheck::RequireChainedCall("load hold", "the Mist Menu's fade-out", mistFade, REL::RelocationID(51456, 52317).address());
		CodeCheck::RequireChainedCall("load hold", "the Mist Menu's hide", mistHide, REL::RelocationID(80077, 82180).address());
		stl::write_thunk_call<LoadingScreenStart>(start);
		stl::write_thunk_call<LoadingMenuClose>(close);
		stl::write_thunk_call<MistMenuFadeOut>(mistFade);
		stl::write_thunk_call<MistMenuHide>(mistHide);
		stl::detour_thunk<QueuedMessage>(REL::RelocationID(80060, 82168));
		logger::info("[DCLF] load hold installed: the loading menu stays up after each load until DCLF draws its objects");
	}
}
