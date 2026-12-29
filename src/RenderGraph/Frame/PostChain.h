#pragma once

#include "RenderGraph/Frame/FrameDescription.h"

#include <array>
#include <cstdint>

namespace RenderGraph::Frame
{
	class OneShot;
}

/**
 * @brief CS's world post chain, in place of ImageSpaceManager::RenderWorldPostProcess (SE 100430, AE 107148) with its
 * RenderPreTonemapComposites (99024 / 105675) and RenderEndOfFrameEffects (99023 / 105674). Render owner.
 */
namespace RenderGraph::Frame::PostChain
{
	/** @brief The copy of the world into kMENUBG behind a menu that freezes it. While it is due, a frozen frame draws the world again. */
	OneShot& MenuBackground();

	void RunWorld(std::uint32_t a_target);

	/** @brief The end-of-frame effects from a_source into a_final, inside RunWorld. Their end ends the post stage. */
	void RunEndOfFrame(std::int32_t a_source, std::int32_t a_final);
	/** @brief The game's depth of field among the end-of-frame slots. The render side replaces it with Post Processing's. */
	constexpr std::uint8_t kDepthOfFieldSlot = 1u << 3;

	/** @brief This frame's fields: the game's part from the snapshot, the rest from render state. */
	PostFields Read();

	/** @brief Which image space scopes of RenderWorld are on, from the snapshot. The defaults without one. */
	WorldFields ReadWorld();

	/** @brief Refraction geometry's normals were drawn this frame, which turns the refraction effect on. */
	void NoteRefractionDrawn();
	bool RefractionDrawn();
	/** @brief The refraction effect ran, so the next needs new normals. */
	void ClearRefractionDrawn();

	/** @brief Whether RunWorld is running. */
	bool InChain();

	/**
	 * @brief The luminance chain's level count, as ImageSpaceEffectHDR::Render (100465 / 107183) loops: a quarter per level down to 1x1, or
	 * to 2x2 with the option (513488 / 391336) and without its override (528106 / 415051).
	 */
	std::uint32_t LuminanceLevels();

	/** @brief This frame's VL target is kIMAGESPACE_VOLUMETRIC_LIGHTING plus this. */
	std::uint32_t VolumetricParity();

	/**
	 * @brief The engine's jitter sequence, computed by CS in place of the engine's (AE 77245 +0xE2): the next of State's eight table entries
	 * (+0xC0 the index, +0xC4 and +0xE4 the tables), scaled to the screen, or zero without TAA. The engine's State stays unjittered.
	 */
	std::array<float, 2> UpdateJitter(RE::BSGraphics::State* a_state);

	/** @brief Fills a_frame.post at Renderer::Begin: the chain as read now, or as the last frame that drew it had it. */
	void OnBegin(Description& a_frame);
}
