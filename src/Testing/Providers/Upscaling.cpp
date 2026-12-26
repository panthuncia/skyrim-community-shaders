// The test commands "upscale" and "fg": the upscale method and frame generation, set as the Upscaling menu sets them, and the
// [FGTEST] log lines test runs read.
#include "Testing/Providers/Providers.h"

#if !defined(CS_RELEASE_PROFILE)

#	include "Features/Upscaling.h"
#	include "Features/Upscaling/Streamline.h"
#	include "Globals.h"
#	include "Menu.h"
#	include "Snapshot/Publication.h"
#	include "Testing/Testing.h"

#	include <algorithm>
#	include <array>
#	include <atomic>
#	include <format>
#	include <string_view>

namespace Testing::Providers
{
	namespace
	{
		// Set at a Present, taken at the next render frame's start. -1: none.
		std::atomic<int> s_frameGenRequest{ -1 };  // 0: off, 1: FSR-FG, 2: DLSS-G
		std::atomic<int> s_upscaleRequest{ -1 };   // an Upscaling::UpscaleMethod

		void ApplyRequests(Upscaling& a_upscaling)
		{
			// A test run's upscale method (the "upscale" command), as the menu's stepper sets it. The setting raises its event, and the
			// frame revision that carries it switches the method in with its textures and builds.
			if (const int request = s_upscaleRequest.exchange(-1, std::memory_order_relaxed); request >= 0) {
				a_upscaling.settings.upscaleMethod = static_cast<uint>(request);
				logger::info("[UPTEST] upscale method {} (now {})", magic_enum::enum_name(static_cast<Upscaling::UpscaleMethod>(request)), magic_enum::enum_name(a_upscaling.GetUpscaleMethod()));
			}
			// A test run's frame generation switch (the "fg" command), as the menu's stepper makes it, written the same way.
			if (const int request = s_frameGenRequest.exchange(-1, std::memory_order_relaxed); request >= 0) {
				a_upscaling.settings.frameGeneration = request != 0;
				if (request != 0)
					a_upscaling.settings.frameGenMethod = static_cast<uint>(request == 2 ? Upscaling::FrameGenMethod::kDLSSG : Upscaling::FrameGenMethod::kFSR);
				logger::info("[FGTEST] switch: frame generation {}", request == 0 ? "off" : request == 2 ? "DLSS-G" :
																										   "FSR-FG");
			}
		}

		void LogFrameGenStats(const Upscaling& a_upscaling)
		{
			if (Testing::Configured()) {  // The [FGTEST] line in test runs: frames rendered and FSR-FG's presents each second.
				static uint64_t secondTick = 0, lastTick = 0, lastPresented = 0;
				static uint32_t frames = 0, worst = 0, stalls = 0;
				const auto now = GetTickCount64();
				const auto& snapshot = Snapshot::Current();
				const bool paused = snapshot && snapshot->menus.paused;
				const auto describe = [&] {
					return std::format("presented x{}, setting {}x, fg {}, active {}, unusable {}, csMenu {}, paused {}, loaded {}", Streamline::GetSingleton()->GetFrameGenerationMultiplier(), a_upscaling.settings.dlssgDynamic ? 0u : a_upscaling.settings.frameGenMultiplier.Get(), a_upscaling.settings.frameGeneration.Get(), a_upscaling.IsFrameGenerationActive(), Upscaling::IsWindowUnusable(), globals::menu && globals::menu->ShouldSwallowInput(), paused, Streamline::GetSingleton()->IsDLSSGLoaded());
				};
				if (lastTick) {
					const auto frame = static_cast<uint32_t>(now - lastTick);
					worst = std::max(worst, frame);
					if (frame >= 150) {
						++stalls;
						logger::info("[FGTEST] stall {} ms; {}", frame, describe());
					}
				}
				lastTick = now;
				++frames;
				if (!secondTick)
					secondTick = now;
				if (now - secondTick >= 1000) {
					const uint64_t presented = Streamline::GetSingleton()->GetTotalPresentedFrames();
					logger::info("[FGTEST] {} fps, {} FSR-FG presents, worst {} ms, stalls {}; {}", frames, lastPresented ? presented - lastPresented : 0, worst, stalls, describe());
					lastPresented = presented;
					frames = worst = stalls = 0;
					secondTick = now;
				}
			}
		}
	}

	void OnUpscalingFrameStart()
	{
		auto& upscaling = globals::features::upscaling;
		ApplyRequests(upscaling);
		LogFrameGenStats(upscaling);
	}

	void RegisterUpscaling()
	{
		// "fg": off|fsr|dlss, frame generation as the Upscaling menu switches it.
		RegisterCommand("fg", [](const std::string& a_arg, std::string& a_error) {
			if (a_arg != "off" && a_arg != "fsr" && a_arg != "dlss") {
				a_error = "not off, fsr or dlss";
				return false;
			}
			s_frameGenRequest.store(a_arg == "off" ? 0 : a_arg == "fsr" ? 1 :
																		  2,
				std::memory_order_relaxed);
			return true;
		});
		// "upscale": none|taa|fsr|dlss|xess, the upscale method as the Upscaling menu sets it.
		RegisterCommand("upscale", [](const std::string& a_arg, std::string& a_error) {
			static constexpr std::array<std::string_view, 5> kMethods{ "none", "taa", "fsr", "dlss", "xess" };
			const auto found = std::ranges::find(kMethods, a_arg);
			if (found == kMethods.end()) {
				a_error = "not none, taa, fsr, dlss or xess";
				return false;
			}
			s_upscaleRequest.store(static_cast<int>(found - kMethods.begin()), std::memory_order_relaxed);
			return true;
		});
	}
}

#endif
