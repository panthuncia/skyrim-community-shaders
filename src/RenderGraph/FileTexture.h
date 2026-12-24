#pragma once

#include <filesystem>
#include <memory>
#include <string_view>

namespace GraphResources
{
	class Texture2D;
}

namespace RenderGraph
{
	/**
	 * @brief Loads a DDS file (a 2D texture, an array or a cubemap, with its mips) into a persistent graph texture and publishes it
	 * under a_id, which also names it. It has no D3D11 side. Graph modes, at setup, on the render thread. Fatal when the file cannot
	 * be read.
	 */
	std::unique_ptr<GraphResources::Texture2D> PublishFileTexture(const std::filesystem::path& a_path, std::string_view a_id);
}
