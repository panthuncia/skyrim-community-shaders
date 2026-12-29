#pragma once

#include "SceneRenderer/Api/Reports.h"

#include <cstdint>
#include <string>

namespace SceneRenderer::Extensions
{
	// Render thread. Every registered feature's lines at a_point, in order.
	void ReportLinesAt(Api::ReportPoint a_point, std::uint32_t a_frame);
	// The coordinator calls the coordinator components' lines itself, with their context.
	void ReportTextAt(Api::ReportPoint a_point, std::string& a_text);
}
