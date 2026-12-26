// Compile-time checks of the constants the features' code shares with the shaders and Core, where the install can't see the other side.
// Clashes between features (registers, frame constant rows, object and property bits, view phases and bits, engine roots) end the game at the
// install, which names both (SceneRenderer/Extensions/Registry.cpp).

// ViewEpoch.h first, because volk must precede every Vulkan header.
#include "Features/DrawcallLimitFix/Features/Decals/Decals.h"
#include "Features/DrawcallLimitFix/Features/FirstPerson/FirstPerson.h"
#include "Features/DrawcallLimitFix/Features/Reflection/Reflection.h"
#include "Features/DrawcallLimitFix/Features/TreeWind/TreeWind.h"
#include "Features/DrawcallLimitFix/Features/TreeWind/TreeWindScene.h"
#include "Features/DrawcallLimitFix/Features/Water/Scene/WaterScene.h"
#include "Features/DrawcallLimitFix/Integrations/AdvancedSkin/AdvancedSkin.h"
#include "Features/DrawcallLimitFix/Integrations/ExtendedMaterials/ExtendedMaterials.h"
#include "Features/DrawcallLimitFix/Integrations/LightLimitFix/LightLimitFix.h"
#include "Features/DrawcallLimitFix/Integrations/SubsurfaceScattering/SubsurfaceScattering.h"
#include "Features/DrawcallLimitFix/Integrations/TerrainBlending/TerrainBlending.h"
#include "Features/DrawcallLimitFix/Integrations/TerrainHelper/TerrainHelper.h"
#include "Features/DrawcallLimitFix/Integrations/TerrainVariation/TerrainVariation.h"
#include "Features/DrawcallLimitFix/Integrations/TruePBR/TruePBRIntegration.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Extensions/DeferredRanges.h"
#include "SceneRenderer/Render/Epochs/ViewEpoch.h"
#include "SceneRenderer/Render/Resources/GpuLayouts.h"
#include "SceneRenderer/Scene/Model/Records.h"
#include "SceneRenderer/Scene/Model/SceneSet.h"
#include "SceneRenderer/Shading/ConstantEvaluator.h"
#include "SceneRenderer/Shading/LightingConstants.h"

#include <cstddef>
#include <cstdint>
#include <span>

namespace DCLF::Features
{
	namespace
	{
		// DCLFMaterialTextureIndex (DCLFObjects.hlsli) reads t80 and up as slots 0 on. Core gives the contributors' registers their slots in
		// ascending order, so together they must be t80 on without a gap.
		constexpr bool FeatureTextureSlotsDecoded()
		{
			std::uint32_t next = 80;
			for (const auto registers : { std::span<const std::uint32_t>(Integrations::TruePBR::kTextureRegisters), std::span<const std::uint32_t>(Integrations::TerrainHelper::kTextureRegisters) })
				for (const std::uint32_t r : registers)
					if (r != next++)
						return false;
			return true;
		}
	}

	static_assert(FeatureTextureSlotsDecoded(), "the feature texture registers, ascending, are not DCLFMaterialTextureIndex's slots (t80 on)");
	// The install doesn't compare object flags across the kinds of features that own them. Every bit left to the features has one owner,
	// so the sum is the mask.
	static_assert(Integrations::SubsurfaceScattering::kObjectBeastRace + TreeWind::kObjectTreeAnim + kObjectFadeTest + kObjectHeightTest == kFeatureObjectFlags,
		"a feature's object flag is Core's (outside kFeatureObjectFlags) or another feature's, or kFeatureObjectFlags holds a bit no feature declares");
	// The root test's bits (27, 28), which DCLFObjects.hlsli and BuildDrawsCS mirror.
	static_assert(kObjectFadeTest == 1u << 27 && kObjectHeightTest == 1u << 28, "the root test's object flags are not the shaders' bits 27 and 28");
	// DCLFRecordFlags bit 0, which Lighting.hlsl reads as IsBeastRace.
	static_assert(Integrations::SubsurfaceScattering::kRecordBeastRace == 1u << 0, "Subsurface Scattering's record bit is not Lighting.hlsl's DCLFRecordFlags bit 0");
	// DCLFRecordFlags bit 3, which Lighting.hlsl reads as Terrain Variation's mesh flag. A refraction draw's record has its falloff there.
	static_assert(Integrations::TerrainVariation::kRecordMeshVariation == 1u << 3 && Integrations::TerrainVariation::kRecordMeshVariation == kRecordRefractionFalloff,
		"Terrain Variation's record bit is not Lighting.hlsl's DCLFRecordFlags bit 3, which only a refraction draw's record shares");
	// DCLFRecordFlags bit 4, which Lighting.hlsl reads as the opt-out of the fade into the ground.
	static_assert(Integrations::ExtendedMaterials::kRecordNoGroundBlend == 1u << 4 && Integrations::ExtendedMaterials::kRecordNoGroundBlend == kRecordRefractionClamp,
		"Extended Materials' record bit is not Lighting.hlsl's DCLFRecordFlags bit 4, which only a refraction draw's record shares");
	static_assert(Integrations::AdvancedSkin::kSkinPerGeometryRegister == 7, "a per-draw buffer's register is not its HLSL's");
	// DCLFObjectRecord's RoomIndex, the record's first word.
	static_assert(offsetof(BindlessObject, ancestorValue) == Integrations::LightLimitFix::kRoomRecordWord * 4, "Light Limit Fix's record word is not DCLFObjectRecord's RoomIndex");
	// BuildDrawsCS.hlsl's kViewFirstPerson. Reflection's and the occlusion maps' bits have no HLSL mirror, since their culls read them as data.
	static_assert(FirstPerson::kViewFirstPerson == 1u << 11, "FirstPerson's view bit is not BuildDrawsCS's kViewFirstPerson");
	// BuildDrawsCS.hlsl's kViewWater, kDeferredSection, kDeferredRanges and kCountDeferred* counters.
	static_assert(Draws::kViewWater == 1u << 12 && (Draws::kViewWater & Draws::kColourViewBits) && !(Draws::kViewWater & Draws::kDepthViewBits),
		"kViewWater is not BuildDrawsCS's bit 12, or the colour segment does not cull it, or the depth segment does");
	static_assert(Draws::kDeferredRanges == Api::kDeferredRanges && Draws::DeferredMapHeaderWord(0) == 5 && Draws::kCountDeferredTestedWord * 4 == 176 &&
					  Draws::kCountDeferredDroppedWord * 4 == 188,
		"the deferred ranges are not BuildDrawsCS's sections and counters");
	static_assert(Reflection::kFaces <= Draws::kMaxViewFaces, "the reflection's faces are past Core's kMaxViewFaces");
	// BindlessObject and BindlessShading mirror the frozen DCLFObjects.hlsli, so neither size nor place may move.
	static_assert(sizeof(BindlessObject) == 64 && sizeof(BindlessShading) == 128, "an object row is not DCLFObjects.hlsli's size");
	static_assert(sizeof(BindlessObject::featureBlock) == Api::kShadingBlockWords * 4 && sizeof(BindlessShading::featureBlock) == Api::kShadingBlockWords * 4,
		"the feature block is not Api::kShadingBlockWords");
	static_assert(offsetof(BindlessObject, featureBlock) == TreeWind::kRecordBlockWord * 4, "TreeWind's record block word is not DCLFTreeParams");
	static_assert(offsetof(BindlessShading, featureBlock) == TreeWind::kShadingBlockWord * 4, "TreeWind's shading block word is not DCLFShadingTreeParams");
	static_assert(TreeWind::kBlockWords <= Api::kShadingBlockWords && TreeWind::kTreeParamsVariable == kVSTreeParams && TreeWind::kWindTimersVariable == kVSWindTimers,
		"TreeWind's block is past the feature block, or its variables are not the Lighting VS TreeParams and WindTimers");
	// DCLFWindTimers.zw must sit inside the record block.
	static_assert(TreeWind::kTreeRecordWord >= TreeWind::kRecordBlockWord && TreeWind::kTreeRecordWord + 2 <= TreeWind::kRecordBlockWord + Api::kShadingBlockWords,
		"TreeWind's record word is outside the record's feature block");
	static_assert(TreeWind::kTreeRecordWord == TreeWind::kRecordBlockWord + TreeWind::kBlockWindTimers + 2, "TreeWind's record word is not DCLFWindTimers.z");
	// The water row's reference and tag sit in DCLFTreeParams.xy, inside the record block and clear of the tree's words.
	static_assert(Water::WaterScene::kWaterRecordWord >= TreeWind::kRecordBlockWord &&
					  Water::WaterScene::kWaterRecordWord + 2 <= TreeWind::kRecordBlockWord + Api::kShadingBlockWords,
		"the water row's record words are outside the record's feature block");
	// The tree LOD wind reference is DCLFTreeParams.z, which DCLFTreeLodWindStartOf reads.
	static_assert(TreeWind::kLodRecordWord == TreeWind::kRecordBlockWord + 2, "the tree LOD wind record word is not DCLFTreeParams.z");
	// Each family's reference is two words. The install doesn't compare them.
	static_assert(Water::WaterScene::kWaterRecordWord + 2 <= TreeWind::kLodRecordWord && TreeWind::kLodRecordWord + 2 <= TreeWind::kTreeRecordWord,
		"two table families' record words overlap");
	// The main range slots are BuildDrawsCS's ranges: the decal groups' (count words 19, 20, 27) and the terrain groups' (28, 29).
	static_assert(Draws::kMainRangeSlotCount == static_cast<std::uint32_t>(Api::MainRangeSlot::Count) && Draws::kDecalGroups == Api::kFixedMainRanges,
		"Api::MainRangeSlot is not GpuLayouts.h's range slots");
	static_assert(Draws::MainRangeCountWord(static_cast<std::uint32_t>(Api::MainRangeSlot::Fixed0)) == Draws::kCountDecalGroupWord &&
					  Draws::MainRangeCountWord(static_cast<std::uint32_t>(Api::MainRangeSlot::Fixed1)) == Draws::kCountDecalGroupWord + 1 &&
					  Draws::MainRangeCountWord(static_cast<std::uint32_t>(Api::MainRangeSlot::Fixed2)) == Draws::kCountDecalLayerWord &&
					  Draws::MainRangeCountWord(static_cast<std::uint32_t>(Api::MainRangeSlot::Appended0)) == Draws::kCountTerrainGroupWord &&
					  Draws::MainRangeCountWord(static_cast<std::uint32_t>(Api::MainRangeSlot::Appended1)) == Draws::kCountTerrainGroupWord + 1,
		"a main range slot does not read BuildDrawsCS's count word for it");
	// Decal group bits g draw in slot Fixed(g - 1).
	static_assert(static_cast<std::uint32_t>(Decals::kOpaqueRange) == 1 - 1 && static_cast<std::uint32_t>(Decals::kBlendedRange) == 2 - 1 &&
					  static_cast<std::uint32_t>(Decals::kLayerRange) == 3 - 1,
		"Decals' range slots are not its groups' (ObjectDecalGroup - 1)");
	// Terrain group bits g draw in slot Appended(g - 1).
	static_assert(static_cast<std::uint32_t>(Integrations::TerrainBlending::kTerrainRange) == static_cast<std::uint32_t>(Api::MainRangeSlot::Appended0) + 1 - 1 &&
					  static_cast<std::uint32_t>(Integrations::TerrainBlending::kNoBlendRange) == static_cast<std::uint32_t>(Api::MainRangeSlot::Appended0) + 2 - 1,
		"Terrain Blending's range slots are not its terrain groups' (Appended0 + group - 1)");
}
