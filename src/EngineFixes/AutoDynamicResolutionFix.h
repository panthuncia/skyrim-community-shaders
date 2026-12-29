#pragma once

#include "EngineFix.h"

/**
 * @brief Keeps the engine's automatic dynamic resolution off: CS upscalers render at a fixed fraction of the display size.
 *
 * Main::DrawFrame (SE 35556 / AE 36555) calls Main::SetDRS (SE 75706 / AE 77515) at +0x2D every frame, which steps the ratios toward the
 * frame-time target. Near its end, with bEnableAutoDynamicResolution:Display set, it computes a scale (SE 75579 / AE 77385) and applies it
 * (SE 75708 / AE 77517). The first and the last call are removed. The DynamicResolution console command then changes nothing.
 */
struct AutoDynamicResolutionFix : EngineFix
{
	std::string GetName() override { return "Auto Dynamic Resolution Off"; }

	Result Install() override;
};

/**
 * @brief Clears bEnableAutoDynamicResolution:Display once the INIs are read, and sets the engine's ratios to 1, so the engine code
 * that still reads them (FaceGen texture updates, engine viewports) draws at full size.
 */
struct AutoDynamicResolutionIniFix : EngineFix
{
	std::string GetName() override { return "Auto Dynamic Resolution INI"; }

	Result Install() override;
};
