#pragma once

// DCLF's stages on D3D12: the pulled builds' frame rewrite, and OMS's DXIL reflection. Any thread.

#include <ORGModuleServices/ShaderReflection.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

namespace org::services
{
	struct ShaderCompileRequest;
}

namespace SceneRenderer::DxilStages
{
	/** @brief Marks a D3D12 pulled build, which is preprocessed and rewritten before it compiles. */
	inline constexpr const wchar_t* kFrameDefine = L"DCLF_D3D12_FRAME";
	/** @brief The same for Utility, whose blocks come from the shadow view's push words. */
	inline constexpr const wchar_t* kShadowFrameDefine = L"DCLF_D3D12_SHADOW_FRAME";
	// Lighting's pixel stage as a compute stage (FoliageVisibility.h): it reads the pixel stage's blocks.
	inline constexpr const wchar_t* kFoliageLightDefine = L"DCLF_FOLIAGE_LIGHT";

	using org::services::IsDxil;

	/** @brief A DXIL module by content: its hash, size and the container's own digest (bytes 4-19). */
	struct ModuleKey
	{
		std::uint64_t hash = 0;
		std::uint64_t size = 0;
		std::array<std::byte, 16> digest{};
		bool operator==(const ModuleKey&) const = default;
	};

	struct ModuleKeyHash
	{
		using is_avalanching = void;
		std::uint64_t operator()(const ModuleKey& a_key) const noexcept { return a_key.hash; }
	};

	ModuleKey KeyOf(std::span<const std::byte> a_module);

	/** @brief Kept per module for the session, because DXC disassembles the whole module. A stage DXC cannot read counts as deferring depth. */
	using FragmentFacts = org::services::DxilFragmentFacts;
	FragmentFacts Fragment(std::span<const std::byte> a_dxil);

	bool NeedsFrameSource(const org::services::ShaderCompileRequest& a_request);

	/** @brief Has a D3D12 pulled build's source preprocessed with Common/DCLFFrameRecord.hlsli and rewritten by FrameSource. */
	void AddFrameTransform(org::services::ShaderCompileRequest& a_request);
}
