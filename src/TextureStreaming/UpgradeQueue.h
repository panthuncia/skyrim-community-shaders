#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <unordered_set>
#include <utility>
#include <vector>

namespace TextureStreaming
{
	struct Upgrade
	{
		std::uint64_t texture = 0;  // its id
		std::uint32_t top = 0;      // the mip its new window starts at
	};

	/**
	 * @brief One tick's upgrades, of which only a few are with the streaming workers at a time. A build that ends starts the next one, so the
	 * workers don't stand idle until the next tick. Any thread except the render thread.
	 */
	class UpgradeQueue
	{
	public:
		explicit UpgradeQueue(std::size_t a_limit) :
			limit(a_limit) {}

		/** @brief Drops what still waits. Returns what Finished handed out since the last call. */
		std::vector<Upgrade> Recall()
		{
			std::scoped_lock lock(mutex);
			waiting.clear();
			next = 0;
			return std::exchange(started, {});
		}

		/** @brief Replaces what waits, the first to start first. Returns those to post at once. */
		std::vector<Upgrade> Offer(std::vector<Upgrade> a_upgrades)
		{
			std::scoped_lock lock(mutex);
			waiting = std::move(a_upgrades);
			next = 0;
			std::vector<Upgrade> out;
			while (next < waiting.size() && running.size() < limit) {
				running.insert(waiting[next].texture);
				out.push_back(waiting[next++]);
			}
			return out;
		}

		/** @brief Returns the upgrade to post in place of a_texture's build, if that was one and another waits. */
		std::optional<Upgrade> Finished(std::uint64_t a_texture)
		{
			std::scoped_lock lock(mutex);
			if (!running.erase(a_texture) || next == waiting.size())
				return std::nullopt;
			const auto upgrade = waiting[next++];
			running.insert(upgrade.texture);
			started.push_back(upgrade);
			return upgrade;
		}

		/** @brief a_texture's upgrade no longer holds a place: it arrived, takes too long, or its texture is gone. */
		void Forget(std::uint64_t a_texture)
		{
			std::scoped_lock lock(mutex);
			running.erase(a_texture);
		}

	private:
		const std::size_t limit;
		std::mutex mutex;
		std::vector<Upgrade> waiting;  // from next on
		std::size_t next = 0;
		std::unordered_set<std::uint64_t> running;  // posted, and not built yet
		std::vector<Upgrade> started;               // by Finished, for the tick to note
	};
}
