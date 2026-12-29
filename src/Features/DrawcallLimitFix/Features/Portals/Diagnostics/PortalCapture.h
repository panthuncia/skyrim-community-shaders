#pragma once

// The diagnostic capture's portals.txt. The next Build with a portal graph after the capture's request writes the dump, whatever
// CS_DCLF_PORTAL_DUMP is set to, and the first full judge after it adds the roots. The lines stay here until the capture takes them.
// The room placement ring (Diagnostics/RoomPlacementTrace.cpp) adds the player's cell's placements.
// Any thread: a mutex guards each part.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include <cstdint>
#include <string>
#include <vector>

namespace DCLF::Features::Portals::CaptureDump
{
	/** @brief Asks for a dump, in place of an earlier request and its lines. The capture's render thread. */
	void Request(std::uint32_t a_capture);

	/** @brief The capture's window ended: a dump no Build has started is not taken. */
	void EndWindow();

	/** @brief True when the dump has nothing more to add: none asked, none taken in the window, or its roots are in. */
	bool Settled();

	struct Taken
	{
		std::string text;    // empty when no walk was dumped
		std::string absent;  // why not, when text is empty
	};

	/** @brief Takes the capture's lines and ends its request. */
	Taken Take(std::uint32_t a_capture);

	void Cancel();

	/** @brief The ring's placements in the cell a_cell (a form ID), oldest first, or a line that says why there are none. */
	std::string PlacementText(std::uint32_t a_cell);

	bool HasPlacements(std::uint32_t a_cell);

	/** @brief Whether this Build's walk is the capture's dump, and for which capture. In Build. */
	bool ClaimWalk(std::uint32_t& a_capture);

	/** @brief The walk's lines, at the dump's end. a_frame is the walk's scene frame. */
	void PutWalk(std::uint32_t a_capture, std::uint32_t a_frame, std::vector<std::string> a_lines);

	/** @brief The roots' lines, from the first full judge after the walk. The judge's thread. */
	void PutRoots(std::uint32_t a_capture, std::vector<std::string> a_lines);
}
