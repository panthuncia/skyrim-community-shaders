#pragma once

// What the native draw families read and compute alike: a game texture's view, a declared target's format, an object's matrix and
// the bound test of the engine's culls.

#include "EnginePorts/Targets/TargetRef.h"
#include "Snapshot/ShadowCameras.h"

#include <array>
#include <cstdint>

namespace SceneRenderer::Family
{
	/** @brief The D3D11 view behind a NiSourceTexture's renderer texture (+0x48, then +0x10), without its tripwire wrapper, or null. */
	ID3D11ShaderResourceView* ViewOf(const void* a_texture);

	/** @brief The rhi format an engine target is drawn in (its RTV's, DSV's or cube's), as a program key holds it. 0 for an unknown target. */
	std::uint32_t TargetFormat(::RenderGraph::Engine::Targets::TargetRef a_target);

	inline std::uint32_t ColourFormat(std::uint32_t a_target)
	{
		namespace Targets = ::RenderGraph::Engine::Targets;
		return TargetFormat(Targets::Colour(a_target, Targets::View::Rtv));
	}

	inline std::uint32_t DepthFormat(std::uint32_t a_target)
	{
		namespace Targets = ::RenderGraph::Engine::Targets;
		return TargetFormat(Targets::Depth(a_target, Targets::View::Dsv));
	}

	/**
	 * @brief The engine's 4x4 of a transform (13 floats), less a position (3 floats): the rows are the scaled rotation's columns
	 * (AE 0x1414aaf10). The operations keep the engine's order, so the matrix is the engine's to the bit.
	 */
	inline std::array<float, 16> MatrixOf(const float* a_transform, const float* a_adjust)
	{
		const float* r = a_transform;
		const float s = a_transform[12];
		return { s * r[0], s * r[3], s * r[6], 0.0f,
			s * r[1], s * r[4], s * r[7], 0.0f,
			s * r[2], s * r[5], s * r[8], 0.0f,
			a_transform[9] - a_adjust[0], a_transform[10] - a_adjust[1], a_transform[11] - a_adjust[2], 1.0f };
	}

	/** @brief D3DXMatrixMultiplyTranspose: transpose(a * b), each matrix 16 floats. */
	inline void MultiplyTranspose(const float* a_a, const float* a_b, float* a_out)
	{
		for (int i = 0; i < 4; ++i)
			for (int j = 0; j < 4; ++j) {
				float sum = 0.0f;
				for (int k = 0; k < 4; ++k)
					sum += a_a[i * 4 + k] * a_b[k * 4 + j];
				a_out[j * 4 + i] = sum;
			}
	}

	/** @brief Whether a bound lies wholly outside a plane of the set (NiCullingProcess's test: n.c - d < -r). */
	inline bool Outside(const RE::NiBound& a_bound, const ::DCLF::ShadowCameras::Planes& a_planes)
	{
		for (std::uint32_t p = 0; p < 6; ++p) {
			if (!(a_planes.mask & (1u << p)))
				continue;
			const auto& plane = a_planes.plane[p];
			const float distance = plane[0] * a_bound.center.x + plane[1] * a_bound.center.y + plane[2] * a_bound.center.z - plane[3];
			if (distance < -a_bound.radius)
				return true;
		}
		return false;
	}
}
