#pragma once

#include "EnginePorts/Scaleform/UiStream.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace RenderGraph::Engine::Scaleform
{
	struct Command;
	struct Display;
}

/**
 * @brief The UI trace for the DCLF capture's ui/ folder: what became of every UI draw of a few presents. kReadme (UiTrace.cpp) explains the
 * tables. Any thread. Except for On(), every entry takes the trace's lock, so check On() before a report.
 */
namespace RenderGraph::Engine::Scaleform::UiTrace
{
	namespace Detail
	{
		inline std::atomic<bool> on{ false };
	}

	inline bool On() { return Detail::on.load(std::memory_order_relaxed); }

	/** @brief Records the UI replays of the next a_presents presents. */
	void Begin(std::uint32_t a_presents);

	/** @brief Counts a present. True at the one that ends the recording. */
	bool OnPresent();

	/** @brief Whether a recording ended and waits for Write. */
	bool Finished();

	/** @brief Drops a recording, finished or not. */
	void Cancel();

	/**
	 * @brief Writes the trace into a_dir (ui/) and drops the recording. Returns each file's note for the manifest. Render owner, since it
	 * reads textures back through the UI's device.
	 */
	std::vector<std::pair<std::string, std::string>> Write(const std::filesystem::path& a_dir);

	// The replay's reports.
	/** @brief A stream's replay starts, after a_applied uploads. */
	void Stream(const UiStream& a_stream, std::size_t a_applied);
	/** @brief The replay is at command a_index of the stream. */
	void At(std::size_t a_index, UiOp a_op);
	void BeginDisplay(const Display& a_display, bool a_videoMode);
	void RefusedDisplay(const char* a_reason);
	/** @brief The segment's display texture a_index is a_key's view, as the stream named it. */
	void Texture(std::int32_t a_index, const RE::GTexture* a_key, const TextureInfo& a_info);
	void Draw(const Command& a_command);
	/** @brief A draw, or the rest of a display, was left out. */
	void LeftOut(const char* a_reason);
	/** @brief The segment was submitted. a_reason says why it was refused, which a_lagged calls schedule lag. */
	void Segment(const Display& a_display, bool a_drawn, const char* a_reason, bool a_lagged);
	/** @brief A new segment starts, and with it the texture indices. */
	void NewSegment();

	// The graph path's reports.
	/** @brief The surface the segment draws onto. */
	void Surface(const char* a_name, std::int32_t a_scratch, std::uint32_t a_colourFormat, std::uint32_t a_depthFormat, std::uint32_t a_width,
		std::uint32_t a_height, bool a_masks);
	/** @brief Display texture a_index resolved at the commit: how its read is declared, its descriptor index or why there is none. */
	void Resolved(std::size_t a_index, const char* a_read, std::uint32_t a_binding, std::string a_failure);
	/** @brief The pipeline of the segment's a_command has no draw signature, so it draws nothing. */
	void NoProgram(std::size_t a_command);
}
