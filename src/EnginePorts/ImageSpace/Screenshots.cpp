// Screenshots: the vanilla screenshot and a save's screenshot.
//
// No CS pass stands for DrawFrame's copies of a vanilla screenshot from kFRAMEBUFFER. The game side keeps its part on the game thread. PrintScreen's request is taken in the snapshot capture, before Main::DrawFrame
// sees it, and the engine's own screenshot function (SE 35882 / AE 36853) runs there: it names the file, shows the HUD message,
// moves iScreenShotIndex and saves the INI. Its one render call, Renderer::SaveRenderTargetToFile of kSCREENSHOT (0x4C), only
// records the file. The capture mode (AE 36591) and Papyrus's TakeScreenshot call the same function. The snapshot carries the files,
// and the render side has CS's Screenshot feature save the frame to each. So DrawFrame's two PrintScreen copies never run.
//
// A save's screenshot: the save request pump asks for it through the manager's +0x211. The capture takes it as a count, the render
// side's end-of-frame effects copy the frame into kSAVE_GAME_SCREENSHOT (SaveShot), and once a stage with the copy is submitted, a
// later capture completes the request as the engine's end-of-frame effects did (+0x211 cleared, +0x218 the frame counter).
// Main::DrawFrame's handshake then marks it ready and the pump writes the save.

#include "EnginePorts/ImageSpace/Core.h"
#include "EnginePorts/ImageSpace/Draws.h"
#include "EnginePorts/ImageSpace/ImageSpaceBlock.h"
#include "EnginePorts/ImageSpace/NativePost.h"
#include "EnginePorts/ImageSpace/NativeSteps.h"
#include "EnginePorts/ImageSpace/Steps.h"
#include "Features/ScreenshotFeature.h"
#include "Globals.h"
#include "Snapshot/Publication.h"
#include "Utils/FileSystem.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <utility>
#include <vector>

namespace RenderGraph::Engine::ImageSpace
{
	namespace NativePost
	{
		namespace
		{
			/** @brief The vanilla screenshot files the engine asked for since the last capture. Any thread: Papyrus calls in from its own. */
			struct VanillaScreenshots
			{
				std::mutex lock;  // held to add a name or take the list, never while a file is written or the game is called
				std::vector<std::filesystem::path> files;
				std::uint32_t count = 0;                                             // game thread: every file taken into a snapshot so far
				std::array<std::filesystem::path, Block::kScreenshotRing> recent{};  // game thread: file n at n % kScreenshotRing
			};

			VanillaScreenshots& Vanilla()
			{
				static VanillaScreenshots vanilla;
				return vanilla;
			}

			/** @brief The engine's screenshot function: a file name, or null for the next numbered one, and the format. */
			using SaveScreenshot = void (*)(const char*, std::int32_t);
			constexpr std::int32_t kPng = 3;

			/** @brief The file name of a call that is only for plugins' hooks. With a name given, the engine's function does nothing but save. */
			constexpr const char* kNoFile = "CommunityShaders:NoFile";

			/**
			* @brief What Main::DrawFrame's call of the screenshot function leads to when a plugin hooked that call, as Photo Mode does to take its
			* own picture and to show the menus again. Null without a hook. DrawFrame itself never gets there, as the request is taken before it.
			*/
			SaveScreenshot PluginsOnDrawFrame()
			{
				static const SaveScreenshot plugins = []() -> SaveScreenshot {
					const auto call = REL::RelocationID(35556, 36555).address() + REL::Relocate(0x48E, 0x454);
					if (*reinterpret_cast<const std::uint8_t*>(call) != 0xE8)
						return nullptr;
					std::int32_t displacement = 0;
					std::memcpy(&displacement, reinterpret_cast<const void*>(call + 1), sizeof(displacement));
					const auto target = call + 5 + displacement;
					if (target == REL::RelocationID(35882, 36853).address())
						return nullptr;
					logger::warn("[ORG] ImageSpace: a plugin takes screenshots of its own (such as Photo Mode). It reads the picture before it is there, so its own file is black; the game's screenshot is saved as well");
					return reinterpret_cast<SaveScreenshot>(target);
				}();
				return plugins;
			}

			/**
			* @brief The call of Renderer::SaveRenderTargetToFile in the engine's screenshot function (SE 35882 +0x73, AE 36853 +0x69). The
			* file the engine names goes to the next snapshot, made absolute against the game's folder as the engine's relative name is.
			*/
			struct SaveScreenshotTarget
			{
				static void thunk(void* a_renderer, std::uint32_t a_target, const char* a_file, std::int32_t a_format)
				{
					(void)a_renderer;
					(void)a_target;
					(void)a_format;
					if (a_file && std::strcmp(a_file, kNoFile) == 0)
						return;
					std::error_code error;
					auto path = std::filesystem::absolute(a_file ? a_file : "ScreenShot.png", error);
					if (error)
						path = a_file ? a_file : "ScreenShot.png";
					auto& vanilla = Vanilla();
					const std::lock_guard guard(vanilla.lock);
					vanilla.files.push_back(std::move(path));
				}
				static inline REL::Relocation<decltype(thunk)> func;
			};
		}
	}

	namespace NativePost
	{
		void InstallScreenshots()
		{
			stl::write_thunk_call<SaveScreenshotTarget>(REL::RelocationID(35882, 36853).address() + REL::Relocate(0x73, 0x69));
			logger::info("[ORG] ImageSpace: the vanilla screenshot is a snapshot event, saved by the Screenshot feature");
		}

		void CaptureScreenshots(Block& a_block)
		{
			// The hooks run a frame after the request, once its interface was recorded: Photo Mode hides the menus for the picture and shows them here.
			static bool s_pluginsDue = false;
			if (std::exchange(s_pluginsDue, false))
				PluginsOnDrawFrame()(kNoFile, kPng);
			if (auto* controls = RE::MenuControls::GetSingleton(); controls && controls->screenshotHandler && controls->screenshotHandler->screenshotQueued) {
				controls->screenshotHandler->screenshotQueued = false;
				// The engine's own screenshot function, as Main::DrawFrame calls it after its copies: PNG, named from iScreenShotIndex.
				reinterpret_cast<SaveScreenshot>(REL::RelocationID(35882, 36853).address())(nullptr, kPng);
				s_pluginsDue = PluginsOnDrawFrame() != nullptr;
			}
			auto& vanilla = Vanilla();
			{
				const std::lock_guard guard(vanilla.lock);
				for (auto& file : vanilla.files) {
					++vanilla.count;
					vanilla.recent[vanilla.count % Block::kScreenshotRing] = std::move(file);
				}
				vanilla.files.clear();
			}
			a_block.screenshots = vanilla.count;
			a_block.screenshotPaths = vanilla.recent;

			static std::uint32_t s_saveShots = 0, s_inFlight = 0;
			const auto base = ManagerBase();
			if (!base)
				return;
			// The render side submitted the request's copy: complete it as RenderEndOfFrameEffects did.
			if (s_inFlight && SaveShot().Completed() >= s_inFlight) {
				Field<bool>(base, 0x211) = false;
				Field<std::uint64_t>(base, 0x218) = (std::max)(std::uint64_t{ 1 }, static_cast<std::uint64_t>(*G().frameCounter));
				if (s_inFlight <= 16)
					logger::info("[ORG] post chain: save screenshot {} copied by the render side, completed for the game", s_inFlight);
				s_inFlight = 0;
			}
			// +0x211 stays set while the copy is pending, so the handshake asks for nothing more meanwhile.
			if (!s_inFlight && Field<bool>(base, 0x211))
				s_inFlight = ++s_saveShots;
			a_block.saveShots = s_saveShots;
		}

		void RenderScreenshots()
		{
			const auto* block = Snapshot::CurrentBlock<Block>();
			if (!block)
				return;
			static std::uint32_t s_done = 0;
			if (block->screenshots == s_done)
				return;
			// A count behind the snapshot's by more than the ring lost files: logged, the newest are saved.
			if (block->screenshots - s_done > Block::kScreenshotRing) {
				logger::warn("[ORG] ImageSpace: {} vanilla screenshots came in one render frame; the oldest {} are not saved", block->screenshots - s_done,
					block->screenshots - s_done - Block::kScreenshotRing);
				s_done = block->screenshots - Block::kScreenshotRing;
			}
			while (s_done != block->screenshots) {
				++s_done;
				const auto& file = block->screenshotPaths[s_done % Block::kScreenshotRing];
				logger::info("[ORG] ImageSpace: vanilla screenshot {} to {} (snapshot {})", s_done, Util::PathHelpers::ToUtf8(file), Snapshot::CurrentId());
				globals::features::screenshotFeature.RequestCapture(file);
			}
		}
	}
}
