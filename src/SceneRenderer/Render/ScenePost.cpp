#include "SceneRenderer/Render/ScenePost.h"

#include "SceneRenderer/Render/FrameDriver.h"
#include "SceneRenderer/Render/IndirectDraws.h"
#include "Snapshot/Holders.h"
#include "Snapshot/Retire.h"

#include <ORGModuleServices/Async/LatestSlot.h>

#include <atomic>
#include <memory>

namespace SceneRenderer::ScenePost
{
	namespace
	{
		struct State
		{
			// A replaced scene is released on the poster's thread.
			org::async::LatestSlot<Fragment> posted;
			// The newest serial taken, by a render's Begin or a world's end on another thread. Then what became of the scenes that retired
			// tickets gave back.
			std::atomic<std::uint64_t> taken{ 0 }, returned{ 0 }, released{ 0 };
		};

		/** @brief Never destroyed: a ticket can retire during process teardown. */
		State& Get()
		{
			static auto* state = new State;
			return *state;
		}

		bool Ended(const Fragment& a_scene)
		{
			return !::Snapshot::Holders::Current(IndirectDraws::WorldOf(a_scene.value));
		}

		// Set while a LatePost posts again, so its scene is let go this time.
		thread_local bool t_reposting = false;

		/** @brief CS_HOLDERS_STRESS: posts a stale scene again after the stress frames, like a make that finished after the world's end. */
		struct LatePost
		{
			std::optional<Fragment> scene;
			~LatePost()
			{
				if (!scene)
					return;
				t_reposting = true;
				Post(std::move(*scene));
				t_reposting = false;
			}
		};

		void PassOver(Fragment&& a_scene)
		{
			if (const auto stress = ::Snapshot::Holders::StressFrames(); stress && !t_reposting) {
				auto late = std::make_shared<LatePost>();
				late->scene = std::move(a_scene);
				::Snapshot::Retire::Push(::Snapshot::Retire::Lane::Frame, std::move(late), ::Snapshot::Retire::NewestFrame() + 2 * stress);
				return;
			}
			FrameDriver::Get().PassOver(std::move(a_scene));
		}
	}

	void Post(Fragment a_scene)
	{
		auto& slot = Get().posted;
		// Read before the post, which another thread may take and free at once.
		const std::uint64_t world = IndirectDraws::WorldOf(a_scene.value);
		auto posting = std::make_unique<Fragment>(std::move(a_scene));
		auto* const mine = posting.get();
		slot.Post(std::move(posting));
		// Posted, then checked: a world's end that came first is seen here, and one that comes later takes the scene. There is one poster, so
		// only its own scene is taken back.
		if (::Snapshot::Holders::Current(world))
			return;
		if (Fragment* expected = mine; slot.slot.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel))
			PassOver(std::move(*std::unique_ptr<Fragment>(mine)));
	}

	std::optional<Fragment> Take()
	{
		auto posted = Get().posted.Take();
		std::optional<Fragment> taken = posted ? std::optional<Fragment>(std::move(*posted)) : std::nullopt;
		(void)PassOverEnded(taken);
		return taken;
	}

	bool PassOverEnded(std::optional<Fragment>& a_scene)
	{
		if (!a_scene || !Ended(*a_scene))
			return false;
		auto ended = std::move(*a_scene);
		a_scene.reset();
		PassOver(std::move(ended));
		return true;
	}

	void Return(Fragment a_scene)
	{
		auto& state = Get();
		bool returned = false;
		if (a_scene.serial > NewestTaken()) {
			auto scene = std::make_unique<Fragment>(std::move(a_scene));
			Fragment* empty = nullptr;
			returned = state.posted.slot.compare_exchange_strong(empty, scene.get(), std::memory_order_acq_rel);
			if (returned)
				(void)scene.release();
		}
		(returned ? state.returned : state.released).fetch_add(1, std::memory_order_relaxed);
	}

	void NoteTaken(std::uint64_t a_serial)
	{
		auto& taken = Get().taken;
		for (std::uint64_t seen = taken.load(std::memory_order_acquire); a_serial > seen && !taken.compare_exchange_weak(seen, a_serial, std::memory_order_seq_cst);) {
		}
	}

	std::uint64_t NewestTaken()
	{
		return Get().taken.load(std::memory_order_seq_cst);
	}

	bool Posted()
	{
		return Get().posted.slot.load(std::memory_order_acquire) != nullptr;
	}

	std::pair<std::uint64_t, std::uint64_t> TakeReturnCounts()
	{
		auto& state = Get();
		return { state.returned.exchange(0), state.released.exchange(0) };
	}
}
