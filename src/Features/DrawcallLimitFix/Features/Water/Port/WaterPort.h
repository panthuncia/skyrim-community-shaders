#pragma once

// BSWaterShader's SetupTechnique, SetupMaterial and SetupGeometry (SE 100601-100605, AE 107362-107365) as pure functions, with the changes
// CS's features make. The outputs are split by scope into material, object, frame and object-by-frame rows, which DCLF's water rows and
// the batches' computed draws (WaterNative.cpp) both use. Only the game thread's captures read the engine.

#include "Features/DrawcallLimitFix/Features/Water/Port/WaterPasses.h"
#include "Features/DrawcallLimitFix/Features/Water/Water.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/EngineAccess/EngineAccess.h"
#include "Snapshot/FrameSnapshot.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace DCLF::Features::Water::Port
{
	// The comments give what each holds.
	namespace Address
	{
		inline constexpr Engine::Offset kViewProjJittered{ { 391664 }, { 513713 } };    // bool: WorldViewProj uses the jittered view-projection
		inline constexpr Engine::Offset kSunDir{ { 415113 }, { 528168 } };              // float[4]
		inline constexpr Engine::Offset kSunColor{ { 415117 }, { 528172 } };            // float[4]
		inline constexpr Engine::Offset kWaterLighting{ { 414848 }, { 527901 } };       // float[4]: multiplies the water colours
		inline constexpr Engine::Offset kDefaultFogColor{ { 410515 }, { 523935 } };     // float[3]: the fog colours without a fog property
		inline constexpr Engine::Offset kSsrIntensity{ { 391666 }, { 513715 } };        // float: SSRParams.x while SSR is on
		inline constexpr Engine::Offset kSsrBlur{ { 391669 }, { 513717 } };             // float: SSRParams.y
		inline constexpr Engine::Offset kSsrPerturbation{ { 391672 }, { 513719 } };     // float: SSRParams2.x
		inline constexpr Engine::Offset kFlowmapSource{ { 414616 }, { 527694 } };       // NiPointer<NiSourceTexture>: SetupGeometry binds its view at t8
		inline constexpr Engine::Offset kWhiteTexture{ { 411503 }, { 525021 } };        // NiSourceTexture*: a normal map slot without a texture
		inline constexpr Engine::Offset kFlowmapSize{ { 414596 }, { 527644 } };         // std::int32_t (Unified Water's gFlowMapSize)
		inline constexpr Engine::Offset kMeshFlowCellOffset{ { 415109 }, { 528164 } };  // float[2] (Unified Water's gDisplacementMeshFlowCellOffset)
		inline constexpr Engine::Offset kDisplacementOffset{ { 415129 }, { 528184 } };  // float[4] (Unified Water's gDisplacementCellTexCoordOffset)
		inline constexpr Engine::Offset kCameraUnderwater{ { 415111 }, { 528166 } };    // bool: TESWaterSystem::SetUnderwaterVariables writes it
		inline constexpr Engine::Offset kWaterEnabled{ { 391120 }, { 513342 } };        // bool: TESWaterSystem::Enable writes it
		inline constexpr Engine::Offset kLocalMapPasses{ { 414746 }, { 527793 } };      // bool: GetRenderPasses takes the local map's path
		inline constexpr Engine::Offset kWaterLOD{ { 402322 }, { 516171 } };            // NiNode*: BGSTerrainManager's "WaterLOD" node
		inline constexpr Engine::Offset kReflectionTimer{ { 390953 }, { 513213 } };     // float: SetupMaterial's ReflectionColor.w
	}

	// The engine's variable indices in the bound shader's constant table (VS at +0x50 + i, PS at +0x40 + i).
	enum class VsVariable : std::uint8_t
	{
		WorldViewProj,
		World,
		PreviousWorld,
		QPosAdjust,
		ObjectUV,
		NormalsScroll0,
		NormalsScroll1,
		NormalsScale,
		VSFogParam,
		VSFogNearColor,
		VSFogFarColor,
		CellTexCoordOffset,
		Count
	};

	enum class PsVariable : std::uint8_t
	{
		TextureProj,
		ShallowColor,
		DeepColor,
		ReflectionColor,
		FresnelRI,
		BlendRadius,
		PosAdjust,
		ReflectPlane,
		CameraDataWater,
		ProjData,
		VarAmounts,
		FogParam,
		FogNearColor,
		FogFarColor,
		SunDir,
		SunColor,
		NumLights,  // not in Water.hlsl: its placement is row 0, so the engine's write lands on PS b2's first float
		LightPos,
		LightColor,
		WaterParams,
		DepthControl,
		SSRParams,
		SSRParams2,
		NormalsAmplitude,
		VPOSOffset,
		Count
	};

	/** @brief Where a variable sits in Water.hlsl's packoffsets. */
	struct Placement
	{
		std::uint8_t group = 0;
		std::uint8_t row = 0;
		std::uint8_t rows = 0;
		bool present = true;  // false: the shader has no such variable
	};
	Placement PlacementOf(VsVariable a_variable);
	Placement PlacementOf(PsVariable a_variable);
	std::string_view VsName(VsVariable a_variable);
	std::string_view PsName(PsVariable a_variable);

	/**
	 * @brief One float4 row as the engine writes it, with a bit per written component for merging rows that share a register (Assemble). A
	 * draw reads an unwritten component as zero.
	 */
	struct Row
	{
		std::array<float, 4> v{};
		std::uint8_t written = 0;

		std::array<float, 4> OrZero() const
		{
			std::array<float, 4> out{};
			for (std::size_t c = 0; c < out.size(); ++c)
				out[c] = ((written >> c) & 1u) ? v[c] : 0.0f;
			return out;
		}
	};

	/** @brief SetupTechnique's switch: the raw descriptor of a pass id. */
	std::uint32_t RawDescriptor(std::uint32_t a_passEnum);
	/** @brief The per-frame state the setup functions read (CaptureFrame, CaptureGameFrame). */
	struct FrameInputs
	{
		std::uint32_t frame = 0;
		// RendererShadowState
		std::array<float, 3> posAdjust{};
		std::array<float, 3> previousPosAdjust{};
		std::array<float, 16> viewProj{};  // the jittered view-projection or the unjittered one, as viewProjJittered picks
		bool viewProjJittered = false;     // Address::kViewProjJittered
		float proj00 = 0.0f, proj11 = 0.0f;
		// BSShaderManager::State
		float invFrameBufferRange = 0.0f;  // +0x9C: PosAdjust.w, and 1 / it is WaterParams.w
		float timer = 0.0f;                // Address::kReflectionTimer: ReflectionColor.w
		bool interior = false;             // +0x44: the Interior descriptor bit
		// The camera's planes (NiCamera +0x160 / +0x164)
		float cameraNear = 0.0f, cameraFar = 0.0f;
		std::array<float, 4> sunDir{}, sunColor{};
		std::uint32_t renderWidth = 0, renderHeight = 0;
		// Screen-space reflections: ImageSpaceManager +0x1C0's effect, its +0x10 enabled byte, and the INI values
		bool ssrEnabled = false;
		float ssrIntensity = 0.0f, ssrBlur = 0.0f, ssrPerturbation = 0.0f;
		std::array<float, 4> waterLighting{};
		// The scene graph's fog: ShadowSceneNode[State.sceneGraph]->fogProperty
		bool hasFog = false;
		std::array<float, 3> fogNearColor{}, fogFarColor{};  // the default colour without a fog property
		float fogNear = 0.0f, fogFar = 0.0f, fogPower = 0.0f, fogClamp = 0.0f;
		// As the engine holds them. Unified Water rewrites the first two per draw (unifiedWater below).
		std::int32_t flowmapSize = 0;
		std::array<float, 2> meshFlowCellOffset{};
		std::array<float, 4> displacementOffset{};
		// BGSTerrainManager's "WaterLOD" node, above vanilla LOD water and Unified Water's tiles.
		const RE::NiAVObject* waterLodRoot = nullptr;
		// For ReflectPlane.w.
		std::array<float, 3> eyePosition{};
		bool cameraUnderwater = false;
		bool waterEnabled = false;
		bool localMapPasses = false;
		bool rawWater = false;
		bool linearLighting = false;  // Linear Lighting converts the colours
		struct Flowmap
		{
			bool active = false;  // Unified Water rewrites the draw's flowmap values (UnifiedWater::GetFlowRewrite)
			std::int32_t width = 0, height = 0, offsetX = 0, offsetY = 0;
			bool operator==(const Flowmap&) const = default;
		} unifiedWater;
		bool cubemapFixInterior = false;  // the cubemap fix's interior test: TES's interior cell or the player's cell
		bool mapMenuOpen = false;         // the cubemap fix leaves the map menu alone
		bool operator==(const FrameInputs&) const = default;
	};

	/** @brief The game's part of FrameInputs, taken once per update after the water update. */
	struct GameBlock
	{
		static constexpr Snapshot::BlockId kId = Snapshot::BlockId::WaterPort;
		FrameInputs inputs;
		// Held while a render reads their views.
		Snapshot::EngineRef white, flowMap;
		ID3D11ShaderResourceView* whiteView = nullptr;
		ID3D11ShaderResourceView* flowMapView = nullptr;  // t8 of a Flowmap draw. Unified Water makes it its world flow map.
		bool operator==(const GameBlock&) const = default;
	};

	void CaptureGame(Snapshot::Builder& a_builder);

	/** @brief Render thread. Without a snapshot the water system is off in it, so no water is drawn. */
	FrameInputs CaptureFrame();

	/** @brief Game thread: for the material rows. The camera and target size stay zero, since the render side owns them. */
	FrameInputs CaptureGameFrame();

	struct TechniqueRows
	{
		Row qPosAdjust;                                           // VS b0 c0
		Row vposOffset, posAdjust, cameraData, sunDir, sunColor;  // PS b0 c0-c4. VPOSOffset only with the Depth bit
	};
	TechniqueRows EvaluateTechnique(std::uint32_t a_descriptor, const FrameInputs& a_frame);

	/** @brief What SetupMaterial reads of BSWaterShaderMaterial. */
	inline constexpr std::size_t kMaterialBytes = 0x180;
	using MaterialBytes = std::span<const std::byte, kMaterialBytes>;
	MaterialBytes BytesOf(const RE::BSWaterShaderMaterial& a_material);

	/** @brief SetupMaterial's rows with Linear Lighting's colour rewrite. Fog, water lighting, the timer and SSR come from the frame. */
	struct MaterialRow
	{
		std::array<Row, 6> vs;   // VSFogParam, VSFogNearColor, VSFogFarColor, NormalsScroll0, NormalsScroll1, NormalsScale
		std::array<Row, 14> ps;  // Water.hlsl's PS b1 rows c0-c13
	};
	MaterialRow EvaluateMaterial(MaterialBytes a_material, const FrameInputs& a_frame);

	/** @brief What SetupGeometry reads of a shape. Fixed until an engine write. */
	struct ObjectInputs
	{
		std::uint32_t waterFlags = 0;                             // BSWaterShaderProperty +0x88
		std::uint32_t stencilBit = 0;                             // +0x8C: the water type's stencil bit (2..0x80)
		std::int32_t cellX = 0, cellY = 0, flowX = 0, flowY = 0;  // +0x90..+0x9C as the property holds them
		std::array<float, 4> plane{};                             // +0xA0: normal and constant
		RE::NiTransform world;
		float localScale = 1.0f;
		std::uint32_t vertexDescLow = 0;  // the geometry's VertexDesc low word (+0x148)
	};
	ObjectInputs CaptureObject(const RE::BSWaterShaderProperty& a_property, const RE::BSGeometry& a_geometry);

	/** @brief ObjectUV and CellTexCoordOffset (VS b2 c12, c13), after Unified Water's rewrite. */
	struct ObjectRow
	{
		Row objectUV;
		Row cellTexCoordOffset;             // written only with the Flowmap bit; the displacement mesh's (Wading) is the frame's
		std::int32_t flowX = 0, flowY = 0;  // what the property holds after Unified Water's hook
		std::int32_t cellX = 0, cellY = 0;
	};
	ObjectRow EvaluateObject(const ObjectInputs& a_object, std::uint32_t a_descriptor, const FrameInputs& a_frame);

	/**
	 * @brief CS's extra descriptor for a water draw, with WaterFlowmapAtlas set exactly when Unified Water rewrites its flowmap values. The
	 * bit in CS's own state is the last engine water draw's.
	 */
	std::uint32_t ExtraShaderDescriptor(std::uint32_t a_engine, const FrameInputs& a_frame);

	/** @brief SetupGeometry's object-by-frame rows. */
	struct GeometryRows
	{
		std::array<Row, 4> world, previousWorld, worldViewProj;
		std::array<Row, 4> textureProj;  // includes the object's world
		Row reflectPlane;                // xyz the property's plane, w its distance to the eye
		Row projData;                    // a frame value: the projection's [0][0] and [1][1]
	};
	GeometryRows EvaluateGeometry(const ObjectInputs& a_object, const FrameInputs& a_frame);

	/** @brief The six groups (Water.h, kGroupRows). Written in the engine's order, so a write to a variable the shader lacks lands where the engine's does. */
	struct Constants
	{
		std::array<Row, kGroupRows[0]> vsTechnique;
		std::array<Row, kGroupRows[1]> vsMaterial;
		std::array<Row, kGroupRows[2]> vsGeometry;
		std::array<Row, kGroupRows[3]> psTechnique;
		std::array<Row, kGroupRows[4]> psMaterial;
		std::array<Row, kGroupRows[5]> psGeometry;
	};
	Constants Assemble(const TechniqueRows& a_technique, const MaterialRow& a_material, const ObjectRow& a_object, const GeometryRows& a_geometry);

	RenderPasses DeriveRenderPasses(const ObjectInputs& a_object, std::uint32_t a_renderMode, const FrameInputs& a_frame);
}
