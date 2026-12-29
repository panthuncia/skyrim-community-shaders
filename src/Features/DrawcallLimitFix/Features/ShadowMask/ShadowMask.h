#pragma once

#include "RenderGraph/BufferRef.h"

// The shadow masks: each shadow-casting light is one BSUtilityShader screen quad into kSHADOW_MASK, the world's at Main::RenderShadowMasks
// (AE 107141, SE 100423) and a menu scene's at its render (AE 52728, SE 51856). ShadowMaskNative.cpp computes the draws from the shadow
// lights, and an ORG pass at the EngineDraws anchor draws them in engine order with CS's Utility.hlsl (ShadowMaskDraws.cpp).

#include "Features/DrawcallLimitFix/Features/Shadows/Native/LightSet.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"
#include "SceneRenderer/EngineAccess/EngineAccess.h"
#include "SceneRenderer/EngineAccess/Family/EngineDrawFamily.h"
#include "SceneRenderer/EngineAccess/Family/EngineDrawProgram.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace DCLF::Features::ShadowMask
{
	enum class View : std::uint8_t
	{
		World,  // the world's, after the depth pass: the sun's cascades and the world's shadow-casting lights
		Menu,   // a menu scene's (UI3DSceneManager::Render): the menu lights of the model's light scheme
		Count
	};

	/** @brief RE::RENDER_TARGET::kSHADOW_MASK. */
	inline constexpr std::uint32_t kShadowMaskTarget = 18;

	inline constexpr std::uint32_t kSlots = 8;

	using Kind = GpuTextures::ViewKind;

	/** @brief The shadow maps (t3, t4, t6) are arrays. */
	constexpr Kind SlotKind(std::uint32_t a_slot)
	{
		return a_slot == 3 || a_slot == 4 || a_slot == 6 ? Kind::Texture2DArray : Kind::Texture2D;
	}

	/** @brief The rows of PS b0 (PerTechnique) and PS b2 (PerGeometry), at Utility.hlsl's packoffsets. */
	inline constexpr std::uint32_t kTechniqueRows = 5;
	inline constexpr std::uint32_t kGeometryRows = 28;

	/** @brief UtilityOrgShadowMaskDraw in Utility.hlsl, 640 bytes. A constant buffer view starts at a multiple of 256. */
	struct alignas(256) DrawConstants
	{
		float psTechnique[kTechniqueRows][4];
		float psGeometry[kGeometryRows][4];
		float alphaTestRef;
		std::uint32_t vertexStride;
		std::uint32_t firstIndex;
		std::uint32_t padding;
		std::uint32_t textures[kSlots];
		std::uint32_t samplers[kSlots];
		RenderGraph::BufferRef vertexRef;
		RenderGraph::BufferRef indexRef;
		std::uint32_t vertexLayout[2];
		std::uint32_t padding2[2];
	};
	static_assert(offsetof(DrawConstants, padding2) == 632 && sizeof(DrawConstants) == 768, "UtilityOrgShadowMaskDraw's layout");

	struct Draw
	{
		Family::ProgramKey key;
		std::shared_ptr<const void> program;  // the RasterProgram (ShadowMaskDraws.cpp)
		std::uint32_t indexCount = 0;
		Family::Viewport viewport;
		DrawConstants constants{};
	};

	struct Shape
	{
		View view = View::World;
		bool operator==(const Shape&) const = default;
	};

	struct Run
	{
		View view = View::World;
		std::vector<Draw> draws;
		Family::Owners owners;  // the textures' imports and the buffers' leases
	};

	using PassResult = Family::PassResult;

	namespace Native
	{
		using Light = Shadows::Native::ShadowLight;

		/**
		 * @brief Computes a view's draws from a_lights, its caster array in the engine's order. False, with a_why, when a light cannot be
		 * computed. a_menuEye is the menu camera's eye, for a menu scene. Render thread.
		 */
		bool Build(View a_view, Run& a_run, std::span<const Light> a_lights, const Shadows::Native::MaskSettings& a_settings, const Shadows::Native::SunSplits& a_sun,
			std::string& a_why, const RE::NiPoint3* a_menuEye = nullptr);

		/** @brief AE 109050: the vertex descriptor of a raw Utility technique (the technique less 0x2B). Only a mask technique depends on a_sceneShadows. */
		std::uint32_t VertexDescriptorOf(std::uint32_t a_raw, bool a_sceneShadows = false);

		/** @brief The menu scenes' shadow scene node, or null. On the thread that runs the game. */
		const RE::ShadowSceneNode* MenuSceneNode();

		/** @brief The world's sun light, read now. On the thread that runs the game. */
		Shadows::Native::SunSplits ReadSun();

		/** @brief The world's sun cascade map, or null. */
		ID3D11ShaderResourceView* SunMap(std::span<const Light> a_lights);
	}

	/** @brief Clears kSHADOW_MASK to a_clear and draws the world's masks (SE 100423, AE 107141) from the light set. Render owner. */
	void DrawWorldMasks(const float a_clear[4]);

	/** @brief Clears kSHADOW_MASK and draws a menu scene's masks (SE 51856, AE 52728) with the menu camera's eye. Fatal when they cannot be built. Render owner. */
	void DrawMenuMasks(const RE::NiPoint3& a_eye);

	const char* NameOf(View a_view);

	Api::Feature Feature();

	void InstallHooks();
	void PreflightHooks();

	namespace ShadowMaskDraws
	{
		/** @brief Makes both views' clients and queues their programs. Main thread, at CS's setup. */
		void Setup();
		/** @brief Whether a_view's batch is taken now; a tap error when not. Its client follows kSHADOW_MASK to a new slot after a format change. */
		bool CanTake(View a_view);
		/** @brief The heap index of a published id a bound slot exports. */
		Family::InputResult ReadPublished(View a_view, std::string_view a_id, std::uint32_t& a_index);
		/** @brief The published main depth's stencil view index. When false, a_why says why. */
		bool ReadMainStencil(View a_view, std::uint32_t& a_index, std::string& a_why);
		/** @brief The program for a key, or null when it cannot be built. */
		std::shared_ptr<const void> Program(const Family::ProgramKey& a_key, bool* a_building = nullptr);
		/** @brief Changes when a program Program returned may be replaced (Family::EngineDrawPrograms::Epoch), so a kept one is dropped. */
		std::uint64_t ProgramEpoch();
		/** @brief Keeps a batch's imports and leases alive when it runs nothing, so the next batches find them. */
		void Keep(Family::Owners&& a_owners);
		/** @brief Runs a_run's view at the anchor. False means its draws were not drawn, and that is logged. */
		bool Submit(std::shared_ptr<Run> a_run);
		std::string Status();
	}
}
