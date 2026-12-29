#pragma once

#include <cstddef>
#include <string>

/** @brief The VRAM attribution window and the render graph's memory report line. */
namespace RenderGraphMemory
{
	/** @brief UI thread. */
	void OpenWindow();
	/** @brief UI thread, inside an ImGui frame. */
	void DrawWindow();

	/** @brief One line of tracked device-local memory with the largest name families and names; empty without a graph. A family drops digits
	*  and ends at the first '-' after the last '.': "cs.dclf.grass-instances" is "cs.dclf.grass". Any thread. */
	std::string ReportLine(std::size_t a_families, std::size_t a_names);
}
