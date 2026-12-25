#pragma once

#include "RenderGraph/Frame/Variables.h"
#include "RenderGraph/FrameAnchors.h"

#include <cstdint>
#include <string_view>

/**
* @brief The copies of kMAIN and the main depth into the display pair (DisplayColour, DisplayDepth), for a world at the display size.
*
* The copies run in every frame the UI stage draws, but for what a world frame can do without:
* - Colour: refraction can draw from kMAIN straight into DisplayColour (ColourDrawn).
* - Depth: the passes after the upscale read the main depth itself (SceneDepth), and the menus clear DisplayDepth before they use it.
*   Each version of DisplayDepth takes one copy, so the menus' stencil-only clears find a texture that was written.
*
* Render owner, native mode.
*/
namespace RenderGraph::Engine::Targets::DisplayFill
{
	/** @brief Whether the world's screen targets have the display's size under a_values, which are Frame::Inputs or the adopted revision. */
	template <class Values>
	bool WorldAtDisplaySize(const Values& a_values)
	{
		return Frame::Vars::WorldSize(a_values) == a_values.Get(Frame::Vars::DisplaySize());
	}

	/**
	* @brief The scene's depth as the post passes after the upscale read it, for a graph made with a_worldAtDisplaySize: the main depth
	* itself, or DisplayDepth when the world is smaller than the display.
	*/
	FrameAnchors::Texture SceneDepth(bool a_worldAtDisplaySize);

	/**
	* @brief Adds the copies to the client a_id, which is at the Upscale anchor. a_colour is false for a client that fills the colour itself.
	* The client's commit must call Commit.
	*/
	void Add(FrameAnchors::ClientDesc& a_client, std::string_view a_id, std::int32_t a_order, bool a_colour);

	/** @brief In the client's commit: leaves the depth copy out once DisplayDepth's version took one. */
	void Commit();

	/** @brief The frame draws DisplayColour from kMAIN itself, so the colour copy is left out. For a build whose client copies the colour. */
	void ColourDrawn();
}
