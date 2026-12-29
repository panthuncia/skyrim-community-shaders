#pragma once

#include <span>
#include <string_view>

struct ID3D11ShaderResourceView;

namespace VanillaBinding
{
	/** @brief Keeps the scene depth view as it is now for LastSceneDepth, with each shared data upload. Render thread. */
	void NoteSceneDepth();

	/** @brief The view graph passes read as the frame's scene depth. Render thread. */
	ID3D11ShaderResourceView* LastSceneDepth();
	/** @brief The published id of LastSceneDepth's texture, one of SceneDepthIds, or empty. Render thread. */
	std::string_view LastSceneDepthId();
	std::span<const std::string_view> SceneDepthIds();
}
