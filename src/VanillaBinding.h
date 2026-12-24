#pragma once

#include <span>
#include <string_view>

struct ID3D11ShaderResourceView;

namespace RE
{
	class BSRenderPass;
}

namespace VanillaBinding
{
	/** Which of the shared constant buffers BindSharedConstantBuffers binds. */
	enum class SharedBuffers
	{
		All,       ///< PS b4-b6 (Permutation, SharedData, FeatureData) and CS b5-b6.
		DataOnly,  ///< PS and CS b5-b6 only, for passes that own PS b4 (Post Processing's Composite).
	};

	/** @brief Binds the shared constant buffers at the slots the shaders declare them on. */
	void BindSharedConstantBuffers(SharedBuffers a_buffers = SharedBuffers::All);
	void BindSceneDepth();

	/**
	 * @brief The scene depth view BindSceneDepth last bound at PS t17 (Util::GetCurrentSceneDepthSRV(true) then). Render thread.
	 * Graph passes that read what t17 holds take it from here, not from the D3D11 context.
	 */
	ID3D11ShaderResourceView* LastSceneDepth();
	/** @brief Graph modes, render thread: the published id of LastSceneDepth's texture. Empty before the first bind, or when it is none of SceneDepthIds. */
	std::string_view LastSceneDepthId();
	/** @brief Every id LastSceneDepthId answers: Terrain Blending's two blended depths and the engine's Z-prepass copy. */
	std::span<const std::string_view> SceneDepthIds();
	void BindSkyResources(const RE::BSRenderPass* a_pass);

	/** @brief Binds the shared constant buffers and lighting resources the grass vertex shader reads. */
	void BindGrassResources();

	/** @brief Binds the instance lighting samplers and SRVs to the grass vertex shader or the culling shader. */
	void BindGrassLighting(bool a_compute);

	void BindDrawResources();
}
