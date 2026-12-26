// The test command "bink": plays a movie from Data\Video, as the console's PlayBink does.
#include "Testing/Providers/Providers.h"

#if !defined(CS_RELEASE_PROFILE)

#	include "EnginePorts/MainTick.h"
#	include "RenderGraph/FrameAnchors.h"
#	include "Testing/Testing.h"

#	include <atomic>
#	include <mutex>
#	include <string>
#	include <vector>

namespace Testing::Providers
{
	namespace
	{
		struct PendingPlays
		{
			std::mutex mutex;
			std::vector<std::string> files;
			std::atomic<bool> any{ false };
		};

		PendingPlays& Pending()
		{
			static PendingPlays s_pending;
			return s_pending;
		}

		/** @brief MoviePlayer::PlayMovie (SE 87918, AE 90291) with Console::PlayBink's defaults. */
		void Play(const std::string& a_file)
		{
			using PlayMovie = bool(void* a_player, const char* a_file, bool, bool, bool, bool, bool, bool, bool, bool);
			static REL::Relocation<void**> player{ REL::RelocationID(525733, 412214) };
			static REL::Relocation<PlayMovie*> play{ REL::RelocationID(87918, 90291) };
			if (!*player) {
				logger::warn("[ORG] Bink: no movie player to play {}", a_file);
				return;
			}
			logger::info("[ORG] Bink: playing {} on thread {} (render thread: {})", a_file, ::GetCurrentThreadId(), FrameAnchors::IsRenderOwner());
			const bool played = play(*player, a_file.c_str(), false, false, false, false, true, false, true, true);
			logger::info("[ORG] Bink: {} {}", a_file, played ? "played" : "did not play to its end");
		}

		/** @brief Plays the files the steps asked for. Main thread. */
		void PlayRequested()
		{
			auto& pending = Pending();
			if (!pending.any.load(std::memory_order_acquire))
				return;
			std::vector<std::string> files;
			{
				std::scoped_lock lock(pending.mutex);
				files.swap(pending.files);
				pending.any.store(false, std::memory_order_release);
			}
			for (const auto& file : files)
				Play(file);
		}

		std::atomic<bool> s_playTick{ false };

		/**
		 * @brief Plays a_file on the main thread at its next frame-job wait (SE 34554, AE 35409). The console's PlayBink does nothing
		 * as a compiled script and SKSE tasks run on job threads.
		 */
		void RequestPlay(std::string a_file)
		{
			if (!s_playTick.load(std::memory_order_acquire)) {
				logger::warn("[ORG] Bink: no main-thread tick for the test harness's movies; {} is not played", a_file);
				return;
			}
			auto& pending = Pending();
			std::scoped_lock lock(pending.mutex);
			pending.files.push_back(std::move(a_file));
			pending.any.store(true, std::memory_order_release);
		}
	}

	void RegisterBink()
	{
		// Only a test run takes the command, so only it has the tick.
		if (Configured() && !REL::Module::IsVR())
			s_playTick.store(RenderGraph::Engine::MainTick::AddIdle("the bink command's movies", &PlayRequested), std::memory_order_release);
		// "bink": <file>, a Bink movie from Data\Video, played at the main thread's next frame-job wait.
		RegisterCommand("bink", [](const std::string& a_arg, std::string& a_error) {
			if (a_arg.empty()) {
				a_error = "no file";
				return false;
			}
			RequestPlay(a_arg);
			return true;
		});
	}
}

#endif
