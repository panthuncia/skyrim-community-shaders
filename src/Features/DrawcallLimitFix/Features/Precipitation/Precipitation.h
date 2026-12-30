#pragma once

#include "RenderGraph/BufferRef.h"

// The rain and snow (BSParticleShader's ENVCUBE techniques), drawn by the render graph with CS's Particle.hlsl. A shader effect's particle
// shader geometry (the Particle techniques) is a DCLF scene object instead (Features/ParticleShader).

#include "Features/DrawcallLimitFix/Integrations/PhysicalSky/PhysicalSky.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"
#include "SceneRenderer/EngineAccess/EngineAccess.h"
#include "SceneRenderer/EngineAccess/Family/EngineDrawFamily.h"
#include "SceneRenderer/EngineAccess/Family/EngineDrawProgram.h"
#include "SceneRenderer/EngineAccess/Family/FamilyClient.h"
#include "SceneRenderer/EngineAccess/Family/LitHeaders.h"

#include <d3d11.h>
#include <winrt/base.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace DCLF::Features::Precipitation
{
	/** @brief EnvCubeSnow or EnvCubeRain. */
	inline constexpr bool PrecipitationTechnique(std::uint32_t a_descriptor) { return a_descriptor == 4 || a_descriptor == 5; }
	inline constexpr std::uint32_t kRainTechnique = 5;

	/** @brief Particle.hlsl's outputs (SetupTechnique). The rain writes its normal into the temporal mask for the water's blend. */
	inline constexpr std::array<std::uint32_t, 2> kTargets{ RE::RENDER_TARGETS::kMAIN, RE::RENDER_TARGETS::kTEMPORAL_AA_MASK };

	/** @brief Source, grayscale, occlusion map, underwater mask. */
	inline constexpr std::uint32_t kMaterialSlots = 4;
	/** @brief The ENVCUBE techniques read all but the grayscale. */
	constexpr bool SlotRead(std::uint32_t a_slot) { return a_slot != 1; }

	/** @brief Particle.hlsl's VS b0, VS b2 (ENVCUBE's) and PS b2. */
	inline constexpr std::uint32_t kVSTechniqueRows = 1, kVSGeometryRows = 23, kPSGeometryRows = 2;

	/** @brief ParticleOrgRain in Particle.hlsl, zero for snow. */
	struct RainConstants
	{
		float4 textureBounds, dropVelocity, gustPush, cameraVelocity;
		float2 textureRadiusScale;
		float projectionScale[2];
		float renderSize[2];
		float fallPhase, motionStretch;
		float rainVisibility, rainRate, storminess;
		std::uint32_t enable;
		std::uint32_t copyIndexCount;   // of the volume, which the draw repeats once per copy
		std::uint32_t raindropNormals;  // a heap index
		float eyeHeight;                // the drawn camera's, in the world
		std::uint32_t padding;
	};
	static_assert(sizeof(RainConstants) == 128, "ParticleOrgRain's layout");

	/** @brief ParticleOrgDraw in Particle.hlsl. */
	struct DrawConstants
	{
		float vsTechnique[kVSTechniqueRows][4];
		float vsGeometry[kVSGeometryRows][4];
		float psGeometry[kPSGeometryRows][4];
		std::uint32_t descriptors[4];  // CS's permutation block
		std::uint32_t vertexStride;
		std::uint32_t firstIndex;
		std::uint32_t vertexLayout[2];  // the draw's VertexDesc
		std::uint32_t textures[kMaterialSlots];
		std::uint32_t samplers[kMaterialSlots];
		RenderGraph::BufferRef vertexRef;
		RenderGraph::BufferRef indexRef;
		Integrations::PhysicalSky::LatchedHandles physSky;
		RainConstants rain;
	};
	static_assert(sizeof(DrawConstants) == 720, "ParticleOrgDraw's layout");

	using DrawLatch = Family::LitHeaders::DrawLatch<DrawConstants>;

	struct Draw
	{
		Family::ProgramKey key;
		std::shared_ptr<const void> program;  // the RasterProgram
		std::uint32_t stencilRef = 0;
		std::uint32_t indexCount = 0;
		Family::Viewport viewport;
		DrawLatch latch{};
	};

	struct Run
	{
		std::vector<Draw> draws;
		Family::LitHeaders::Indices headerIndices{};
		Family::Owners owners;
	};

	Api::Feature Feature();

	void InstallSetup();

	/** @brief TicketPart::Precipitation. At install. */
	void RegisterNativeCapture();

	/** @brief Draws the frame ticket's rain and snow, at the main pass's blended draw point after the forward epoch. Render owner. */
	void NativePrecipitation();

	namespace PrecipitationDraws
	{
		/** @brief Main thread, at CS's setup. */
		void Setup();
		Family::Client<Run>& Clients();
		Family::EngineDrawPrograms& Programs();
	}
}
