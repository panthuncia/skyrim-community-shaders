#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

/**
* @brief The session's changes of render size, upscaler, quality, display size and frame generation. A pass can keep a value from an
* earlier size, so the diagnostic capture compares what it finds against every size used. Any thread.
*/
namespace RenderGraph::Frame::SizeHistory
{
	struct Size
	{
		std::uint32_t width = 0, height = 0;
		bool operator==(const Size&) const = default;
		explicit operator bool() const { return width && height; }
	};

	struct Change
	{
		std::uint64_t frame = 0;  // State::frameCount
		double seconds = 0.0;     // since the first change
		std::string variable;
		std::string change;       // "old -> new"
		std::string writer;
	};

	bool Tracks(std::string_view a_variable);

	/** @brief The first changes and the newest ones are kept. */
	void Note(std::string_view a_variable, std::string a_change, std::string_view a_writer);

	/** @brief Called before its Note. */
	void NoteSize(bool a_display, Size a_size);

	/** @brief Lock free. */
	Size Render();
	Size Display();

	struct History
	{
		Size render, display;
		std::vector<Size> renderSizes;  // every distinct one of the session, in order of first use
		std::vector<Change> changes;
		std::uint64_t dropped = 0;  // between the first and the newest ones
	};
	History Take();
}
