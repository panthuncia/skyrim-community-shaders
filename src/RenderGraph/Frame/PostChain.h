#pragma once

#include "RenderGraph/Frame/FrameDescription.h"

#include <array>
#include <cstdint>

namespace RenderGraph::Frame
{
	class OneShot;
}

/**
 * @brief Reads the world post chain's state for CS's own post passes.
 *
 * The chain is ImageSpaceManager::RenderWorldPostProcess (SE 100430, AE 107148), which runs the volumetric lighting,
 * RenderPreTonemapComposites (99024 / 105675) and RenderEndOfFrameEffects (99023 / 105674).
 * This file reads which effects are on at Renderer::Begin, the RenderWorld scopes' state, and runs the chain in its place.
 */
namespace RenderGraph::Frame::PostChain
{
	/**
	 * @brief The world's image behind a menu that freezes it: the post stage's copy of the final target into kMENUBG. While it is due,
	 * a frozen frame draws the world again. Render owner.
	 */
	OneShot& MenuBackground();

	/** @brief The world post chain into a_target, in place of the engine's RenderWorldPostProcess. Render owner. */
	void RunWorld(std::uint32_t a_target);

	/**
	 * @brief The chain's end-of-frame effects from a_source into a_final, in place of RenderEndOfFrameEffects. Their end ends the post
	 * stage. Render owner, inside RunWorld.
	 */
	void RunEndOfFrame(std::int32_t a_source, std::int32_t a_final);
	/** @brief The game's depth of field among the end-of-frame slots' bits. Post Processing's takes its place on the render side: the game thread can't know which frame draws. */
	constexpr std::uint8_t kDepthOfFieldSlot = 1u << 3;

	/** @brief The post fields of this frame: the game's part from the snapshot, the rest render state. Render owner. read is false without a snapshot of the ImageSpace manager. */
	PostFields Read();

	/** @brief Which steps of Main::RenderWorld's image space scopes are on, from the snapshot. The defaults without one. Render owner. */
	WorldFields ReadWorld();

	/**
	 * @brief Refraction geometry's normals were drawn this frame, which turns the refraction effect on. The state is CS's: the engine's
	 * functions for the two flags it had are all replaced. Render owner.
	 */
	void NoteRefractionDrawn();
	bool RefractionDrawn();
	/** @brief The refraction effect ran, so the next needs new normals. Render owner. */
	void ClearRefractionDrawn();

	/** @brief Whether the world post chain is running now. Render owner. */
	bool InChain();

	/**
	 * @brief The luminance chain's level count, as ImageSpaceEffectHDR::Render (100465 / 107183) loops. It goes down a quarter
	 * per level to 1x1, or to 2x2 with the option (513488 / 391336) and without its override (528106 / 415051).
	 */
	std::uint32_t LuminanceLevels();

	/** @brief The VL target this frame is kIMAGESPACE_VOLUMETRIC_LIGHTING + (~counter & 1), by CS's counter. */
	std::uint32_t VolumetricParity();

	/**
	 * @brief The engine's jitter sequence, computed by CS: with TAA on, the next of the eight State table entries (State +0xC0 the
	 * index, +0xC4 and +0xE4 the tables) scaled to the screen; else zero. Returns it. Main_UpdateJitter calls it in
	 * place of the engine's (AE 77245 +0xE2). The engine's
	 * State stays unjittered: the jitter is kept render-side (Snapshot::FrameCamera). Render thread.
	 */
	std::array<float, 2> UpdateJitter(RE::BSGraphics::State* a_state);

	/** @brief Fills a_frame.post at Renderer::Begin: the chain as read now, or as the last frame that drew it had it. Render owner. */
	void OnBegin(Description& a_frame);
}
