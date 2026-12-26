#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

namespace DirectX
{
	class ScratchImage;
}

namespace GraphResources
{
	class Texture2D;
	class Texture3D;
}

namespace RenderGraph
{
	/**
	 * @brief A persistent graph texture named a_name with a_image's contents: a 2D texture, an array or a cubemap, with its mips.
	 * It has no D3D11 side. Null when a_image is not 2D or the texture cannot be made. Render thread.
	 */
	std::unique_ptr<GraphResources::Texture2D> MakeImageTexture(const DirectX::ScratchImage& a_image, std::string a_name);

	/** @brief MakeImageTexture for a volume. Null when a_image is not one or the texture cannot be made. */
	std::unique_ptr<GraphResources::Texture3D> MakeVolumeTexture(const DirectX::ScratchImage& a_image, std::string a_name);

	/**
	 * @brief Loads a DDS file (a 2D texture, an array or a cubemap, with its mips) into a persistent graph texture and publishes it
	 * under a_id, which also names it. It has no D3D11 side. At setup, on the render thread. Fatal when the file cannot
	 * be read.
	 */
	std::unique_ptr<GraphResources::Texture2D> PublishFileTexture(const std::filesystem::path& a_path, std::string_view a_id);
}
