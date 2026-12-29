#pragma once

#include "Features/DrawcallLimitFix/Features/Reflection/Reflection.h"
#include "Features/DrawcallLimitFix/Features/Reflection/ReflectionFaces.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Views.h"
#include "SceneRenderer/Render/Epochs/ViewEpoch.h"

#include <d3d11.h>
#include <winrt/base.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace DCLF::Features::Reflection
{
	// Set at install.
	inline Api::ViewSetId gView;

	/** @brief Render thread. */
	struct ReflectionFrame
	{
		std::uint32_t lodSlots = 0, programsReady = 0, pipelinesReady = 0;
		// Until Execute takes them.
		struct Face
		{
			bool captured = false;
			std::array<std::byte, Draws::kViewBlockBytes> perFrame{};
			std::uint32_t perFrameBytes = 0;
			std::array<float, 16> viewProj{};
			RE::NiPoint3 eye;
		};
		std::array<Face, kFaces> faces;
		winrt::com_ptr<ID3D11Texture2D> cube;
		// The last captured face's (ReflectionFaces::LodRoots). The next frame's faces draw only their LOD.
		std::uint32_t lodRoots = ReflectionFaces::kReflectAll;
		// Since the last report.
		std::uint32_t facesCaptured = 0, updates = 0, epochs = 0, facesDrawn = 0;
		std::array<std::uint32_t, 6> skipped{};       // not drawable, not covered (DecideCoverage), no faces, stale inputs, no resources, the epoch failed
		std::array<std::uint64_t, 2> nullTextures{};  // the registers the epochs' frame records left null
		// The last Execute's frame, and the faces captured after it (expected none).
		std::uint32_t executedFrame = ~0u, lateFaces = 0;
	};

	/** @brief Render thread. The report reads and resets its counters. */
	inline ReflectionFrame& FrameState()
	{
		static ReflectionFrame frame;
		return frame;
	}
}
