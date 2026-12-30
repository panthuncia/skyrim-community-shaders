#include "Snapshot/Publication.h"
#include "Snapshot/Holders.h"

#include "HangWatchdog.h"
#include "Snapshot/CopyGroup.h"
#include "Snapshot/CoreFrame.h"
#include "Snapshot/EngineReads.h"
#include "Snapshot/FaceTint.h"
#include "Snapshot/FrameCamera.h"
#include "Snapshot/GameCamera.h"
#include "Snapshot/PrecipitationOcclusion.h"
#include "Snapshot/PresentationClock.h"
#include "Snapshot/Retire.h"
#include "Snapshot/SideEffects.h"
#include "Snapshot/UiCommandStream.h"
#include "StallProbe.h"
#include "State.h"
#include "Testing/Testing.h"

#include "Diagnostics/Capture/Rows.h"
#include "EnginePorts/MainTick.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/FrameClock.h"
#include "RenderGraph/Mode.h"
#include "RenderGraph/Native/Native.h"
#include "RenderGraph/Native/PluginPresents.h"
#include "RenderGraph/Native/RenderScene.h"
#include "RenderGraph/Native/RenderThread.h"
#include "RenderGraph/Native/WaterEffects.h"
#include "Scheduling/EngineTrace.h"
#include "Simulation/Lane/Lane.h"
#include "Simulation/Lane/Physics.h"
#include "Simulation/Publication.h"
#include "Simulation/Step.h"
#include "Utils/AtomicStats.h"
#include "Utils/Clocks.h"
#include "Utils/Game.h"
#include "Utils/GameThread.h"
#include "Utils/MenuState.h"
#include "Utils/Switches.h"
#include "Utils/VersionedRelocation.h"

#include <ORGModuleServices/Async/LatestSlot.h>
#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace Snapshot
{
	namespace Trace = Scheduling::EngineTrace;

	const char* FrameKindName(FrameKind a_kind)
	{
		static constexpr const char* kNames[] = { "world", "menu over world", "main menu", "loading", "movie" };  // in FrameKind's order
		return a_kind < FrameKind::Count ? kNames[static_cast<std::size_t>(a_kind)] : "?";
	}

	namespace
	{
		// Game units in one update. A sprint is about 10 a frame.
		constexpr float kCutDistance = 512.0f;
		// cos(60 degrees) in one update.
		constexpr float kCutTurnCos = 0.5f;
		// Farther than this in one update without a loading screen is a teleport.
		constexpr float kTeleportDistance = FrameCamera::kJumpDistance;
		constexpr std::uint64_t kSideEffectLineUpdates = 600;

		struct Cadence
		{
			enum class Mode : std::uint8_t
			{
				Off,
				Repeat,
				Drop
			};
			Mode mode = Mode::Off;
			std::uint32_t n = 1;
		};

		/** @brief The producers' state, for the thread that holds g_publishing. */
		struct Producer
		{
			std::vector<CaptureFn> captures;
			std::vector<CaptureFn> firstFrames;
			std::vector<UpdateEndFn> updateEnds;
			std::shared_ptr<const FrameSnapshot> previous;   // the last published
			std::shared_ptr<const FrameSnapshot> building;   // the newest game update's, never a frame-only one
			std::shared_ptr<const FrameSnapshot> dropped;    // a routed update the cadence mode dropped
			std::shared_ptr<const FrameSnapshot> updateEnd;  // for UpdateEndAtTick
			bool stepsAtTick = false;                        // whether a routed update's test steps run there too
			std::int64_t pacedNs = 0;                        // the update-rate cap's waits since the last publish
			std::uint64_t nextId = 1;
			RE::FormID previousCell = 0;   // by form id, since an address can be reused
			RE::FormID previousWorld = 0;  // 0 for an interior
			RE::NiPoint3 previousPlayer{};
			bool havePlayer = false;
			std::uint64_t loggedLoads = ~0ull;  // the load epoch of the last stats line
			std::uint64_t updates = 0;          // as the cadence mode counts
			std::uint64_t lineUpdates = 0;      // for the periodic lines
		};

		/** @brief Since the last load's line. Atomic, since the render side adds to them too. */
		struct Stats
		{
			std::atomic<std::uint64_t> published{ 0 }, frameOnly{ 0 }, replaced{ 0 }, adopted{ 0 }, repeats{ 0 }, renders{ 0 };
			std::atomic<std::uint64_t> blocksShared{ 0 }, blocksMade{ 0 }, captureNs{ 0 };
			std::atomic<std::uint32_t> mostFolded{ 0 };
		};

		/** @brief The state of the thread whose Begin adopted the current snapshot. */
		struct Consumer
		{
			std::shared_ptr<const FrameSnapshot> current;
			RenderIdentity render{};
			std::chrono::steady_clock::time_point lastAdopt{};
			std::uint64_t windowSizeServed = 0;  // the newest request's serial
		};

		// Never destroyed: engine references must not be released while the process is torn down.
		Producer& Game()
		{
			static auto* producer = new Producer;
			return *producer;
		}

		Consumer& RenderSide()
		{
			static auto* consumer = new Consumer;
			return *consumer;
		}

		Stats counters;

		// The producer takes back what was not adopted before it posts the next, so the two sides only exchange the pointer.
		org::async::LatestSlot<std::shared_ptr<const FrameSnapshot>>& Slot()
		{
			static auto* slot = new org::async::LatestSlot<std::shared_ptr<const FrameSnapshot>>;
			return *slot;
		}

		std::atomic<std::uint64_t> g_currentId{ 0 };
		std::atomic<std::uint64_t> g_lastGameId{ 0 };
		std::atomic<std::uint64_t> g_loadEpoch{ 0 };
		// The window proc's newest resize request: the width in the low word, and the serial stored last.
		std::atomic<std::uint64_t> g_windowSize{ 0 };
		std::atomic<std::uint64_t> g_windowSizeSerial{ 0 };

		/** @brief A request racing in may pair an older serial with its size, which is harmless. */
		WindowSize PendingWindowSize()
		{
			WindowSize size{};
			size.serial = g_windowSizeSerial.load(std::memory_order_acquire);
			const auto packed = g_windowSize.load(std::memory_order_acquire);
			size.width = static_cast<std::uint32_t>(packed);
			size.height = static_cast<std::uint32_t>(packed >> 32);
			return size;
		}
		// Finding it set is fatal: the producers never overlap (Publication.h).
		std::atomic_flag g_publishing;
		thread_local bool t_inGameUpdate = false;
		std::atomic<bool> g_loadStartedPending{ false };
		// Only a game update takes it: a frame-only snapshot after the load still holds the old world.
		std::atomic<bool> g_loadEndedPending{ false };

		const Cadence& CadenceMode()
		{
			static const Cadence cadence = [] {
				Cadence parsed{};
				const auto value = ::Switches::Value("CS_SNAPSHOT_CADENCE");
				if (value.empty())
					return parsed;
				const auto colon = value.find(':');
				const auto name = value.substr(0, colon);
				std::uint32_t n = 0;
				const auto digits = colon == std::string::npos ? std::string{} : value.substr(colon + 1);
				const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), n);
				const bool number = error == std::errc{} && end == digits.data() + digits.size() && n >= 2 && n <= 16;
				if ((name != "repeat" && name != "drop") || !number)
					RenderGraph::Fatal("snapshot cadence", fmt::format("CS_SNAPSHOT_CADENCE={} is not repeat:N or drop:N with N from 2 to 16", value));
				parsed.mode = name == "repeat" ? Cadence::Mode::Repeat : Cadence::Mode::Drop;
				parsed.n = n;
				logger::info("[Snapshot] CS_SNAPSHOT_CADENCE={}: {}", value,
					parsed.mode == Cadence::Mode::Repeat ? fmt::format("the render half runs {} times for each game update", n) :
														   fmt::format("the render half runs for one game update in {}", n));
				return parsed;
			}();
			return cadence;
		}

		KeepWorldLiveFn keepWorldLive = nullptr;
		bool worldKeptLive = false;

		/** @brief MenuManager's freeze-background test (SE 79938, AE 82075). */
		bool FreezesBackground(RE::UI* a_ui)
		{
			worldKeptLive = keepWorldLive && keepWorldLive();
			using Fn = bool (*)(RE::UI*);
			static REL::Relocation<Fn> freezes{ REL::RelocationID(79938, 82075) };
			return freezes(a_ui);
		}

		/**
		 * @brief The UI's menu map must not be read off the main thread, so the open menus come from Util::MenuState's flags. The freeze test walks the
		 * menu stack, so only the main thread asks it.
		 */
		MenuStates CaptureMenus(bool a_mainThread)
		{
			MenuStates menus{};
			auto* ui = CS_ENGINE_READ(UI, CapturePoint, RE::UI::GetSingleton());
			if (!ui)
				return menus;
			if (a_mainThread)
				Util::MenuState::Watch();
			using Util::MenuState::Menu;
			menus.main = Util::MenuState::Open(Menu::Main);
			menus.loading = Util::MenuState::Open(Menu::Loading);
			menus.map = Util::MenuState::Open(Menu::Map);
			menus.stats = Util::MenuState::Open(Menu::Stats);
			menus.freezesBackground = a_mainThread && FreezesBackground(ui);
			menus.paused = ui->GameIsPaused();
			return menus;
		}

		/** @brief As Main's frame (SE 35556 / AE 36555) decides what it draws. */
		FrameKind MainThreadKind(const MenuStates& a_menus, bool a_has3D)
		{
			return a_menus.freezesBackground ? FrameKind::MenuOverWorld : a_has3D ? FrameKind::World :
			                                                                        FrameKind::MainMenu;
		}

		struct PublishClaim
		{
			PublishClaim()
			{
				if (g_publishing.test_and_set(std::memory_order_acquire))
					RenderGraph::Fatal("snapshot publication", "two producers published a snapshot at the same time");
			}
			~PublishClaim() { g_publishing.clear(std::memory_order_release); }
			PublishClaim(const PublishClaim&) = delete;
			PublishClaim& operator=(const PublishClaim&) = delete;
		};

		/** @brief A quality change sets the VL descriptor again (SE 100299), so it is read at every capture. */
		EngineValues CaptureEngineValues()
		{
			EngineValues values{};
			values.taken = true;
			if (const auto* tes = CS_ENGINE_READ(TES, CapturePoint, RE::TES::GetSingleton()))
				values.interior = tes->interiorCell != nullptr;
			static REL::Relocation<const std::byte* (*)()> descriptor{ REL::RelocationID(100297, 107014) };
			if (const auto* vl = descriptor()) {
				values.volumetricLighting = true;
				std::memcpy(values.volumetricLightingSize.data(), vl + 0x30, sizeof(values.volumetricLightingSize));
			}
			return values;
		}

		void CaptureCameraSample(FrameSnapshot& a_snapshot, const FrameSnapshot* a_previous)
		{
			auto& sample = GameCameraAccess::SampleForCapture(a_snapshot);
			if (const auto* worldCamera = RE::Main::WorldRootCamera())
				FrameCamera::Capture(*worldCamera, sample.view);
			sample.valid = sample.view.valid;
			sample.id = a_snapshot.id;
			sample.timeNs = Util::ClockNs();
			// A paused update's camera stands elsewhere than the running game's, so it is not blended with.
			const CameraSample* before = a_previous && a_previous->gameRan ? &GameCameraAccess::Sample(*a_previous) : nullptr;
			GameCameraAccess::PreviousSampleForCapture(a_snapshot) = before && before->valid && before->id != a_snapshot.id ? *before : CameraSample{};
			auto* camera = CS_ENGINE_READ(Camera, CapturePoint, RE::PlayerCamera::GetSingleton());
			if (!sample.valid || !camera || !camera->currentState)
				return;
			if (camera->IsCurrentState(RE::CameraState::kFirstPerson, RE::CameraState::kFirstPerson)) {
				sample.mode = CameraMode::FirstPerson;
				const auto* first = static_cast<const RE::FirstPersonState*>(camera->currentState.get());
				if (const auto* eye = first->firstPersonCameraObj) {
					sample.firstPersonEye = eye->world.translate;
					sample.hasFirstPersonEye = true;
				}
				return;
			}
			if (camera->IsCurrentState(RE::CameraState::kVATS, RE::CameraState::kVATS)) {
				const auto* vats = RE::VATS::GetSingleton();
				sample.shot = vats && vats->cameraShot ? vats->cameraShot->GetFormID() : 0;
				return;
			}
			if (!camera->IsCurrentState(RE::CameraState::kThirdPerson, RE::CameraState::kThirdPerson) && !camera->IsCurrentState(RE::CameraState::kMount, RE::CameraState::kMount))
				return;
			const auto* third = static_cast<const RE::ThirdPersonState*>(camera->currentState.get());
			if (third->toggleAnimCam)
				return;
			sample.mode = CameraMode::ThirdPerson;
			if (const auto* anchor = third->thirdPersonCameraObj) {
				const auto target = camera->cameraTarget.get();
				sample.pivot = GameCameraAccess::OrbitPivot(*anchor, target.get());
				sample.hasPivot = true;
			}
		}

		/** @brief The core fields and the events they imply. */
		void FillCore(FrameSnapshot& a_snapshot, const FrameSnapshot* a_previous, Producer& a_game)
		{
			a_snapshot.menus = CaptureMenus(true);
			const auto& menus = a_snapshot.menus;
			a_snapshot.gameRan = !menus.paused && Simulation::InUnpausedPass();
			a_snapshot.gameDelta = !a_snapshot.gameRan ? 0.0f : CS_ENGINE_READ(Timer, CapturePoint, Simulation::FrameSeconds());
			a_snapshot.gameTime = (a_previous ? a_previous->gameTime : 0.0) + a_snapshot.gameDelta;
			if (const auto* calendar = CS_ENGINE_READ(Calendar, CapturePoint, RE::Calendar::GetSingleton()))
				a_snapshot.gameDaysPassed = calendar->GetDaysPassed();
			auto* player = CS_ENGINE_READ(Player, CapturePoint, RE::PlayerCharacter::GetSingleton());
			const bool has3D = player && player->Get3D2();
			const auto* cell = player ? player->GetParentCell() : nullptr;
			const RE::FormID cellId = cell ? cell->GetFormID() : 0;
			const auto* world = cell && !cell->IsInteriorCell() ? cell->GetRuntimeData().worldSpace : nullptr;
			const RE::FormID worldId = world ? world->GetFormID() : 0;
			a_snapshot.interior = Util::ShowsInterior(cell);
			a_snapshot.worldLoaded = has3D && cell;
			// Taken before the water update (WaterEffects::Capture), whose reflection cube hides the player's current root.
			const auto shown = [&](bool a_firstPerson) {
				const auto* root = player ? player->Get3D1(a_firstPerson) : nullptr;
				return root && !root->GetFlags().any(RE::NiAVObject::Flag::kHidden);
			};
			a_snapshot.firstPersonShown = shown(true);
			a_snapshot.thirdPersonShown = shown(false);
			a_snapshot.kind = MainThreadKind(menus, has3D);
			a_snapshot.loadEpoch = LoadEpoch();
			a_snapshot.engine = CaptureEngineValues();

			// Main::SetupSunAndSky's game half sets the camera's FOV and moves the sky with it, so it runs before the camera is taken.
			if (a_snapshot.kind == FrameKind::World)
				RenderGraph::Engine::Native::WaterEffects::SetupSunAndSky();
			CaptureCameraSample(a_snapshot, a_previous);
			a_snapshot.motionInterp = PresentationClock::LatchCapture();

			auto& events = a_snapshot.events;
			events.gameDelta = a_snapshot.gameDelta;
			events.windowSize = PendingWindowSize();
			const bool loadStarted = g_loadStartedPending.exchange(false, std::memory_order_acq_rel);
			const bool loadEnded = g_loadEndedPending.exchange(false, std::memory_order_acq_rel);
			events.breaksHistory = loadStarted || loadEnded;
			if (!a_previous)
				return;
			const auto& main = GameCameraAccess::Main(a_snapshot);
			const auto& before = GameCameraAccess::Main(*a_previous);
			// The world map's camera flies farther than kCutDistance a frame, but it is one moving view. Opening and closing the map still count.
			const bool mapStaysOpen = menus.map && a_previous->menus.map;
			if (main.valid && before.valid && !mapStaysOpen) {
				// Skyrim cameras look down their local X, the rotation's first column.
				const float turn = main.rotation.entry[0][0] * before.rotation.entry[0][0] + main.rotation.entry[1][0] * before.rotation.entry[1][0] +
				                   main.rotation.entry[2][0] * before.rotation.entry[2][0];
				events.breaksHistory |= main.position.GetSquaredDistance(before.position) > kCutDistance * kCutDistance || turn < kCutTurnCos;
			}
			if (player && has3D) {
				const auto position = player->GetPosition();
				const bool moved = a_game.havePlayer && position.GetSquaredDistance(a_game.previousPlayer) > kTeleportDistance * kTeleportDistance;
				// Walking into the next exterior cell is not a teleport, or every history would reset at each border.
				const bool sameWorld = worldId != 0 && worldId == a_game.previousWorld;
				const bool cellChanged = a_game.havePlayer && cellId != a_game.previousCell && !sameWorld;
				events.breaksHistory |= moved || cellChanged;
				a_game.previousPlayer = position;
				a_game.previousCell = cellId;
				a_game.previousWorld = worldId;
				a_game.havePlayer = true;
			}
		}

		void LogStats(const FrameSnapshot& a_snapshot, const char* a_why)
		{
			const auto published = counters.published.exchange(0);
			const auto frameOnly = counters.frameOnly.exchange(0);
			const auto ns = counters.captureNs.exchange(0);
			logger::info(
				"[Snapshot] {} (load epoch {}, snapshot {}, {}): {} published ({} frame-only: loading screen, movie or outside an update), {} adopted, "
				"{} replaced unadopted (at most {} updates in one), {} render frames, {} repeats; blocks {} shared, {} new; capture {:.1f} us a game snapshot; "
				"{} menu reads before the menu flags were watched (total)",
				a_why, a_snapshot.loadEpoch, a_snapshot.id, FrameKindName(a_snapshot.kind), published, frameOnly, counters.adopted.exchange(0), counters.replaced.exchange(0),
				counters.mostFolded.exchange(0), counters.renders.exchange(0), counters.repeats.exchange(0), counters.blocksShared.exchange(0), counters.blocksMade.exchange(0),
				published > frameOnly ? static_cast<double>(ns) / 1000.0 / static_cast<double>(published - frameOnly) : 0.0,
				Util::MenuState::UnwatchedReads());
			logger::info("{}", Retire::TakeStatsLine());
		}

		/** @brief The update's game-side end and a routed update's test steps. Main thread, once the frame's jobs and the copy group are joined. */
		void UpdateEndAtTick()
		{
			auto& game = Game();
			auto snapshot = std::exchange(game.updateEnd, nullptr);
			if (!snapshot)
				return;
			const bool outer = std::exchange(t_inGameUpdate, true);
			for (const auto fn : game.updateEnds)
				fn(*snapshot);
			if (std::exchange(game.stepsAtTick, false))
				Testing::OnGamePresent();
			t_inGameUpdate = outer;
			Retire::LetGo(std::move(snapshot));
		}

		::Diagnostics::Capture::Rows updateRows{ "motion/updates.csv",
			"ms,snapshot,world,paused,interval_ms,cap_wait_ms,work_ms,captured_ms,capture_to_publish_ms,game_delta_ms,game_time_s,step,steps,step_ms,"
			"step_time_s,step_sealed_ms,player_x,player_y,player_z,player_speed,camera_x,camera_y,camera_z",
			"  A row per game update, at its publish. Uneven intervals here with even renders come from the game thread. step is the simulation\n"
			"  step the update carries." };

		/** @brief The update's row of motion/updates.csv, while a capture records. Game thread. */
		void RecordUpdate(const FrameSnapshot& a_snapshot, Producer& a_game)
		{
			using ::Diagnostics::Capture::Rows;
			const double paced = static_cast<double>(std::exchange(a_game.pacedNs, 0)) * 1e-6;
			if (!Rows::Active())
				return;
			// The row before, for the interval and the speed.
			static struct
			{
				std::uint32_t window = 0;
				double published = 0.0, captured = 0.0;
				std::uint64_t step = 0;
				RE::NiPoint3 player{};
			} last;
			const auto& sample = GameCameraAccess::Sample(a_snapshot);
			const auto& camera = sample.view.position;
			const auto& player = a_game.previousPlayer;
			const double published = Rows::Ms(std::chrono::duration_cast<std::chrono::nanoseconds>(a_snapshot.published.time_since_epoch()).count());
			const double captured = Rows::Ms(sample.timeNs);
			const bool follows = last.window == Rows::Window();
			const double interval = follows ? captured - last.captured : 0.0;
			const double speed = interval > 0.0 ? player.GetDistance(last.player) / (interval * 1e-3) : 0.0;
			const auto* step = a_snapshot.sim.get();
			const std::uint64_t stepId = step ? step->id : 0;
			updateRows.Add(fmt::format(
				"{:.3f},{},{:d},{:d},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{:.6f},{},{},{:.3f},{:.6f},{:.3f},{:.3f},{:.3f},{:.3f},{:.1f},{:.3f},{:.3f},{:.3f}",
				published, a_snapshot.id, a_snapshot.kind == FrameKind::World, a_snapshot.menus.paused, interval, paced, follows ? published - last.published - paced : 0.0,
				captured, published - captured, a_snapshot.gameDelta * 1000.0f, a_snapshot.gameTime, stepId, follows ? stepId - last.step : 0,
				step ? step->seconds * 1000.0f : 0.0f, step ? step->time : 0.0, step && step->sealNs ? Rows::Ms(step->sealNs) : 0.0, player.x, player.y, player.z,
				speed, camera.x, camera.y, camera.z));
			last = { Rows::Window(), published, captured, stepId, player };
		}

		void Supersede(const FrameSnapshot& a_older, FrameSnapshot& a_fresh)
		{
			a_fresh.events.MergeOlder(a_older.events);
			RenderGraph::Engine::Native::RenderThread::Superseded(a_older, a_fresh);
		}

		/** @brief From here on nobody writes a_fresh. */
		std::shared_ptr<const FrameSnapshot> Publish(std::shared_ptr<FrameSnapshot>&& a_fresh)
		{
			const auto replace = [&](std::shared_ptr<const FrameSnapshot> a_older) {
				Supersede(*a_older, *a_fresh);
				counters.replaced.fetch_add(1, std::memory_order_relaxed);
				Retire::LetGo(std::move(a_older));
			};
			if (const auto unadopted = Slot().Take())
				replace(std::move(*unadopted));
			Util::AtomicMax(counters.mostFolded, a_fresh->events.gameUpdates);
			if (auto dropped = std::move(Game().dropped))
				replace(std::move(dropped));
			a_fresh->published = std::chrono::steady_clock::now();
			StallProbe::OnPublish(std::chrono::duration_cast<std::chrono::nanoseconds>(a_fresh->published.time_since_epoch()).count());
			if (a_fresh->sub == 0)
				RecordUpdate(*a_fresh, Game());
			std::shared_ptr<const FrameSnapshot> published = std::move(a_fresh);
			Retire::LetGo(std::exchange(Game().previous, published));
			Slot().Post(std::make_unique<std::shared_ptr<const FrameSnapshot>>(published));
			counters.published.fetch_add(1, std::memory_order_relaxed);
			return published;
		}

		/** @brief Building() returns the snapshot from here on. */
		std::shared_ptr<FrameSnapshot> Build()
		{
			ZoneScopedN("CS.Snapshot.Capture");
			// HDT-SMP's read window, open since the temp effects call, ends here, with its bone writes done.
			Simulation::Publication::CaptureBegins();
			Simulation::Lane::CaptureBegins();
			const PublishClaim claim;
			const EngineReads::CaptureScope scope;
			const auto start = std::chrono::steady_clock::now();
			auto& game = Game();
			const FrameSnapshot* previous = game.previous.get();
			auto fresh = std::make_shared<FrameSnapshot>();
			fresh->id = game.nextId++;
			fresh->sim = Simulation::Publication::Take();
			{
				const StallProbe::SlowScope slow("capture: core fields");
				FillCore(*fresh, previous, game);
			}
			if (StallProbe::On())
				StallProbe::OnCapture(fresh->id, GameCameraAccess::Main(*fresh).rotation);
			fresh->ui = std::make_shared<const UiCommandStream>();
			Builder builder(*fresh, previous);
			// First: feature captures may read it through Builder::Built().
			{
				const StallProbe::SlowScope slow("capture: core block");
				CaptureCore(builder);
			}
			// Writes the engine's water state, which the feature captures read.
			{
				const StallProbe::SlowScope slow("capture: water effects");
				RenderGraph::Engine::Native::WaterEffects::Capture(*fresh);
			}
			for (const auto capture : game.captures) {
				const StallProbe::SlowScope slow("capture: feature", reinterpret_cast<const void*>(capture));
				capture(builder);
			}
			counters.blocksShared.fetch_add(builder.shared, std::memory_order_relaxed);
			counters.blocksMade.fetch_add(builder.made, std::memory_order_relaxed);
			counters.captureNs.fetch_add(static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count()),
				std::memory_order_relaxed);
			g_lastGameId.store(fresh->id, std::memory_order_release);
			Retire::LetGo(std::exchange(game.building, fresh));
			return fresh;
		}

		void LogFirst(const FrameSnapshot& a_snapshot)
		{
			if (std::exchange(Game().loggedLoads, a_snapshot.loadEpoch) != a_snapshot.loadEpoch)
				LogStats(a_snapshot, a_snapshot.id == 1 ? "first snapshot" : "after a load");
		}

		/** @brief 1 outside the cadence test mode. Main thread. */
		std::uint32_t RendersThisUpdate()
		{
			const auto& cadence = CadenceMode();
			const auto update = Game().updates++;
			if (cadence.mode == Cadence::Mode::Repeat)
				return cadence.n;
			return cadence.mode == Cadence::Mode::Drop && update % cadence.n ? 0u : 1u;
		}

		struct MainUpdate_DrawFrame
		{
			static void thunk(RE::Main* a_main)
			{
				// From here to the frame-job wait, the frame's jobs run beside the main thread, so game writes post to the main tick.
				const GameThread::BesideJobsScope besideJobs;
				const Trace::Scope traced(Trace::Part::GameHalf);
				HangWatchdog::OnMainUpdate();
				auto fresh = [] {
					const Trace::Scope capture(Trace::Part::Capture);
					const StallProbe::Scope probe(StallProbe::CsPart::Capture);
					return Build();
				}();
				Testing::OnGameUpdate();
				SideEffects::AfterCapture(*fresh);
				const bool outer = std::exchange(t_inGameUpdate, true);
				const auto renders = RendersThisUpdate();
				namespace Routed = RenderGraph::Engine::Native::RenderThread;
				if (Routed::Routes(*fresh)) {
					RoutedUpdate(a_main, std::move(fresh), renders);
					t_inGameUpdate = outer;
					EndUpdate(Routed::Running());
					return;
				}
				// The render thread renders the newest publish, and this one has no routed payload. An earlier update may have been routed.
				Routed::Park();
				const auto published = Publish(std::move(fresh));
				LogFirst(*published);
				// A load that starts inside a render (a console coc) ends the repeats: the kept scene lists still name the cells it unloaded.
				const auto epoch = LoadEpoch();
				std::uint32_t rendered = 0;
				{
					const SideEffects::RenderHalfScope scope;
					for (; rendered < renders && LoadEpoch() == epoch; ++rendered) {
						StallProbe::OnLookHop(StallProbe::LookHop::DrawIn, 0.0f, 0.0f, published->id);
						{
							const Trace::Scope drawn(Trace::Part::EngineFrame);
							func(a_main);
						}
						StallProbe::OnLookHop(StallProbe::LookHop::DrawOut, 0.0f, 0.0f, published->id);
					}
				}
				// Releases the engine's next writers (stages 5-9).
				SideEffects::AtSeal(rendered);
				CopyGroup::Seal(rendered);
				Game().updateEnd = Game().previous;
				t_inGameUpdate = outer;
				EndUpdate(false);
			}

			/** @brief CS's game frame in place of Main::DrawFrame, then the publish with the frame's payload and its renders. */
			static void RoutedUpdate(RE::Main* a_main, std::shared_ptr<FrameSnapshot> a_fresh, std::uint32_t a_renders)
			{
				namespace Routed = RenderGraph::Engine::Native::RenderThread;
				{
					const StallProbe::Scope probe(StallProbe::CsPart::GameFrame);
					const Trace::Scope traced(Trace::Part::GameFrame);
					a_fresh->nativeFrame = Routed::GameFrame(a_main, *a_fresh);
				}
				// Releases the engine's next writers (stages 5-9). The game-side end can run engine code, which must not run beside them (UpdateEndAtTick).
				SideEffects::AtSeal(a_renders);
				CopyGroup::Seal(a_renders);
				Game().updateEnd = a_fresh;
				Game().stepsAtTick = true;
				const bool interfaceInline = static_cast<const Routed::FramePayload*>(a_fresh->nativeFrame.get())->interfaceInline;
				// Dropped by the cadence mode, so its events go to the next update's.
				if (!a_renders) {
					if (Game().dropped)
						Supersede(*Game().dropped, *a_fresh);
					Retire::LetGo(std::exchange(Game().dropped, std::move(a_fresh)));
					return;
				}
				// The producer draws the interface itself, and lockstep has no render thread, so this thread renders the update.
				const bool renderHere = interfaceInline || RenderGraph::Mode::Lockstep();
				if (renderHere) {
					if (interfaceInline)
						Routed::Park();
					Routed::RunEndCallHook();
					LogFirst(*Publish(std::move(a_fresh)));
					const Trace::Scope drawn(Trace::Part::EngineFrame);
					Routed::RenderHalf();
					return;
				}
				LogFirst(*Publish(std::move(a_fresh)));
				Routed::OnPublished();
				// Other plugins' hooks on Renderer::End and on the swap chain's Present, on this thread and in the engine's order. The snapshot was captured
				// before them, so nothing they do belongs to it. After the publish, a hook that takes long delays only the next update.
				Routed::RunEndTimerHooks();
				Routed::RunEndCallHook();
				RenderGraph::Engine::Native::PluginPresents::RunAtUpdateEnd();
			}

			/** @brief a_paced: waits for the update-rate cap while the render thread renders. */
			static void EndUpdate(bool a_paced)
			{
				if (a_paced)
					PaceGameUpdate();
				if (++Game().lineUpdates % kSideEffectLineUpdates)
					return;
				namespace Native = RenderGraph::Engine::Native;
				for (const auto& line : { SideEffects::TakeStatsLine(), CopyGroup::TakeStatsLine(), Native::WaterEffects::TakeStatsLine(), Native::RenderThread::TakeStatsLine(),
						 Native::PluginPresents::TakeStatsLine() })
					if (!line.empty())
						logger::info("{}", line);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};
	}

	void RegisterCapture(CaptureFn a_capture) { Game().captures.push_back(a_capture); }

	void RegisterFirstFramesCapture(CaptureFn a_capture) { Game().firstFrames.push_back(a_capture); }

	void RegisterUpdateEnd(UpdateEndFn a_fn) { Game().updateEnds.push_back(a_fn); }

	void InstallHooks()
	{
		stl::write_thunk_call<MainUpdate_DrawFrame>(REL::RelocationID(35565, 36564).address() + Util::VersionedRelocation::Select(0x5D2, 0xA97, 0xAA9));
		CopyGroup::Install();
		const auto require = [](bool a_hooked, const char* a_what, const char* a_why) {
			if (!a_hooked)
				RenderGraph::Fatal(a_what, fmt::format("the frame-job wait is not hooked, so {}", a_why));
		};
		namespace MainTick = RenderGraph::Engine::MainTick;
		require(MainTick::AddFirst("the update's copy group end", [] { CopyGroup::EndUpdate(); }), "snapshot lifetimes", "the update's copy group would never end");
		require(MainTick::Add("the snapshot update's end", [] { UpdateEndAtTick(); }), "snapshot lifetimes", "the update would never end");
		// Only once the frame jobs are joined: they (the cell animations, Havok) would race an engine object's last release.
		require(MainTick::AddIdle("the snapshot retire queue's engine lane", [] { Retire::DrainEngine(); }), "snapshot lifetimes", "engine references would never be let go");
		SideEffects::InstallHooks();
		require(MainTick::AddFirst("the post-render list's main-thread jobs", [] { SideEffects::AtFrameJobsJoined(); }), "snapshot side effects",
			"the sky, shared particle and grass jobs would never run");
		FaceTint::InstallHooks();
		RegisterCapture(&PrecipitationOcclusion::Capture);
		RenderGraph::Engine::Native::WaterEffects::InstallHooks();
		RenderGraph::Engine::Native::Scene::InstallHooks();
		RenderGraph::Engine::Native::RenderThread::InstallHooks();
		(void)CadenceMode();
		logger::info("[Snapshot] frame snapshots: published at Main::Update's call of Main::DrawFrame, adopted at Renderer::Begin");
	}

	void CaptureFrame(FrameSource a_source)
	{
		ZoneScopedN("CS.Snapshot.CaptureFrame");
		const PublishClaim claim;
		const EngineReads::CaptureScope scope;
		auto& game = Game();
		const FrameSnapshot* previous = game.previous.get();
		auto fresh = previous ? std::make_shared<FrameSnapshot>(*previous) : std::make_shared<FrameSnapshot>();
		fresh->sub = previous ? previous->sub + 1 : 1;
		fresh->gameDelta = 0.0f;
		fresh->events = {};
		fresh->events.gameUpdates = 0;
		fresh->loadEpoch = LoadEpoch();
		fresh->menus = CaptureMenus(a_source == FrameSource::MainThread);
		fresh->gameRan = fresh->gameRan && !fresh->menus.paused;
		fresh->motionInterp = PresentationClock::LatchCapture();
		switch (a_source) {
		case FrameSource::MainThread:
			{
				auto* player = CS_ENGINE_READ(Player, CapturePoint, RE::PlayerCharacter::GetSingleton());
				const bool has3D = player && player->Get3D2();
				fresh->worldLoaded = has3D && player->GetParentCell();
				fresh->kind = MainThreadKind(fresh->menus, has3D);
				fresh->engine = CaptureEngineValues();
				break;
			}
		case FrameSource::LoadingScreen:
			fresh->kind = FrameKind::Loading;
			break;
		case FrameSource::Movie:
			fresh->kind = FrameKind::Movie;
			break;
		}
		// Id 0 means no game update yet. Later frames keep the last update's blocks.
		if (fresh->id == 0 && a_source != FrameSource::Movie) {
			Builder builder(*fresh, previous);
			for (const auto capture : game.firstFrames)
				capture(builder);
		}
		fresh->ui = std::make_shared<const UiCommandStream>();
		fresh->nativeFrame = nullptr;
		fresh->events.breaksHistory = g_loadStartedPending.exchange(false, std::memory_order_acq_rel);
		fresh->events.windowSize = PendingWindowSize();
		counters.frameOnly.fetch_add(1, std::memory_order_relaxed);
		Publish(std::move(fresh));
	}

	void Adopt()
	{
		// Renderer::Lock, or parking native's render thread, keeps adoptions from overlapping.
		auto& side = RenderSide();
		// The cadence mode's repeat: a routed snapshot renders N times before a newer one is taken.
		const bool hold = CadenceMode().mode == Cadence::Mode::Repeat && side.current && side.current->nativeFrame &&
		                  RenderGraph::Engine::Native::RenderThread::OnRenderThread() && side.render.rendersOfSnapshot < CadenceMode().n;
		const auto now = std::chrono::steady_clock::now();
		const auto lastRendered = side.render.frame;
		side.render.delta = side.lastAdopt.time_since_epoch().count() ? std::chrono::duration<float>(now - side.lastAdopt).count() : 0.0f;
		side.lastAdopt = now;
		side.render.frame = RenderGraph::FrameClock::BeginFrame();
		counters.renders.fetch_add(1, std::memory_order_relaxed);
		Retire::DrainRender();
		if (auto taken = hold ? nullptr : Slot().Take()) {
			// It never renders again, so it retires once the GPU finished its last frame.
			Retire::RenderedSnapshot(std::exchange(side.current, std::move(*taken)), lastRendered);
			side.render.repeat = false;
			side.render.rendersOfSnapshot = 1;
			++side.render.adoptions;
			g_currentId.store(side.current->id, std::memory_order_release);
			counters.adopted.fetch_add(1, std::memory_order_relaxed);
			return;
		}
		side.render.repeat = side.current != nullptr;
		++side.render.rendersOfSnapshot;
		if (side.render.repeat)
			counters.repeats.fetch_add(1, std::memory_order_relaxed);
	}

	namespace
	{
		void NoteOffThreadCurrent(const std::source_location& a_where)
		{
			static std::mutex lock;
			static std::vector<std::pair<const char*, std::uint32_t>> seen;
			{
				std::scoped_lock guard(lock);
				const std::pair<const char*, std::uint32_t> site{ a_where.file_name(), a_where.line() };
				// By text, since a build without string pooling may have the name at two addresses.
				if (std::ranges::any_of(seen, [&](const auto& a_seen) { return std::string_view(a_seen.first) == site.first && a_seen.second == site.second; }))
					return;
				seen.push_back(site);
			}
			logger::error("[Snapshot] Current() read off the render thread while it renders, a race with its adoption: {}:{} ({})", a_where.file_name(),
				a_where.line(), a_where.function_name());
		}
	}

	const std::shared_ptr<const FrameSnapshot>& Current(std::source_location a_where)
	{
		if (RenderGraph::Engine::Native::RenderThread::Running() && !RenderGraph::Engine::Native::RenderThread::OnRenderThread()) [[unlikely]]
			NoteOffThreadCurrent(a_where);
		return RenderSide().current;
	}

	std::uint64_t CurrentId() { return g_currentId.load(std::memory_order_acquire); }

	const std::shared_ptr<const FrameSnapshot>& Building() { return Game().building; }

	const RenderIdentity& Render() { return RenderSide().render; }

	float VisualDelta()
	{
		const auto& side = RenderSide();
		return side.current && !side.current->menus.paused ? side.render.delta : 0.0f;
	}

	bool InGameUpdate() { return t_inGameUpdate; }

	float GameStep()
	{
		const auto& side = RenderSide();
		return side.current && !side.render.repeat ? side.current->events.gameDelta : 0.0f;
	}

	bool HistoryBreak()
	{
		const auto& side = RenderSide();
		if (!side.current || side.render.repeat)
			return false;
		return side.current->events.breaksHistory;
	}

	void NoteWindowResize(std::uint32_t a_width, std::uint32_t a_height)
	{
		g_windowSize.store(std::uint64_t(a_width) | (std::uint64_t(a_height) << 32), std::memory_order_release);
		g_windowSizeSerial.fetch_add(1, std::memory_order_acq_rel);
	}

	bool WindowResizeToApply(std::uint32_t& a_width, std::uint32_t& a_height)
	{
		auto& side = RenderSide();
		if (!side.current)
			return false;
		const auto& size = side.current->events.windowSize;
		if (size.serial <= side.windowSizeServed)
			return false;
		side.windowSizeServed = size.serial;
		a_width = size.width;
		a_height = size.height;
		return true;
	}

	std::uint64_t LastGameId() { return g_lastGameId.load(std::memory_order_acquire); }

	void PaceGameUpdate()
	{
		Testing::UpdateJitter jitterAfter;
		using clock = std::chrono::steady_clock;
		static clock::time_point next{};
		const auto cap = globals::state->updateRateCap.load(std::memory_order_relaxed);
		const auto now = clock::now();
		if (!cap) {
			next = {};
			return;
		}
		const auto period = std::chrono::duration_cast<clock::duration>(std::chrono::duration<double>(1.0 / static_cast<double>(cap)));
		// An update that fell a whole slot behind starts the slots again rather than catching up in a burst.
		if (next == clock::time_point{} || now > next + period)
			next = now;
		if (now < next) {
			ZoneScopedN("CS.Snapshot.UpdateRateWait");
			const StallProbe::Scope probe(StallProbe::CsPart::PaceWait);
			const Trace::Scope traced(Trace::Part::RateCap);
			static const HANDLE timer = [] {
				const HANDLE made = ::CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
				if (!made)
					RenderGraph::Fatal("snapshot publication", fmt::format("the update-rate cap's timer could not be made (error {})", ::GetLastError()));
				return made;
			}();
			// Relative, in 100 ns units.
			LARGE_INTEGER due{};
			due.QuadPart = -(std::max<LONGLONG>)(1, std::chrono::duration_cast<std::chrono::nanoseconds>(next - now).count() / 100);
			// The lane tail's Havok step may start while the main thread sleeps here.
			Simulation::Physics::IdleBegin();
			const bool waited = ::SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE) && ::WaitForSingleObject(timer, INFINITE) == WAIT_OBJECT_0;
			Simulation::Physics::IdleEnd();
			if (!waited)
				RenderGraph::Fatal("snapshot publication", fmt::format("the update-rate cap's wait failed (error {})", ::GetLastError()));
			const auto wait = clock::now() - now;
			RenderGraph::Engine::Native::RenderThread::CountWait(RenderGraph::Engine::Native::RenderThread::Wait::UpdateCap, wait);
			Game().pacedNs += std::chrono::duration_cast<std::chrono::nanoseconds>(wait).count();
		}
		next += period;
	}

	void OnLoadingScreen(bool a_active)
	{
		if (a_active) {
			g_loadEpoch.fetch_add(1, std::memory_order_acq_rel);
			g_loadStartedPending.store(true, std::memory_order_release);
		} else {
			g_loadEndedPending.store(true, std::memory_order_release);
		}
	}

	void RegisterKeepWorldLive(KeepWorldLiveFn a_fn) { keepWorldLive = a_fn; }
	bool WorldKeptLive() { return worldKeptLive; }

	std::uint64_t LoadEpoch() { return g_loadEpoch.load(std::memory_order_acquire); }
}
