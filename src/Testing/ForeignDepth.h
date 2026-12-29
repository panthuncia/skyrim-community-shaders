#pragma once

#include <cstdint>
#include <string>

/**
 * @brief The test command "foreigndepth": a plugin's draw that binds the engine's scene depth and main colour, made from code
 * outside CS and the game as another plugin's would be, so ForeignDraws routes it to the side device.
 *
 * Each game update it draws one full-screen triangle: the scene's colour in an inset at the top left, and a green tint wherever the main
 * depth holds geometry. Native reads both through their mirrors (ForeignDraws/EngineMirrors.h); a handle that became null would draw
 * black or nothing. Before its first draw it makes render target views of kFRAMEBUFFER's and kMAIN's textures through the engine's
 * device, as a loading-screen plugin does, which native's side device must refuse. Not in Release builds (CS_RELEASE_PROFILE).
 */
namespace Testing::ForeignDepth
{
	/** @brief Main thread: draws in each of the next a_updates game updates. */
	void Start(std::uint32_t a_updates);

	/** @brief Main thread, each game update (Testing::OnGameUpdate): the draw, while it runs. */
	void OnGameUpdate();

	/**
	 * @brief Logs what the draw did: its draws, and the engine texture copies made for the side device. False with a_error when it
	 * drew but no copy ran in native (the side device read no engine texture).
	 */
	bool Check(std::string& a_error);
}
