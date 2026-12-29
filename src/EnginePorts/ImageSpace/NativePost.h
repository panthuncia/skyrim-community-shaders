#pragma once

#include "EnginePorts/ImageSpace/ChainSteps.h"
#include "EnginePorts/ImageSpace/Core.h"
#include "EnginePorts/ImageSpace/Draws.h"
#include "EnginePorts/ImageSpace/ImageSpace.h"
#include "EnginePorts/ImageSpace/ImageSpaceBlock.h"
#include "EnginePorts/ImageSpace/MenuSteps.h"
#include "EnginePorts/ImageSpace/NativeSteps.h"
#include "EnginePorts/ImageSpace/StartSteps.h"
#include "EnginePorts/ImageSpace/Steps.h"
#include "EnginePorts/ImageSpace/WorldSteps.h"
#include "RenderGraph/Frame/HistoryReset.h"
#include "RenderGraph/Frame/PostChain.h"
#include "RenderGraph/Frame/TemporalHistory.h"
#include "RenderGraph/Native/WaterEffects.h"
#include "State.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace RenderGraph::Engine::ImageSpace
{
	namespace NativePost
	{
		/** @brief The engine global at an Address Library id, a_offset bytes in. */
		template <class T>
		T* At(std::uint64_t a_se, std::uint64_t a_ae, std::ptrdiff_t a_offset = 0)
		{
			return reinterpret_cast<T*>(REL::RelocationID(a_se, a_ae).address() + a_offset);
		}
	}

	namespace NativePost
	{
		/** @brief The engine globals the chain reads, and the flags it takes, resolved once at Install. The comments give the AE ids. */
		struct Globals
		{
			// HDR settings (:Display) and their world map forms.
			const bool* filmic = nullptr;            // 391339 bUseFilmicCurve
			const float* reinhardWhite = nullptr;    // 391342
			const float* filmicWhite = nullptr;      // 391345
			const float* saturationBoost = nullptr;  // 391312
			const float* brightnessBoost = nullptr;  // 391305 fGlobalBrightnessBoost, map 391324 fGlobalMapBrightnessBoost
			const float* brightnessBoostMap = nullptr;
			const float* contrastBoost = nullptr;  // 391309 fGlobalContrastBoost, map 391321 fGlobalMapContrastBoost
			const float* contrastBoostMap = nullptr;
			const float* adaptSpeed = nullptr;     // 391330 fGlobalEyeAdaptSpeedScale
			const float* adaptStrength = nullptr;  // 391333 fGlobalEyeAdaptStrengthScale
			const float* menuTimer = nullptr;      // 391327 fConstHDRAdaptTimerForMenu
			const float* bloomBoost = nullptr;     // 391315 fGlobalBloomThresholdBoost, map 391318
			const float* bloomBoostMap = nullptr;
			const bool* stopAt2 = nullptr;     // 391336: the luminance chain stops at 2x2
			const bool* worldMap = nullptr;    // 415052
			const bool* adaptOff = nullptr;    // 415051: no adaptation, and the chain goes to 1x1
			bool* adaptReset = nullptr;        // 415053: Sky::Update sets it, the HDR effect clears it
			const float* frameTime = nullptr;  // 390954
			const float* range = nullptr;      // 390973, the framebuffer range
			// TAA.
			bool* taaReset = nullptr;             // 391591: ConfigureTAA and the loading menu set it
			const float* taaK = nullptr;          // 391592
			const float* taaBlend = nullptr;      // 391593, four floats
			const float* taaThreshold = nullptr;  // 391611 fTAAEffectThreshold
			// The engine's adapted luminance, its target at +8 (391303). Read only for the engine's clears (TakeAdaptationClear).
			RE::ImageSpaceTexture* adapted = nullptr;  // 391302
			// The bloom blur's weights by radius (AE 391300 +0x108: 0xF0 bytes per radius, a float4 per tap, the weight in x).
			const std::byte* blurWeights = nullptr;       // 391307 - 0xE8
			const bool* eof = nullptr;                    // 391055 gEnableEOFImageSpace
			const bool* hdr = nullptr;                    // 391301
			const std::uint32_t* frameCounter = nullptr;  // 411489
			// The slot effects.
			const std::int32_t* underwater = nullptr;  // 391008: 1 or 2 under water, which picks the depth of field's underwater forms
			// 415121 to 415127: the underwater fog the Fogged composites take. TESWaterSystem::Update writes them each update from the
			// current water type: its colour times a colour multiplier the update keeps, the multiplier's w, then the fog far, near and amount.
			std::array<const float*, 7> underwaterFog{};
			std::array<const float*, 7> dofCustom{};  // 415136 to 415142, the depth of field's custom range (mode bit 0x80)
			const bool* dofCompute = nullptr;         // 391684: the depth of field blurs with its compute shaders
			// The full-screen blur and get hit.
			const bool* blurCameraGate = nullptr;  // 414598: Main::RenderWorld tracks the camera for the blur
			const float* getHitScale = nullptr;    // 415419
			const float* getHitAmount = nullptr;   // 415420
			const float* timer = nullptr;          // 390953: the timer get hit's double vision turns with
			const float* worldMapDof = nullptr;    // 415301: the world map's blur row (four floats), which MapMenu writes
			bool ready = false;
		};

		Globals& G();

		void ResolveGlobals();
		inline constexpr float kDofEpsilon = 1.1920929e-07f;  // FLT_EPSILON

		/** @brief ImageSpaceManager's RE::ImageSpaceData, the blended ImageSpace data. */
		inline constexpr std::uintptr_t kData = 0xC8;

		/** @brief The frame's inputs, as values: the snapshot's GameInputs, and render state read at A, B or the end-of-frame entry. */
		struct ImageSpaceFrame : GameInputs
		{
			bool readB = false;
			bool volumetric = false;          // B: VL is on and its effect is active
			std::array<float, 3> vlColour{};  // B
			// B.
			std::uint8_t slots = 0;               // the game's, and refraction, which turns on mid-frame
			std::uint32_t vlParity = 0;           // VL Render bumps the counter during the frame
			float cameraNear = 0, cameraFar = 0;  // the world camera, current at the end of frame
			std::array<float, 2> jitter{};        // CS's (PostChain::Jitter)
			float dofNear = 0, dofFar = 0;        // the depth of field's camera (+0x14C, +0x150)
			bool fullBlurAtLeast2 = false;        // the full-screen blur's camera test (Main::RenderWorld)
			// The end-of-frame entry: Upscaling's call-site hook turns TAA on just before it.
			bool taa = false;
		};

		/** @brief CS's post state, kept between frames. */
		struct PostState
		{
			std::int32_t lumParity = 0;  // the one of the pair written last
			bool adapted = false;        // that one holds a luminance
			bool resetPending = false;   // the adaptation reset
			bool operator==(const PostState&) const = default;
		};

		struct NativeStep
		{
			StepKey key;
			std::uint8_t group = 0;
			std::size_t effect = 0;
			NativeSteps::Rows rows;
			std::array<std::uint32_t, 3> groups{};
			std::shared_ptr<Frame::HistoryReset::Order> reset;  // when this frame starts TAA's history again
		};

		struct Runtime
		{
			ImageSpaceFrame frame;
			PostState state;
			// A menu scene's HDR effect writes the engine's targets, not CS's pair, so its parity must not move the world's.
			PostState menuState;
			std::uint32_t adaptResets = 0;  // the snapshot's count last applied
			// The snapshot's count last applied, and whether the render frame taaResetFrame applies one.
			std::uint32_t taaResets = 0, taaResetsApplied = 0;
			std::uint64_t taaResetFrame = UINT64_MAX;
			bool taaResetNow = false;
			::RenderGraph::Frame::HistoryReset taaHistory;       // TAAHistory0 and 1
			::RenderGraph::Frame::TemporalHistory waterHistory;  // the water blend's kWATER_1 or kWATER_2, by the frame's parity
			// StepBlurCamera's last camera.
			std::array<float, 3> blurRotation{}, blurPosition{};
			bool blurMoved = false;
			// The flag get hit last gave the blur it shares with the full-screen blur. Until then the engine's holds.
			std::optional<bool> hitBlurDynamic;
		};
		/** @brief The save screenshot's copy, numbered as the snapshot's count. Render owner, but the capture reads Completed on the game thread. */
		Frame::OneShot& SaveShot();

		Runtime& R();

		std::uintptr_t ManagerBase();

		template <class T>
		T& Field(std::uintptr_t a_object, std::uintptr_t a_offset)
		{
			return *reinterpret_cast<T*>(a_object + a_offset);
		}

		/** @brief Game thread, in the capture. What the game sets by Renderer::Begin. */
		void ReadGameA(GameInputs& a_in);

		/** @brief Game thread, in the capture. What the game sets by the post chain's entry. */
		void ReadGameB(GameInputs& a_in);

		/** @brief The adopted snapshot's block, null before the first. */
		const Block* NativeBlock();

		/** @brief At Renderer::Begin. Render owner. */
		void ReadA();

		/** @brief At RenderWorldPostProcess's entry. Render owner. */
		void ReadB();

		/** @brief After Upscaling's call-site hook has set the TAA state. */
		void ReadEndOfFrame();

		/** @brief Whether the frame has the game's inputs and the registered steps. Without them a_what is an error and draws nothing. */
		bool HasFrame(std::string_view a_what);

		/** @brief Zero rows for every id of a param effect. */
		NativeSteps::Rows RowsOf(std::size_t a_effect);

		/** @brief Zero rows: row r at register r. */
		NativeSteps::Rows ExplicitRows(std::uint32_t a_count);

		void SetId(NativeSteps::Rows& a_rows, std::uint32_t a_id, float a_x, float a_y = 0.0f, float a_z = 0.0f, float a_w = 0.0f);

		std::size_t EffectIndex(Effects::ImageSpaceEffectEnum a_effect);

		NativeStep Step(WorldScope a_scope, Effects::ImageSpaceEffectEnum a_effect, std::uint16_t a_variant, std::uint8_t a_group);

		/**
		* @brief The size of input a_slot, or the output, in the build the frame runs. Take the sizes in a step's constants only from here: the world
		* is drawn at the render size, and after the upscale the steps read the display-size image.
		*/
		Extent InputExtent(const StepKey& a_key, std::uint32_t a_slot);
		Extent OutputExtent(const StepKey& a_key);

		/**
		* @brief A pass of the engine's separable compute blur (AE 107209 to 107211) over the whole input. a_grid is the shader's GRIDSIZE_X or
		* GRIDSIZE_Y.
		*/
		void SetBlurCs(NativeStep& a_step, bool a_vertical, std::uint32_t a_grid);

		/** @brief The VL composite (AE 107213). */
		std::vector<NativeStep> CompositeSteps(const ImageSpaceFrame& a_f);

		/** @brief False when the build has no pass for the step yet. */
		bool Stage(const NativeStep& a_step);

		/**
		* @brief Sets the shadow state's targets as the engine leaves them: a_target as RT0 (none for -1), nothing else. The Scaleform port reads
		* them for a display the snapshot has no target for.
		*/
		void KeepTargets(std::int32_t a_target);

		/** @brief The world's HDR effect, in its own scope. */
		void RunHdr(std::int32_t a_output);

		/** @brief ImageSpace::MenuSceneHdr. */
		bool RunMenuHdr(std::int32_t a_source, std::int32_t a_final, const MenuOverride& a_override);

		/** @brief ImageSpace::LocalMapEffect (LocalMapRenderer::Render's RenderEffect(0x62), AE 16335). Row 0 is 1 / size, rows 1 to 3 the form. */
		bool RunLocalMap(const LocalMapForm& a_form);
	}

	namespace NativePost
	{
		/** @brief The end-of-frame effects (AE 105674). A slot CS has no steps for is an error, and the image goes past it. */
		void RunEndOfFrame(std::int32_t a_source, std::int32_t a_final);

		/**
		* @brief RenderPostProcess (SE 100430, AE 107148) in the engine's order: VL's apply and blur, the lens flares, the pre-tonemap composites,
		* the upscaler and the end-of-frame effects. Render owner.
		*/
		void RunNativeBody(std::uint32_t a_target);
		/** @brief Game thread (the snapshot capture). */
		LensFlareInputs ReadLensFlares();

		/**
		* @brief The gather (SE 100274, AE 106988): the visibility pass over the frame's flares, then each visible flare's sprites. Render owner,
		* inside the world post chain.
		*/
		void RunLensFlares();

		void InstallScreenshots();

		/**
		* @brief Game thread, in a snapshot's capture. Takes PrintScreen's request (MenuControls' screenshot handler +0x10) before Main::DrawFrame
		* does, the files asked for since the last capture, and the save screenshot handshake.
		*/
		void CaptureScreenshots(Block& a_block);

		/** @brief Render owner, at each Begin. The snapshot's new files go to the Screenshot feature. */
		void RenderScreenshots();
		/** @brief The engine globals the reflections, RenderSSAO and the water blend read, resolved once at Install. The comments give the AE ids. */
		struct WorldGlobals
		{
			const bool* ssrBlur = nullptr;             // 415059: the reflections are blurred (kSSR), else the composite reads kSSR_RAW
			const bool* ssrDownsample = nullptr;       // 391448: the ray march reads a downsampled normals mask
			const std::int32_t* ssrDivider = nullptr;  // 391287: the mask's divider; 4 downsamples with the compute shader
			std::array<const float*, 3> ssrRay{};      // 391433, 391436, 391442: the ray march's thickness, radius and alpha weight
			// RenderSSAO's settings: 415060 to 415066 (the raw AO's power, its z row, radius, two more rows, the contrast, camera Z's w).
			const float* saoPower = nullptr;
			const float* saoBias = nullptr;
			const float* saoRadius = nullptr;
			const float* saoRow3x = nullptr;
			const float* saoRow3z = nullptr;
			const float* saoContrast = nullptr;
			const float* saoCameraZw = nullptr;
			const bool* saoHalf = nullptr;             // 415067: the raw AO and its blur at half size
			const bool* saoContrastOn = nullptr;       // 415069
			const bool* saoFog = nullptr;              // 415070: ToggleFog; the composite fogs with the portal graph's fog
			const std::uint32_t* saoLevels = nullptr;  // 415050
			const bool* saoTemporal = nullptr;         // 391450
			// The snow sparkles (391479 to 391524) and two reflection settings of the composite's last row (391424, 391445).
			const bool* sparkleToggle = nullptr;                  // 391479
			const bool* sparkleOnly = nullptr;                    // 391482
			std::array<const float*, 6> sparkle{};                // 391485, 391488, 391491, 391494, 391497, 391500
			const bool* sparkleNoAo = nullptr;                    // 391503
			const float* sparkleMaxDistance = nullptr;            // 391506
			const bool* sparkleNoise = nullptr;                   // 391509 bUsePrecomputedNoise
			const float* sparkleShadow = nullptr;                 // 391512
			const std::int32_t* sparkleColourMode = nullptr;      // 391515
			std::array<const float*, 3> sparkleColour{};          // 391518, 391521, 391524
			const float* ssrCompositeA = nullptr;                 // 391424
			const float* ssrCompositeB = nullptr;                 // 391445
			const std::int32_t* portalIndex = nullptr;            // 390982
			std::uintptr_t (*portalFog)(std::int32_t) = nullptr;  // 105637: the portal graph's fog property, or null
			// BSShaderManager::State (390951). Its first word is shadowSceneNode[0], whose sunShadowDirLight (+0x210) and sunLight (+0x200)
			// the rows read. CommonLib's State::GetSingleton() returns the same object.
			const std::uintptr_t* shaderState = nullptr;
		};

		WorldGlobals& WG();

		void ResolveWorldGlobals();

		/** @brief Game thread, in the capture. */
		WorldSettings ReadWorldSettings();

		/**
		* @brief Game thread, in the capture. A world snapshot also takes Sky::Update's adaptation reset, and any snapshot TAA's reset, which the
		* engine's effects cleared.
		*/
		void CaptureBlock(Snapshot::Builder& a_builder);

		/**
		* @brief Before the first game update, when only the inputs of point A exist: the main menu's loading screen draws its scene through the HDR
		* effect. Any thread that renders.
		*/
		void CaptureFirstFrames(Snapshot::Builder& a_builder);

		bool TaaResetDue();

		/** @brief As the engine copies an int into its float rows. */
		void SetBits(NativeSteps::Rows& a_rows, std::uint32_t a_row, std::uint32_t a_column, std::uint32_t a_bits);

		/**
		* @brief The copy of kMAIN into kSNOW_SWAP (ISCopySubRegionCS, AE 107219 / 107221 / 107217). Its rows are the region and the destination as
		* integers, with one group per 8x8 pixels.
		*/
		NativeStep SnowCopyStep();

		/** @brief Without the world's steps a_what is an error and draws nothing. */
		bool HasWorld(std::string_view a_what);

		void StageScope(const std::vector<NativeStep>& a_steps);

		void RunReflections();

		/** @brief RenderSSAO's first call, or with a_composite its second. */
		void RunSsao(bool a_composite);

		/** @brief The clear request, then the blend. Nothing when the blend is off. */
		void RunWaterBlend();
	}

	namespace NativeStart
	{
		void Stage(const Native::WaterEffects::Work& a_work, Native::WaterEffects::Simulation& a_simulation);
	}
}
