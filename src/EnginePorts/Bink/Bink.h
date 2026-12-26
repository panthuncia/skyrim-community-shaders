#pragma once

/**
 * @brief Bink video drawn by the render graph.
 *
 * Skyrim's Bink converts each frame on the CPU into BGRA 256x256 tiles, and the engine would draw one quad per tile.
 * A tick on the thread that owns rendering decodes into a staging buffer, and the Present anchor's epoch copies it into
 * one graph texture and draws the tiles. One client registered at Setup serves every movie, so a movie never rebuilds the graph.
 * Ticks on other threads keep the engine's path. A setup failure is fatal.
 */
namespace RenderGraph::Engine::Bink
{
	/** @brief Hooks the movie player and reserves the Present anchor. Must run at plugin load, before the render graph initializes. */
	void InstallHooks();

	/** @brief Whether InstallHooks detoured BSMoviePlayer::Tick. Any thread, after it. */
	bool TickHooked();
}
