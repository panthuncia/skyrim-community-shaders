#pragma once

#include <span>
#include <string_view>

struct ID3D11ShaderResourceView;

namespace VanillaBinding
{
	/** @brief Keeps the scene depth view as it is now (Util::GetCurrentSceneDepthSRV(true)) for LastSceneDepth, with each shared data upload. Render thread. */
	void NoteSceneDepth();

	/** @brief The scene depth view NoteSceneDepth kept last, which graph passes read as the frame's scene depth. Render thread. */
	ID3D11ShaderResourceView* LastSceneDepth();
	/** @brief Render thread: the published id of LastSceneDepth's texture. Empty before the first NoteSceneDepth, or when it is none of SceneDepthIds. */
	std::string_view LastSceneDepthId();
	/** @brief Every id LastSceneDepthId answers: Terrain Blending's two blended depths and the engine's Z-prepass copy. */
	std::span<const std::string_view> SceneDepthIds();
}
