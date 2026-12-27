#pragma once

#include <Resources/OutOfMemory.h>

#include <chrono>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

namespace RenderGraph
{
	/** @brief What a caller of WithMemory does without the memory. */
	enum class MemoryNeed : std::uint8_t
	{
		CanDoWithout,  // it draws something else for now, as a texture does
		Must,          // the game ends
	};

	/** @brief One wait for memory. For WithMemory. */
	class MemoryWait
	{
	public:
		/** @brief Whether this thread may wait: any but the render thread, which has to go on for memory to come free. */
		static bool Allowed();

		/** @brief Waits behind the threads that already wait with the same need, so that one of each at a time asks the driver. */
		MemoryWait(std::string_view a_what, std::string_view a_why, MemoryNeed a_need);
		~MemoryWait();
		MemoryWait(const MemoryWait&) = delete;
		MemoryWait& operator=(const MemoryWait&) = delete;

		/** @brief Sleeps until the next try. False when the wait is over and there is still no memory. */
		bool Next();
		void Succeeded();

	private:
		std::unique_lock<std::mutex> turn;
		std::string what;
		MemoryNeed need;
		std::chrono::steady_clock::time_point start;
		std::chrono::milliseconds pause{ 10 };
		std::chrono::milliseconds limit;
		bool succeeded = false;
	};

	/**
	 * @brief Runs a_make, which makes a buffer or a texture. When the device is out of memory, waits for some and runs it again.
	 * Travel fills the memory for moments: the new place's meshes and textures arrive while the GPU still uses the old one's, and staging
	 * for them comes on top. The render thread frees those as frames finish, so a loading thread that waits goes on shortly.
	 * No event says when the driver has room again, as other programs take from the same memory, so it tries again at growing intervals.
	 * @throws org::OutOfMemory when none came free, and at once on the render thread. a_make must leave nothing behind when it throws.
	 */
	template <class Make>
	auto WithMemory(std::string_view a_what, MemoryNeed a_need, Make&& a_make)
	{
		std::string why;
		try {
			return a_make();
		} catch (const org::OutOfMemory& e) {
			if (!MemoryWait::Allowed())
				throw;
			why = e.what();
		}
		MemoryWait wait(a_what, why, a_need);
		for (;;) {
			const bool more = wait.Next();
			try {
				auto made = a_make();
				wait.Succeeded();
				return made;
			} catch (const org::OutOfMemory&) {
				if (!more)
					throw;
			}
		}
	}
}
