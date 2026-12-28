#pragma once

// SetupGeometry's per-pipeline and per-frame PerGeometry values: PipelineFrame, sampled in the game half,
// and the pure functions that write a pipeline's block from it. Per-object values live in LightingConstants.

#include <array>
#include <cstdint>

#include "SceneRenderer/Shading/ConstantEvaluator.h"

namespace RE
{
	class BSLight;
}

namespace SceneRenderer::GeometryPort
{

	/**
	 * @brief The per-frame inputs of a pipeline's PerGeometry block, as BSLightingShader::SetupGeometry (AE 107300) would compute them now.
	 * Sampled once per game half. After that nothing of the engine is read.
	 * Assumes Community Shaders' world-space patch at AE SetupGeometry+0x71, so the model-space branches never run.
	 */
	struct PipelineFrame
	{
		// ShadowSceneNode[0]->sunLight. Without it nothing below is meaningful.
		bool sun = false;
		// PS DirLightDirection (3): D3DXVec3Normalize(-NiDirectionalLight+0x140), through the engine's own import (AE 417053).
		float dirLightDirection[3]{};
		// PS DirLightColor (4): NiLight diffuse (+0x11c) x (NiLight fade +0x134 x ImageSpaceManager (*AE 414660) +0xe0).
		float dirLightColor[3]{};
		// PS DirectionalAmbient (5): BSShaderManager::State+0xc8 (AE 390984), a 3x3 then a column. Stored as the 3x3's rows with the column in w.
		float directionalAmbient[12]{};
		// VS EyePosition (2), xyz: the accumulator's eye less posAdjust. Zero in a scene drawn with its own camera, which sets both.
		float eyePosition[3]{};
		// PS SSRParams (16), xyz: the settings at AE 391427 and AE 391430, and the auxiliary-target switch AE 415095.
		// The switch is 1 only inside the post-resolve-depth passes AE 106584 and AE 106588.
		float ssrParams[3]{};
		// VS WorldMapOverlayParameters (8) and PS WorldMapOverlayParametersPS (17) for WorldMap passes: AE 414639 and AE 414642.
		float worldMapVS[4]{};
		float worldMapPS[4]{};
		// PS AmbientSpecularTintAndFresnelPower (6) for AmbientSpecular passes, which include every True PBR pass.
		// Vanilla SetupGeometry does not write it. SSE Engine Fixes patches it in around AE 107300 + 0xb1c, copying BSShaderManager::State+0xfc.
		// ambientSpecularFix is set when that patch is present.
		bool ambientSpecularFix = false;
		float ambientSpecular[4]{};

		/** @brief Whether two frames give every pipeline the same block in what a bindless draw reads. If so, no pipeline's posted constants change. */
		bool SamePipelineInputs(const PipelineFrame& a_other) const;
	};

	/** @brief The units lighting colours are in. */
	enum class Units : std::uint8_t
	{
		Scene,   // what the world is lit in: Linear Lighting's working space while it is on, Sky Sync's physical sun
		Engine,  // the engine's own, for a target that shows the shader's output with no exposure or tonemapping after it
	};

	/** @brief The world's sun (ShadowSceneNode 0). The frame start's game half takes it (FrameGlobals::pipeline). */
	PipelineFrame SamplePipelineFrame();
	/**
	 * @brief The same for another scene's sun, such as a menu scene node's. a_hdr, when given, is the HDR multiplier DirLightColor scales
	 * by in place of the ImageSpace manager's current one. a_units chooses the colours' units for the sun and the ambient.
	 */
	PipelineFrame SamplePipelineFrame(const RE::BSLight* a_sun, const float* a_hdr = nullptr, Units a_units = Units::Scene);

	/**
	 * @brief What SetupGeometry on a pipeline's template pass, the sun alone, writes into its PerGeometry block. kUnwrittenBits mark the rest.
	 * Per-object variables are left unwritten rather than taken from a template object.
	 * a_forward: the pipeline draws in the engine's blended draw, where the auxiliary-target switch is 1, so the shader marks the TAA mask.
	 * Returns false without a sun, since the template pass would not exist.
	 */
	bool PipelineGeometryConstants(std::uint32_t a_passDescriptor, const PipelineFrame& a_frame, GeometryConstants& a_out, bool a_forward = false);

	/** @brief Writes a_frame's lighting into a_out (FrameLighting). Leaves what no Lighting stage reads. a_frame has a sun. */
	void WriteFrameLighting(const PipelineFrame& a_frame, std::array<float, 24>& a_out);
}
