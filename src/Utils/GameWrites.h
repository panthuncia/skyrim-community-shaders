#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

/**
* @brief The catalogue of CS's game-state writes: every write CS makes to engine or game state goes through
* GameThread::Write with one of these, and its row says when it lands. A new write needs a new row, so its timing is
* chosen once, here, where it is reviewed. tools/check-game-writes.py finds writes that go around it.
*/
namespace GameThread
{
	/** @brief When a write lands. */
	enum class Lands : std::uint8_t
	{
		/**
		* Always queued: it runs on the main thread at the next main tick (after Main::Update's frame-job wait, before the next
		* update's game logic and sky update). For writes made from the ImGui frame, the render side and the test runner.
		*/
		kMainTick,
		/**
		* At once where GameThread::CanWriteNow holds (a game hook, an engine event on the main thread, plugin load, a posted task),
		* else as kMainTick. For writes whose callers run on both sides.
		*/
		kNowOrMainTick,
	};
}

/** @brief CS's game-state writes. kWriteSpecs has them in the same order. */
enum class GameWrite : std::uint8_t
{
	// CS Editor: weather and time.
	kEditorLockWeather,
	kEditorUnlockWeather,
	kEditorOverlayWeatherLock,
	kEditorChangeWeather,
	kEditorResetWeather,
	kEditorPauseTime,
	kEditorResumeTime,
	kEditorResetTimeScale,
	kEditorSetGameHour,
	kEditorSetTimeScale,
	kEditorApplyWidget,
	kEditorReleaseWidget,
	kEditorReinitWeather,
	kEditorReinitCurrentWeather,
	kSceneSetGameHour,
	// CS Editor: menus and the free camera.
	kEditorHideMenus,
	kEditorShowMenus,
	kEditorEnterFreeCamera,
	kEditorLeaveFreeCamera,
	kEditorFreeCameraSpeed,
	// Light editor.
	kLightConsoleScript,
	kLightShadowBias,
	kLightMoveReference,
	kLightMoveLight,
	kLightBaseFlags,
	kLightPutReferenceBack,
	kLightPutLightBack,
	kLightRestoreBaseFlags,
	kLightRestoreShadowBias,
	kLightEnableReference,
	kLightDisableReference,
	kLightEdits,
	kLightHoverFlash,
	kLightEndHoverFlash,
	kLightPutValuesBack,
	// Features.
	kExtendedHorizonSettings,
	kExtendedHorizonMenus,
	kThunder,
	kThunderStop,
	kLightningGroundPick,
	kLensFlareIni,
	kInteriorShadowDistance,
	kFocusShadowLimit,
	kVanillaSSAO,
	kPBRMaterials,
	kScreenshotIni,
	kAuroraWorldspaces,
	kSkySyncWorldspaces,
	kSkySyncLightColors,
	kPluginCopyBuffers,
	// The render graph.
	kScreenSizeAfterResize,
	// The scene renderer.
	kLoadingMenuClose,
	kMistMenuEnd,
	// The menu's and the test runner's commands.
	kTestConditions,
	kDevelopmentConditions,
	kTestCommand,

	kCount
};

namespace GameThread
{
	using enum Lands;

	/** @brief One catalogued write: its name in the logs and when it lands. */
	struct WriteSpec
	{
		GameWrite write;
		std::string_view what;
		Lands lands;
	};

	inline constexpr std::array<WriteSpec, static_cast<std::size_t>(GameWrite::kCount)> kWriteSpecs{ {
		{ GameWrite::kEditorLockWeather, "CS Editor: lock the weather", kNowOrMainTick },
		{ GameWrite::kEditorUnlockWeather, "CS Editor: unlock the weather", kNowOrMainTick },
		{ GameWrite::kEditorOverlayWeatherLock, "CS Editor: the overlay's weather lock", kMainTick },
		{ GameWrite::kEditorChangeWeather, "CS Editor: change the weather", kMainTick },
		{ GameWrite::kEditorResetWeather, "CS Editor: reset the weather", kMainTick },
		{ GameWrite::kEditorPauseTime, "CS Editor: pause time", kNowOrMainTick },
		{ GameWrite::kEditorResumeTime, "CS Editor: resume time", kNowOrMainTick },
		{ GameWrite::kEditorResetTimeScale, "CS Editor: reset the timescale", kNowOrMainTick },
		{ GameWrite::kEditorSetGameHour, "CS Editor: set the game hour", kNowOrMainTick },
		{ GameWrite::kEditorSetTimeScale, "CS Editor: set the timescale", kNowOrMainTick },
		{ GameWrite::kEditorApplyWidget, "CS Editor: apply a widget to its form", kNowOrMainTick },
		{ GameWrite::kEditorReleaseWidget, "CS Editor: free a widget after its applies", kMainTick },
		{ GameWrite::kEditorReinitWeather, "CS Editor: reinitialise a weather", kNowOrMainTick },
		{ GameWrite::kEditorReinitCurrentWeather, "CS Editor: reinitialise the current weather", kNowOrMainTick },
		{ GameWrite::kSceneSetGameHour, "Scene settings: set the game hour", kNowOrMainTick },
		{ GameWrite::kEditorHideMenus, "CS Editor: hide the game's menus", kMainTick },
		{ GameWrite::kEditorShowMenus, "CS Editor: show the game's menus", kMainTick },
		{ GameWrite::kEditorEnterFreeCamera, "CS Editor: enter the free camera", kMainTick },
		{ GameWrite::kEditorLeaveFreeCamera, "CS Editor: leave the free camera", kMainTick },
		{ GameWrite::kEditorFreeCameraSpeed, "CS Editor: the free camera's speed", kMainTick },
		{ GameWrite::kLightConsoleScript, "Light editor: console script", kMainTick },
		{ GameWrite::kLightShadowBias, "Light editor: shadow bias", kMainTick },
		{ GameWrite::kLightMoveReference, "Light editor: move the reference", kMainTick },
		{ GameWrite::kLightMoveLight, "Light editor: move the light", kMainTick },
		{ GameWrite::kLightBaseFlags, "Light editor: the base light's flags", kMainTick },
		{ GameWrite::kLightPutReferenceBack, "Light editor: put the reference back", kMainTick },
		{ GameWrite::kLightPutLightBack, "Light editor: put the light back", kMainTick },
		{ GameWrite::kLightRestoreBaseFlags, "Light editor: restore the base light's flags", kMainTick },
		{ GameWrite::kLightRestoreShadowBias, "Light editor: restore the shadow bias", kMainTick },
		{ GameWrite::kLightEnableReference, "Light editor: enable a rebuilt reference", kMainTick },
		{ GameWrite::kLightDisableReference, "Light editor: disable the reference to rebuild it", kMainTick },
		{ GameWrite::kLightEdits, "Light editor: the selected light's values", kMainTick },
		{ GameWrite::kLightHoverFlash, "Light editor: blink the hovered light", kMainTick },
		{ GameWrite::kLightEndHoverFlash, "Light editor: stop the hovered light's blink", kMainTick },
		{ GameWrite::kLightPutValuesBack, "Light editor: put the light's values back", kMainTick },
		{ GameWrite::kExtendedHorizonSettings, "Extended Horizon's settings", kMainTick },
		{ GameWrite::kExtendedHorizonMenus, "Extended Horizon's menus", kMainTick },
		{ GameWrite::kThunder, "Physical Sky's thunder", kMainTick },
		{ GameWrite::kThunderStop, "Physical Sky's thunder stop", kMainTick },
		{ GameWrite::kLightningGroundPick, "Physical Sky's lightning ground pick", kMainTick },
		{ GameWrite::kLensFlareIni, "Post Processing: bLensFlare", kMainTick },
		{ GameWrite::kInteriorShadowDistance, "Interior Sun's shadow distance", kMainTick },
		{ GameWrite::kFocusShadowLimit, "Volumetric Shadows: the focus target limit", kNowOrMainTick },
		{ GameWrite::kVanillaSSAO, "Screen Space GI: the vanilla SSAO's toggle", kNowOrMainTick },
		{ GameWrite::kPBRMaterials, "TruePBR: the menu's edit of the live materials", kMainTick },
		{ GameWrite::kScreenshotIni, "Screenshot: bAllowScreenShot", kNowOrMainTick },
		{ GameWrite::kAuroraWorldspaces, "Procedural Aurora's disabled worldspaces", kMainTick },
		{ GameWrite::kSkySyncWorldspaces, "Sky Sync's disabled worldspaces", kMainTick },
		{ GameWrite::kSkySyncLightColors, "Sky Sync: the light colours Physical Sky changed", kMainTick },
		{ GameWrite::kPluginCopyBuffers, "Unified Water: the buffers of its plugin file copies", kNowOrMainTick },
		{ GameWrite::kScreenSizeAfterResize, "the engine's screen size after a resize", kMainTick },
		{ GameWrite::kLoadingMenuClose, "Drawcall Limit Fix: the loading menu's close after a load", kMainTick },
		{ GameWrite::kMistMenuEnd, "Drawcall Limit Fix: the Mist Menu's end after a load", kMainTick },
		{ GameWrite::kTestConditions, "Run test conditions", kMainTick },
		{ GameWrite::kDevelopmentConditions, "Run development conditions", kMainTick },
		{ GameWrite::kTestCommand, "test: a command's game work", kMainTick },
	} };
	static_assert(
		[] {
			for (std::size_t i = 0; i < kWriteSpecs.size(); ++i)
				if (kWriteSpecs[i].write != static_cast<GameWrite>(i) || kWriteSpecs[i].what.empty())
					return false;
			return true;
		}(),
		"every GameWrite needs its row in kWriteSpecs, in the enum's order");

	/** @brief The catalogue row of a_write. */
	constexpr const WriteSpec& Spec(GameWrite a_write)
	{
		return kWriteSpecs[static_cast<std::size_t>(a_write)];
	}
}
