// The engine's state tables and the decal depth-bias selection.

#include "SceneRenderer/Gpu/Pipelines/EngineStates.h"
#include "SceneRenderer/EngineAccess/EngineAccess.h"
#include "Snapshot/EngineReads.h"

#include "Deferred.h"
#include "EnginePorts/Pipeline/Descriptions.h"

namespace SceneRenderer
{
	RasterStateArray& EngineRasterStates()
	{
		static auto* states = reinterpret_cast<RasterStateArray*>(REL::RelocationID(524748, 411363).address());
		return *states;
	}

	namespace
	{
		using BlendStateArray = ID3D11BlendState* [7][2][13][2];  // [blend mode][alpha to coverage][write mode][extra]

		ID3D11BlendState* BlendStateAt(const BlendStateArray& a_table, std::uint32_t a_blendMode, std::uint32_t a_alphaToCoverage, std::uint32_t a_writeMode, std::uint32_t a_extra)
		{
			if (a_blendMode >= std::extent_v<BlendStateArray, 0> || a_alphaToCoverage >= std::extent_v<BlendStateArray, 1> || a_writeMode >= std::extent_v<BlendStateArray, 2> ||
				a_extra >= std::extent_v<BlendStateArray, 3>)
				return nullptr;
			return a_table[a_blendMode][a_alphaToCoverage][a_writeMode][a_extra];
		}
	}

	ID3D11BlendState* DeferredBlendState(std::uint32_t a_blendMode, std::uint32_t a_alphaToCoverage, std::uint32_t a_writeMode, std::uint32_t a_extra)
	{
		auto* deferred = globals::deferred;
		return deferred ? BlendStateAt(deferred->deferredBlendStates, a_blendMode, a_alphaToCoverage, a_writeMode, a_extra) : nullptr;
	}

	ID3D11BlendState* ForwardBlendState(std::uint32_t a_blendMode, std::uint32_t a_alphaToCoverage, std::uint32_t a_writeMode, std::uint32_t a_extra)
	{
		auto* deferred = globals::deferred;
		// Entry [0][0][1][0] always exists, so it tells whether the table is kept.
		if (deferred && deferred->forwardBlendStates[0][0][1][0])
			return BlendStateAt(deferred->forwardBlendStates, a_blendMode, a_alphaToCoverage, a_writeMode, a_extra);
		return ::RenderGraph::Engine::Pipeline::EngineBlendState(a_blendMode, a_alphaToCoverage, a_writeMode, a_extra);
	}

	std::uint32_t DecalDepthBiasMode(std::uint32_t a_decalGroup)
	{
		return DecalDepthBiasMode(a_decalGroup, CS_ENGINE_READ(Camera, CapturePoint, RE::DrawWorld::GetSingleton()).disableSunShadows);
	}

	std::uint32_t DecalDepthBiasMode(std::uint32_t a_decalGroup, bool a_variant)
	{
		// The byte the ToggleDepthBias console command flips, read by FUN_1414b3bb0. The same logic on SE 1.5.97.
		static const REL::Relocation<std::uint8_t*> depthBiasEnabled{ REL::Offset(Engine::Address::kDepthBiasEnabled) };
		const std::uint32_t variant = a_variant ? 1u : 0u;
		switch (a_decalGroup) {
		case 1:
			return *depthBiasEnabled ? 6u + variant : 0u;
		case 2:
			return 10u + variant;
		case 3:
			// A multi-index shape's layer, geometry group 2 (FUN_1414b3bb0 at 1414b3c7a).
			return *depthBiasEnabled ? 8u + variant : 0u;
		default:
			return 0;
		}
	}
}
