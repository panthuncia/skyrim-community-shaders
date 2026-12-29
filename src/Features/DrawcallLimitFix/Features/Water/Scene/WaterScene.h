#pragma once

// Water as DCLF scene objects: tracked under the water roots, classified by the water port and counted by a census. Plain water is
// claimed, and the rest is the water batches' (WaterBatches.cpp). This folder registers it all with Core.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"

#include <array>
#include <cstdint>

namespace SceneRenderer
{
	enum class Ineligible : std::uint8_t;
	namespace SceneCapture
	{
		struct PropertyRecord;
		struct LeafView;
	}
}

namespace DCLF::Features::Water::WaterScene
{
	/** @brief The water port's material kind. Effects registers kind 1 before it, and RegisterPort checks this. */
	inline constexpr std::uint8_t kMaterialKindWater = 2;

	/** @brief t58: a WaterMaterialRow per water material, named by the shading row's WaterMaterial. */
	inline constexpr std::uint32_t kMaterialPoolRegister = 58;
	/** @brief t59: one WaterFrameRow. */
	inline constexpr std::uint32_t kFrameRowRegister = 59;
	/**
	 * @brief The object record word with a water object's row. The next word has the row's tag. Both are DCLFTreeParams.xy, which only a tree's
	 * shading block fills.
	 */
	inline constexpr std::uint32_t kWaterRecordWord = 4;

	/** @brief Every plain surface's stencil reference. */
	inline constexpr std::uint8_t kSurfaceStencilRef = 1;

	// PropertyRecord::feature holds the water flags, and PropertyRecord::projected the plane and the cell and flow offsets.
	inline constexpr std::uint32_t kFeatureFlagsMask = 0x00FFFFFFu;  // BSWaterShaderProperty +0x88, kUnderwater (bit 5) cleared
	inline constexpr std::uint32_t kFeatureCaptured = 1u << 31;      // set by every water capture
	// SetupMaterial takes the global cube when there is no static cube, or when the material's +0x17D byte picks it.
	inline constexpr std::uint32_t kFeatureGlobalCube = 1u << 27;
	inline constexpr std::uint32_t kRowGlobalCube = 1u << 31;
	/** @brief kUnderwater: GetRenderPasses copies the camera's state into it, so the record never keeps it. */
	inline constexpr std::uint32_t kWaterFlagUnderwater = 0x20;
	inline constexpr std::size_t kValuePlane = 0;    // 4 floats: the property's plane (+0xA0), normal and constant
	inline constexpr std::size_t kValueOffsets = 4;  // 4 ints as float bits: cellX, cellY, flowX, flowY (+0x90..+0x9C)

	// BSWaterShaderMaterial's textures, and the slots SetupMaterial (SE 100604) binds them to.
	inline constexpr std::uint16_t kMaterialStaticReflection = 0x38;  // t3, unless the material's +0x17D byte picks the global cube
	inline constexpr std::uint16_t kMaterialNormal1 = 0x40;           // t4
	inline constexpr std::uint16_t kMaterialNormal2 = 0x48;           // t5
	inline constexpr std::uint16_t kMaterialNormal3 = 0x50;           // t6
	inline constexpr std::uint16_t kMaterialFlowNormals = 0x58;       // t9, with the Flowmap bit
	inline constexpr std::uint16_t kMaterialTextureFields[] = { kMaterialStaticReflection, kMaterialNormal1, kMaterialNormal2, kMaterialNormal3, kMaterialFlowNormals };

	/** @brief What SetupGeometry reads of the property. The shader applies the frame's flowmap values and Unified Water's rewrite. */
	struct WaterObjectRow
	{
		std::int32_t cellX = 0, cellY = 0, flowX = 0, flowY = 0;  // as the property holds them
		std::array<float, 4> plane{};
		std::uint32_t waterFlags = 0;         // +0x88 without kUnderwater
		std::uint32_t surfaceDescriptor = 0;  // the surface pass's raw descriptor as classified (Port::kNeutralPassFrame)
		std::uint32_t generation = 0;         // the row's listing, also its tag in the record
		std::uint32_t padding = 0;
	};
	static_assert(sizeof(WaterObjectRow) == 48);

	/**
	 * @brief Port::MaterialRow's values, unwritten components zero, and the normal scroll's rate. The draw adds the rate times the frame row's
	 * Presentation.x, so the scroll is taken at the render's game time.
	 */
	struct WaterMaterialRow
	{
		std::array<std::array<float, 4>, 6> vs{};          // VS b1 c0-c5
		std::array<std::array<float, 4>, 14> ps{};         // PS b1 c0-c13
		std::array<std::array<float, 4>, 2> scrollRate{};  // NormalsScroll0 and 1's change a game second over the last capture
	};
	static_assert(sizeof(WaterMaterialRow) == 352);

	/** @brief Water.hlsl's kDCLFWaterFrame* places. */
	enum class FrameRowEntry : std::uint32_t
	{
		QPosAdjust,        // VS b0 c0 (Port::TechniqueRows)
		VposOffset,        // PS b0 c0, as with the Depth bit
		PosAdjust,         // PS b0 c1
		CameraData,        // PS b0 c2
		SunDir,            // PS b0 c3
		SunColor,          // PS b0 c4
		Eye,               // the main accumulator's eye position, w the reflection timer at the render's game time
		Flowmap,           // the flowmap size and the mesh flow cell offset as the engine holds them, w Unified Water's rewrite on
		UnifiedWaterFlow,  // Unified Water's flowmap width, height and offsets
		Flags,             // 1 or 0: camera under water, interior, kRAW_WATER target, Linear Lighting
		Presentation,      // x the game seconds from the ticket to the render's presentation time (0 or less); yzw 0
		Count
	};
	inline constexpr std::uint32_t kFrameRows = static_cast<std::uint32_t>(FrameRowEntry::Count);

	struct WaterFrameRow
	{
		std::array<std::array<float, 4>, kFrameRows> rows{};
	};
	static_assert(sizeof(WaterFrameRow) == kFrameRows * 16);

	/** @brief Install time, main thread. Registers everything in this folder. */
	void Install(Api::InstallContext& a_context);

	/** @brief Must follow the object class's registration. */
	void RegisterPort(Api::InstallContext& a_context);
	void RegisterCensus(Api::InstallContext& a_context);
	void RegisterRows(Api::InstallContext& a_context);

	/** @brief Written on the game thread, read by the census on the scene lane. */
	struct Roots
	{
		const void* waterLod = nullptr;     // TES::objLODWaterRoot, "WaterLOD"
		const void* waterSystem = nullptr;  // TESWaterSystem::waterRoot
	};
	Roots ListedRoots();

	/** @brief What the port's derive decided for one shape. */
	struct Classification
	{
		enum Attribute : std::uint32_t
		{
			kLodBit = 1u << 0,        // the property's LOD bit (vanilla LOD water, technique 9)
			kWading = 1u << 1,        // water flag bit 0: the Wading descriptor bit
			kHint13 = 1u << 2,        // the surface pass's accumulation hint is 13
			kVertexColors = 1u << 3,  // the stencil pass is 6E or 70
			kFlowmap = 1u << 4,
			kSkinned = 1u << 5,
		};
		enum class Refusal : std::uint8_t
		{
			None,             // plain water, which DCLF claims
			Wading,           // wading or hint 13, which the scene path does not draw
			NoLightLimitFix,  // light passes without Light Limit Fix
			Skinned,
			NotCaptured,  // the property record has no water capture
			Count
		};
		std::uint32_t attributes = 0;
		Refusal refusal = Refusal::None;
		std::uint32_t waterFlags = 0;
		std::uint32_t surfaceDescriptor = 0;
		std::uint32_t stencilPass = 0;
		std::uint8_t surfaceHint = 0;
	};
	/** @brief Pure. Needs a property record with the water capture. */
	Classification ClassifyLeaf(const SceneCapture::PropertyRecord& a_property, const SceneCapture::LeafView& a_leaf);
	/** @brief The water shapes Core tracks, as of the last walk. Fills a_out only when they changed since a_version, which it updates. */
	void TrackedShapes(std::vector<const void*>& a_out, std::uint64_t& a_version);
	/** @brief Any thread. Queues a_classification for the census. */
	void NoteClassified(const void* a_geometry, const Classification& a_classification);
	/** @brief Render thread. */
	struct PoolSizes
	{
		std::uint32_t materialRows = 0, materialMembers = 0;
		bool cameraUnderwater = false;
	};
	PoolSizes CurrentPoolSizes();
}
