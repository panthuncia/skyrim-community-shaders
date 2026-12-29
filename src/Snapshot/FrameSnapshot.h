#pragma once

#include "Snapshot/Events.h"
#include "Snapshot/Retire.h"
#include "Snapshot/Ticks.h"

#include <array>
#include <chrono>
#include <concepts>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>

namespace Simulation::Publication
{
	struct Step;
}

/**
 * @brief Everything a produced frame reads of the game, copied out on the game thread and immutable once published. It holds no pointer into
 * live engine state the game may change.
 *
 * - Built once per game update (Snapshot/Publication.h): the core fields, then a block from each registered feature capture. A frame no
 *   game update stands for gets a frame-only snapshot from Snapshot::CaptureFrame.
 * - Published: the latest wins. The events of one that was never adopted are merged into its successor, so none is lost.
 * - Adopted at the render frame's start, on the thread that renders. Recording code reads only Snapshot::Current(). A frame that finds
 *   nothing new repeats the snapshot it had.
 * - Retired through Snapshot/Retire.h, so engine references a block holds are released where the engine allows it.
 *
 * Anything that means "a new game frame" keys by the snapshot's id, never by a render counter.
 */
namespace Snapshot
{
	/** @brief What kind of frame the game asked for. */
	enum class FrameKind : std::uint8_t
	{
		World,          // no menu freezes the background and the player has 3D (also under a loading menu held open)
		MenuOverWorld,  // a menu freezes the background
		MainMenu,       // neither, also at startup
		Loading,        // on the serving thread
		Movie,          // BSMoviePlayer::Tick, on any thread
		Count
	};

	const char* FrameKindName(FrameKind a_kind);

	/** @brief What the frame driver observes as frame variables. A loading screen's or a movie's snapshot keeps the last. */
	struct EngineValues
	{
		bool taken = false;
		bool interior = false;
		bool volumetricLighting = false;                        // the VL descriptor (SE 100297, AE 107014) exists
		std::array<std::uint32_t, 3> volumetricLightingSize{};  // width, height and depth (+0x30)
	};

	struct MenuStates
	{
		bool main = false;
		bool loading = false;
		bool map = false;
		bool stats = false;
		bool console = false;
		bool freezesBackground = false;  // MenuManager's test, as Main::DrawFrame asks it
		bool paused = false;
		std::uint32_t open = 0;  // menus on the stack

		bool operator==(const MenuStates&) const = default;
	};

	/** @brief The views a snapshot carries cameras for. The capture fills Main. Cube faces and shadow views get rows when ported. */
	enum class ViewId : std::uint8_t
	{
		Main,
		Count
	};

	struct CameraView
	{
		bool valid = false;
		float worldToCam[4][4]{};
		RE::NiPoint3 position{};
		RE::NiMatrix3 rotation{};
		RE::NiFrustum frustum{};
		RE::NiRect<float> port{};
		// As BSGraphics::State::SetCameraData makes them, row-major and unjittered.
		std::array<float, 16> view{}, proj{}, viewProj{};
	};

	/** @brief The cameras by view. */
	struct Cameras
	{
		std::array<CameraView, static_cast<std::size_t>(ViewId::Count)> current{};

		const CameraView& Current(ViewId a_view) const { return current[static_cast<std::size_t>(a_view)]; }
	};

	/** @brief How the presentation blend places the main camera. */
	enum class CameraMode : std::uint8_t
	{
		Locked,       // a state that does not follow look input (furniture, vanity, killcam, transitions): position and rotation blend
		FirstPerson,  // the eye blends
		ThirdPerson   // also mounted: the pivot and the eye's offset from it in camera space blend
	};

	struct CameraSample
	{
		bool valid = false;
		std::uint64_t id = 0;     // the snapshot's
		std::int64_t timeNs = 0;  // steady_clock at the capture
		CameraView view{};
		CameraMode mode = CameraMode::Locked;
		std::uint32_t shot = 0;  // the killcam's camera shot (a form id), or 0. A new shot is a cut, however near it stands
		bool hasPivot = false;   // third person (GameCameraAccess::OrbitPivot)
		RE::NiPoint3 pivot{};
		// FirstPersonState::firstPersonCameraObj's world position, which the engine draws the first-person view from. It moves with the
		// skeleton's last world update, so while running it trails the world camera by about one update's step.
		bool hasFirstPersonEye = false;
		RE::NiPoint3 firstPersonEye{};
	};

	/**
	 * @brief One line per block: a struct with `static constexpr BlockId kId` and an operator==, copied from game data by its feature's capture.
	 * Blocks are values: no engine pointers, nothing the game may change.
	 */
	enum class BlockId : std::uint16_t
	{
		Wind,       // Wind.h, Wind::Block
		CoreFrame,  // Snapshot/CoreFrame.h, the shared frame state's game data
		// Sky, atmosphere and lighting.
		SkySync,                 // Features/SkySync.h, SkySync::Block
		PhysicalSky,             // Features/PhysicalSky.h, PhysicalSky::Block
		ProceduralSun,           // Features/ProceduralSun.h, ProceduralSun::Block
		ProceduralAurora,        // Features/ProceduralAurora.h, ProceduralAurora::Block
		AtmosphericOptics,       // Features/AtmosphericOptics.h, AtmosphericOptics::Block
		RealRain,                // Features/RealRain.h, RealRain::Block
		ExtendedHorizon,         // Features/ExtendedHorizon.h, ExtendedHorizon::Block
		CloudShadows,            // Features/CloudShadows.h, CloudShadows::Block
		TerrainShadows,          // Features/TerrainShadows.h, TerrainShadows::Block
		ExtendedMaterials,       // Features/ExtendedMaterials.h, ExtendedMaterials::Block
		InteriorSun,             // Features/InteriorSun.h, InteriorSun::Block
		WetnessEffects,          // Features/WetnessEffects.h, WetnessEffects::Block
		PrecipitationOcclusion,  // Snapshot/PrecipitationOcclusion.h, Snapshot::PrecipitationOcclusion::Block
		// The post group: post-processing, upscaling and the other non-DCLF features.
		GrassCollision,  // Features/GrassCollision.h, GrassCollision::Block
		UnifiedWater,    // Features/UnifiedWater.h, UnifiedWater::Block
		PostProcessing,  // Features/PostProcessing.h, PostProcessing::Block
		Effects11,       // Features/Effects11.h, Effects11::Block
		ImageSpace,      // EnginePorts/ImageSpace/ImageSpaceBlock.h, RenderGraph::Engine::ImageSpace::Block
		// The scene.
		ScreenBlood,  // Features/DrawcallLimitFix/Features/BloodSplatter/BloodSplatter.h, DCLF::Features::BloodSplatter::Block
		SunQuery,     // Features/DrawcallLimitFix/Features/Sky/Sky.h, DCLF::Features::Sky::SunQueryBlock
		RenderWorld,  // RenderGraph/Native/WorldPass.h, RenderGraph::Engine::Native::WorldPass::Block
		FaceTint,     // Snapshot/FaceTint.h, Snapshot::FaceTint::Block
		WaterPort,    // Features/DrawcallLimitFix/Features/Water/Port/WaterPort.h, DCLF::Features::Water::Port::GameBlock
		// The post.
		VolumetricLightingRender,  // Features/VolumetricLighting/VolumetricLightingPasses.h, VolumetricLightingPasses::Block
		// Characters.
		SkinWetness,  // Features/Skin.h, Skin::WetnessBlock
		// Camera Latency Fix.
		LookCamera,  // Features/CameraLatencyFix/LateLook.h, CameraLatency::LateLook::LookCamera
		// Scene settings.
		SceneSettings,  // CSEditor/SceneManager/SceneSettingsManager.h, SceneSettingsManager::ContextBlock
		Count
	};

	inline constexpr std::size_t kBlocks = static_cast<std::size_t>(BlockId::Count);

	template <class T>
	concept FeatureBlock = std::is_same_v<std::remove_cv_t<decltype(T::kId)>, BlockId> && std::is_copy_constructible_v<T> &&
	                       requires(const T& a, const T& b) {
							   { a == b } -> std::convertible_to<bool>;
						   };

	struct UiCommandStream;

	/**
	 * @brief One render frame's game data. A frame-only snapshot keeps the last game update's id and world data and takes the next sub, so (id, sub)
	 * orders every snapshot. It has its own kind, menus, load epoch, events and UI stream.
	 */
	struct FrameSnapshot
	{
		std::uint64_t id = 0;    // one more per game update, 0 before the first
		std::uint32_t sub = 0;   // 0 for a game update's snapshot
		double gameTime = 0.0;   // seconds since the session started, less the paused ones
		float gameDelta = 0.0f;  // seconds, 0 while paused
		// Not paused when the update began, nor at the capture. False in the update that closes a pausing menu, whose camera is still the paused one.
		bool gameRan = false;
		float gameDaysPassed = 0.0f;  // the calendar's, with the time of day in the fraction
		FrameKind kind = FrameKind::MainMenu;
		std::uint64_t loadEpoch = 0;  // loading screens begun this session
		MenuStates menus{};
		bool interior = false;          // Util::ShowsInterior
		bool worldLoaded = false;       // the player has 3D and a cell, so a frozen menu can draw the world behind it
		bool firstPersonShown = false;  // the player's first-person root is not hidden (Main::RenderPlayerView's test)
		bool thirdPersonShown = false;  // the third-person root's
		bool motionInterp = false;      // PresentationClock::LatchCapture
		EngineValues engine{};
		std::shared_ptr<const UiCommandStream> ui;                 // set at the update's DrawInterface end
		std::shared_ptr<const void> nativeFrame;                   // a routed update's render payload (Native/RenderThread.h), else null
		std::shared_ptr<const Simulation::Publication::Step> sim;  // the newest simulation step
		std::chrono::steady_clock::time_point published{};
		Events events{};
		Retire::LiveCount live;  // for the leak check

		/** @brief Null when its feature captured none. */
		template <FeatureBlock T>
		const T* Block() const
		{
			return static_cast<const T*>(blocks[static_cast<std::size_t>(T::kId)].get());
		}

	private:
		friend class Builder;
		friend struct GameCameraAccess;
		std::array<std::shared_ptr<const void>, kBlocks> blocks{};
		// The camera the game updated with, not the one a render frame draws (FrameCamera::View()). Private so that render-side code cannot place
		// things by the wrong eye. Snapshot/GameCamera.h reads it.
		Cameras cameras{};
		CameraSample camera{};
		CameraSample previousCamera{};  // of the previous game update, invalid if the game did not run in it
	};

	/** @brief Fills one FrameSnapshot on the game thread. An unchanged block costs one comparison and no allocation. */
	class Builder
	{
	public:
		Builder(FrameSnapshot& a_snapshot, const FrameSnapshot* a_previous) :
			snapshot(a_snapshot), previous(a_previous) {}

		/** @brief The snapshot being built. Its core fields are filled when feature captures run. */
		const FrameSnapshot& Built() const { return snapshot; }

		/** @brief Null for the first. */
		const FrameSnapshot* Previous() const { return previous; }

		/**
		 * @brief The game's main camera, for captures that cull, select or sample around the player. Render frames draw from a different eye, so a
		 * capture's output must stay absolute. The render side makes it relative to FrameCamera::DrawnEye().
		 */
		const CameraView& GameCamera() const { return snapshot.cameras.Current(ViewId::Main); }

		template <FeatureBlock T>
		void Set(const T& a_block)
		{
			constexpr auto index = static_cast<std::size_t>(T::kId);
			if (previous)
				if (const auto* before = previous->Block<T>(); before && *before == a_block) {
					snapshot.blocks[index] = previous->blocks[index];
					++shared;
					return;
				}
			snapshot.blocks[index] = std::make_shared<const T>(a_block);
			++made;
		}

		/** @brief Shares the previous snapshot's block when equal. */
		template <FeatureBlock T>
		void Set(T&& a_block)
		{
			constexpr auto index = static_cast<std::size_t>(T::kId);
			if (previous)
				if (const auto* before = previous->Block<T>(); before && *before == a_block) {
					snapshot.blocks[index] = previous->blocks[index];
					++shared;
					return;
				}
			snapshot.blocks[index] = std::make_shared<const T>(std::move(a_block));
			++made;
		}

		std::uint32_t shared = 0;
		std::uint32_t made = 0;

	private:
		FrameSnapshot& snapshot;
		const FrameSnapshot* previous = nullptr;
	};
}
