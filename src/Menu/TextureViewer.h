#pragma once

#include "RenderGraph/FrameAnchors.h"

#include <array>
#include <cstdint>
#include <string_view>

/**
 * @brief Pictures of graph textures in the menu.
 *
 * One client at the Overlay anchor, before ImGui's draws, converts every texture the UI asked for (Image) into a tile of one
 * image, which ImGui then draws. The texture a tile shows is what the registration is made for, so choosing another one builds
 * the interface stage's graph again and no other. The mip, slice, channel and range are the run's latch values. While the UI
 * asks for nothing the client has no registration and its image is one texel.
 *
 * Render thread, all of it.
 */
namespace TextureViewer
{
	/** @brief The client's id, which its passes' names start with. */
	inline constexpr std::string_view kClientId = "cs.texture-viewer";

	/** @brief What of a texture is shown, and how. */
	struct View
	{
		std::uint32_t mip = 0;
		std::uint32_t slice = 0;                   // an array's slice, a volume's depth slice or a cube's face
		std::uint32_t channel = 0;                 // 0 for RGB, then R, G, B, A
		bool densityWeighted = false;              // G, B and A are stored multiplied by R
		std::array<float, 2> range{ 0.0f, 1.0f };  // the values shown black and white
		bool smooth = false;                       // filter between texels, for a picture. Flat textures only, in a format that can be filtered
	};

	/** @brief Before the ImGui client is declared. Declares the image and the client. */
	void Setup();

	/** @brief Each frame before the UI is built, drawn or not: a texture the last frame's UI did not ask for is let go. */
	void BeginFrame();

	/** @brief In the UI: a_texture a_width pixels wide. A text stands in for it until its passes run, or when it cannot be shown. */
	void Image(const FrameAnchors::Texture& a_texture, const View& a_view, float a_width);

	/** @brief In the UI: the viewer, with a list of every graph texture by name. */
	void DrawPanel();

	/** @brief The image the tiles are in, which the ImGui draw pass reads. */
	FrameAnchors::Texture Output();

	/** @brief Whether an ImTextureID stands for Output(). */
	bool IsOutput(std::uint64_t a_texture);
}
