#pragma once

#include "SceneRenderer/Scene/Channels.h"
#include "SceneRenderer/Shading/GeometryPort.h"

// The newest frame inputs taken, the frame and pass count, and the technique rows' witness.

namespace SceneRenderer::Scene
{
	struct CoordinatorFrame
	{
		std::shared_ptr<const GeometryPort::PipelineFrame> scenePipelineFrame;
		std::shared_ptr<const GeometryPort::PipelineFrame> pipelineConstantsFrame;  // the sample the pipelines' blocks are current with
		FrameInputs sceneInputs;
		std::uint32_t verdictsApplied = 0;  // InvalidateVerdicts
		// Lags the render thread's frame.
		std::uint32_t sceneFrame = 0;
		std::uint64_t passSerial = 0;
		std::uint64_t passWorld = 0;  // Holders::WorldStamp at the pass's start
		std::shared_ptr<const Extensions::AncestorValueMap> ancestorMap;
		std::uint64_t ancestorMapGeneration = ~0ull;
		Channels& channels = Channels::Get();
		// Without fog, since a row keeps its own.
		struct TechniqueWitness
		{
			TechniqueInputs inputs{};
			std::uint8_t byte12 = 0, byte7 = 0;
			bool valid = false;
		} techniqueWitness;
	};
}
