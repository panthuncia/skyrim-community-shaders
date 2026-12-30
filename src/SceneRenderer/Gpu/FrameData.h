#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>

namespace SceneRenderer
{
	/** @brief Counts the bytes the render thread uploads each frame, by destination. Work sent from workers is not counted. */
	namespace FrameData
	{
		/** @brief CS_DCLF_STATS. Check before building a name for Note. */
		bool Enabled();
		/** @brief Render thread, at Present. */
		void EndFrame();
		/** @brief Ignored on any thread but the render thread. */
		void Note(std::string_view a_where, std::size_t a_bytes);
		struct Counts
		{
			std::uint64_t bytes = 0, writes = 0;
		};
		struct Taken
		{
			std::uint64_t frames = 0;
			std::map<std::string, Counts, std::less<>> counts;
		};
		/** @brief Takes and resets. Empty before a frame wrote. */
		Taken Take();
	}
}
