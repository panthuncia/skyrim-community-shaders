#pragma once

#include "Compat/LocalMapLook.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>

/**
* @brief The engine's ImageSpace draws on the render graph.
*
* Two sources, one table. The world's effects are computed from the snapshot and staged by CS (the Native*.cpp files compute, the *Steps.cpp
* files declare the passes). Menus still call the engine's effect functions: Hooks.cpp catches the draw and looks up the same table. A new
* world effect takes the first way.
*
* Each engine effect step is a CS pass held by a CS stage (WorldSteps.cpp, ChainSteps.cpp, StartSteps.cpp, MenuSteps.cpp), which
* draws through its run gate with CS's HLSL for the effect. In the world chain CS computes each step's rows from the game's values,
* with no engine draw (NativeSteps, NativePost). A menu's copies come from a hook on the engine's draw, which is withheld
* (StepSource.h). A draw with no pass is a mismatch. Effects whose vertex shader writes no SV_Position are taken with no pass.
*/
struct ID3D11ShaderResourceView;

namespace GraphResources
{
	class Resource;
}

namespace rhi
{
	enum class Format : std::uint32_t;
}

namespace RenderGraph::Engine
{
	struct TonemapTargets;
}

namespace RenderGraph::Engine::Native::WaterEffects
{
	struct Work;
	struct Simulation;
}

namespace RenderGraph::Engine::ImageSpace
{
	struct GameInputs;
	struct WorldSettings;

	/**
	* @brief The adopted snapshot's ImageSpace inputs, which CS's post chain draws from, so the frame's description
	* at Begin reads the same values. Null before the first snapshot. Render owner.
	*/
	const GameInputs* SnapshotInputs();

	/**
	* @brief The adopted snapshot's world settings (the RenderWorld scopes' INI values, switches and portal fog), which
	* the native scopes draw from, so the frame's description at Begin reads the same values. Null as SnapshotInputs. Render owner.
	*/
	const WorldSettings* SnapshotWorld();

	/**
	* @brief Whether RenderSSAO's second call changes kMAIN in this frame. If not, neither it nor the copy it reads is drawn.
	* The frame's description at Begin and the native scope both ask here. Render owner.
	*/
	bool WorldCompositeDraws(const WorldSettings& a_world);

	/**
	* @brief Whether the frame draws the SAO: it is on, and the adopted revision has its textures and steps. Until then a frame is
	* drawn without it. Render owner.
	*/
	bool SaoDraws(const WorldSettings& a_world);

	/**
	* @brief Whether a save's screenshot is due: the snapshot's save screenshot count is ahead of the last submitted copy, or the
	* copy's target was replaced since. False before the first snapshot. Render owner.
	*/
	bool SaveScreenshotDue();

	/**
	* @brief Whether this render frame applies a TAA history reset the game asked for (the loading menu's flag, taken in
	* the snapshot capture). True for one render, the first world render after the snapshot's count moves.
	* Render owner.
	*/
	bool TaaResetDue();

	/** @brief Published at Setup so the water draws read the texture the flow copies write. Not published without the flow copy port. */
	inline constexpr std::string_view kFlowMapId = "cs.d3d11.engine.flow-map";

	/** @brief Whether a_source is the flow map CS made at setup. It lives as long as the process, so the slot may take another. */
	bool IsSetupFlowMap(const RE::NiSourceTexture* a_source);

	/** @brief Call with the other engine hooks. A failure is fatal. */
	void Install();

	/** @brief State::Setup, once the graph is up. */
	void Setup();

	/** @brief The world chain's RenderEndOfFrameEffects. True at entry with the target it runs into, false at return. Render owner. */
	void OnEndOfFrame(bool a_begin, std::int32_t a_final = -1);

	/** @brief The start of an ImageSpace override's data: the HDR, cinematic, tint and depth of field values. */
	using MenuOverride = std::array<float, 20>;

	/**
	* @brief The ImageSpace override (manager +0xB0) the game has set now, or none. For a menu scene's render, which copies the scene from
	* the game in the same call: the game thread makes it, or the thread that runs a loading screen, never the render thread. The data is
	* an ImageSpace form's or the map's own, which no menu frees when it closes. But a menu that closes sets the pointer back, so read it
	* once for each render.
	*/
	std::optional<MenuOverride> ReadMenuOverride();

	/**
	* @brief Native: a menu scene's HDR effect from a_source into a_final, as UI3DSceneManager::Render's RenderEndOfFrameEffects draws it
	* for a light scheme with an ImageSpace override: the menu composite's HDR steps with CS's rows from the override's data, and no
	* engine call. False with CS's ImageSpace off. Render owner, inside the UI stage.
	*/
	bool MenuSceneHdr(std::int32_t a_source, std::int32_t a_final, const MenuOverride& a_override);
	/** @brief What ISLocalMap makes of the local map's scene. */
	struct LocalMapForm
	{
		std::array<float, 2> texel{};  // 1 / the local map's size
		// Whether the fog of war was drawn into the scene's alpha. Without it the whole map shows.
		bool fogOfWar = true;
		Compat::LocalMapLook look{};
	};
	/** @brief Native: the local map's ISLocalMap from kLOCAL_MAP_SWAP into kLOCAL_MAP. False when not staged. */
	bool LocalMapEffect(const LocalMapForm& a_form);
	/**
	* @brief Install time: a_take is asked first in every ImageSpaceManager::RenderEffect of ISLocalMap, on the calling thread. When it
	* returns true the call belongs to a map drawn another way, and nothing is drawn for it.
	*/
	void SetForeignLocalMap(bool (*a_take)(const void* a_caller));
	/**
	* @brief Game thread, inside a capture: how the local map is drawn now. Local Map Upgrade says it itself. Any other mod says it by
	* putting its pixel shader in ISLocalMap: Local Map Enhanced's look comes from its settings, another mod's map gets the scene's colours.
	*/
	Compat::LocalMapLook ReadLocalMapLook();
	/** @brief The look of the map menu's local map, from the frame's snapshot. Render owner. */
	Compat::LocalMapLook MapMenuLook();

	/**
	* @brief The world post chain (Frame::PostChain::RunWorld): volumetric lighting, the snapshot's B fields, then CS's steps in the
	* engine's order. Render owner.
	*/
	void WorldPostProcess(std::uint32_t a_target);

	/**
	* @brief Native: Main::RenderWorld's ImageSpace calls in its order (SE 100424, AE 107142): RenderSSAO, the copy of kMAIN
	* into kSNOW_SWAP, then RenderSSAO's composite. CS's native RenderWorld calls it. Render owner.
	*/
	void RenderWorldImageSpace();

	/**
	* @brief The pre-resolve's reflections pass (SE 100428, AE 107146) in CS's RenderWorld, with no engine call.
	* Nothing is drawn while CS cannot stage the world steps. Render owner.
	*/
	void NativeReflections();

	/** @brief The post-resolve's water blend (SE 100550, AE 107285) in CS's RenderWorld, as NativeReflections. Render owner. */
	void NativeWaterBlend();

	/** @brief A face tint bake's ISAlphaBlend pixel rows (PS b2), as the generic SetupGeometry would write them from its param. */
	struct TintRows
	{
		std::array<std::byte, 1024> bytes{};
		std::uint32_t size = 0;
		std::array<std::uint8_t, 64> offsets{};
		std::uint32_t count = 0;
	};

	/**
	* @brief Native, game thread (the capture): a_out from a face tint job's ImageSpaceShaderParam. Returns why it cannot, or null.
	* Reads the engine's ISAlphaBlend shader object for its row table.
	*/
	const char* BuildTintRows(const void* a_param, TintRows& a_out);

	/**
	* @brief Native: stages one face tint bake as the face tint step (ISAlphaBlend into kPLAYER_FACEGEN_TINT), from the bake's sixteen
	* mask views (null reads the null texture) and rows, with no engine call. False when the frame holds no build with the step yet,
	* or a mask is still loading: nothing is staged, and the caller stages it again the next frame. Render owner, inside the pre-depth stage.
	*/
	bool StageFaceTint(const std::array<ID3D11ShaderResourceView*, 16>& a_masks, const TintRows& a_rows);

	/**
	* @brief Native: the water work the game side planned (Native/WaterEffects.h) as start steps with CS's rows: a_simulation's waiting
	* displacement steps in order and its flow copies, then a_work's mask. The steps and copies the frame's build has no room or no pass
	* for go on waiting; a_work draws nothing while CS cannot stage the start steps. Render owner.
	*/
	void StageNativeWater(const Native::WaterEffects::Work& a_work, Native::WaterEffects::Simulation& a_simulation);

	/**
	* @brief The world chain's end-of-frame effects from a_source into a_final, between OnEndOfFrame's begin and end. Render owner.
	*/
	void WorldEndOfFrame(std::int32_t a_source, std::int32_t a_final);

	/** @brief Renderer::Begin, after the frame's schedule was chosen. Render owner. */
	void OnFrameBegin();

	/**
	* @brief The engine target set's sizes changed (a native resize). Raises the ImageSpace shape with them, since its SAO
	* level count and luminance chain follow the screen: one revision then carries the new targets and the steps built for them. Render
	* owner.
	*/
	void OnTargetsResized();

	/**
	* @brief The published id of the adapted luminance written last, one of AdaptedLuminanceIds. Empty before the first one. The HDR
	* effect moves it, so a reader before the post chain gets the last frame's. Render owner.
	*/
	std::string_view AdaptedLuminanceId();

	/** @brief Both ids of CS's adapted luminance pair, for a reader to declare. */
	std::span<const std::string_view> AdaptedLuminanceIds();

	/** @brief CS's adapted luminance pair (AdaptedLuminanceIds), for a client that writes it in place of the HDR effect. */
	struct AdaptedLuminancePair
	{
		std::array<const GraphResources::Resource*, 2> twins{};  // by parity, nulls when CS does not own the pair
		rhi::Format format{};                                    // fixed for the session
	};

	/** @brief Effects11's graph chain writes its adaptation into both parities. Render owner. */
	AdaptedLuminancePair AdaptedLuminanceTargets();

	/** @brief Says that such a client writes the pair this frame, so AdaptedLuminanceId names it. Render owner. */
	void NoteAdaptedLuminanceWritten();

	/** @brief World chain HDR effect only: kMAIN before the tonemap and the final target after. False elsewhere. Render owner. */
	bool ChainTonemapTargets(TonemapTargets& a_out);

	/**
	* @brief The world chain's tonemap targets while CS's steps draw it (SceneInMain): kMAIN, and the final target the chain's tonemap
	* step writes, which its later steps (TAA, the LDR slots) read. False elsewhere. Render owner.
	*/
	bool ChainSceneTargets(TonemapTargets& a_out);

	/**
	* @brief A display-sized transient in kMAIN's format. A Post Processing chain that ends with Composite leaves its result here
	* (PostProcessingPasses::PostsScene) and the world chain's tonemap reads it, so no copy back is drawn. Null without Post Processing.
	*/
	const GraphResources::Resource* PostedScene();

	/** @brief Whether this frame's world chain tonemap can read PostedScene. False for a menu's tonemap. Render owner. */
	bool TonemapReadsPosted();

	/**
	* @brief Whether CS's steps draw the world chain's ImageSpace effects now, inside its RenderEndOfFrameEffects.
	* Then the scene the HDR tonemap reads is in kMAIN, whatever target the engine names. CS's refraction step copies back into kMAIN,
	* where the engine's refraction wrote kMAIN_COPY. Render owner.
	*/
	bool SceneInMain();
}
