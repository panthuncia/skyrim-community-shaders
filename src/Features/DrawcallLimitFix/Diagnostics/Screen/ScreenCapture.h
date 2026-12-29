#pragma once

// The diagnostic capture's screen/ folder. It answers one question: which screen buffer has the wrong size, and which pass made it.
// A pass or a constant that kept an earlier render size lights only part of the screen, and the log does not show it.
// It takes nothing itself: a worker makes the folder from what the capture has. kReadme in ScreenReport.cpp describes the files.

#include "Diagnostics/Sections/Anchor.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "RenderGraph/Frame/SizeHistory.h"

#include <string>
#include <utility>
#include <vector>

namespace DCLF::Screen
{
	/** @brief Its path under screen/, and its bytes. */
	using File = std::pair<std::string, std::string>;

	/** @brief Packaging worker. Throws when the frame's record cannot be read. */
	std::vector<File> Files(const ::Diagnostics::Anchor::Result& a_anchor, ::RenderGraph::Frame::SizeHistory::History a_history);
}
