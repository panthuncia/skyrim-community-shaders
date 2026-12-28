#pragma once

// The engine's camera and accumulator functions the sun's and the local lights' cameras share.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/EngineAccess/EngineAccess.h"

#include <cstddef>
#include <cstdint>

namespace DCLF::Features::Shadows::Native::EngineCameras
{
	/** @brief The allocation context the engine sets around the shadow lights' accumulators and the cascades' cameras. */
	inline constexpr std::uint32_t kMemoryContext = 0x1D;

	/** @brief A NiCamera in the engine's heap, under the caller's allocation context. Null when the allocation fails. */
	inline RE::NiCamera* NewCamera()
	{
		constexpr std::size_t kSize = 0x188;
		using Constructor = RE::NiCamera* (*)(void*);
		static const REL::Relocation<Constructor> construct{ REL::RelocationID(69258, 70624) };  // AE 0x140d2afa0
		void* memory = RE::MemoryManager::GetSingleton()->Allocate(kSize, 0, false);
		return memory ? construct(memory) : nullptr;
	}

	/** @brief A BSShaderAccumulator in the engine's heap, with the argument the shadow lights pass. Null when the allocation fails. */
	inline RE::BSShaderAccumulator* NewAccumulator()
	{
		constexpr std::size_t kSize = 0x180;
		constexpr std::uint32_t kArgument = 99;
		using Constructor = RE::BSShaderAccumulator* (*)(void*, std::uint32_t);
		static const REL::Relocation<Constructor> construct{ REL::RelocationID(99920, 106564) };  // AE 0x1414b1cf0
		const SceneRenderer::Engine::ScopedMemoryContext context(kMemoryContext);
		void* memory = RE::MemoryManager::GetSingleton()->Allocate(kSize, 0, false);
		return memory ? construct(memory, kArgument) : nullptr;
	}

	/** @brief Port of NiCamera::SetViewFrustum (AE FUN_140d2b0e0, SE FUN_140c651d0). The near plane is kept within the camera's limits. */
	inline void SetViewFrustum(RE::NiCamera& a_camera, const RE::NiFrustum& a_frustum)
	{
		auto& data = a_camera.GetRuntimeData2();
		float nearPlane = a_frustum.fNear;
		data.viewFrustum.fNear = nearPlane;
		const float farLimit = a_frustum.fFar / data.maxFarNearRatio;
		if (!(nearPlane >= farLimit)) {
			data.viewFrustum.fNear = farLimit;
			nearPlane = farLimit;
		}
		if (!(nearPlane >= data.minNearPlaneDist))
			data.viewFrustum.fNear = data.minNearPlaneDist;
		data.viewFrustum.fLeft = a_frustum.fLeft;
		data.viewFrustum.fRight = a_frustum.fRight;
		data.viewFrustum.fTop = a_frustum.fTop;
		data.viewFrustum.fBottom = a_frustum.fBottom;
		data.viewFrustum.fFar = a_frustum.fFar;
		data.viewFrustum.bOrtho = a_frustum.bOrtho;
	}
}
