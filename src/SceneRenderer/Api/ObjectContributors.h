#pragma once

// What a feature adds to the set of objects DCLF draws. No callback runs per object per frame.

#include "SceneRenderer/Api/ClassifyInputs.h"
#include "SceneRenderer/Api/EntryRanges.h"
#include "SceneRenderer/Api/Settings.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <utility>

namespace RE
{
	class BSShaderProperty;
	class NiNode;
	class TESObjectREFR;
}

namespace SceneRenderer::Api
{
	class ShadingDerivation;
	class LightingJoinView;
	class MaterialPortCapture;
	class MaterialPortDerivation;
	class MaterialPortEvaluation;
	class MaterialPortShading;
	enum class EntryClass : std::uint8_t;
	enum class FrameValueItemClass : std::uint8_t;

	enum class ObjectExtras : std::uint8_t
	{
		None,
		LandBlend,
	};

	struct TechniqueContribution
	{
		std::uint32_t technique = ~0u;
		std::uint32_t objectFlags = 0;
		ObjectExtras extras = ObjectExtras::None;
	};

	/** @brief Bits of a mirrored node's kind, equal to the capture's. LeafAnim is a node SetupGeometry's tree animation reads. */
	inline constexpr std::uint32_t kMirroredKindNode = 1u << 1;
	inline constexpr std::uint32_t kMirroredKindTree = 1u << 8;
	inline constexpr std::uint32_t kMirroredKindCaptured = 1u << 9;
	inline constexpr std::uint32_t kMirroredKindLeafAnim = 1u << 10;

	/**
	 * @brief An engine geometry type whose objects the feature ports.
	 *
	 * - ported: false only when the contribution sets just the entry rule.
	 * - propertyFlags: limits the objects to Lighting properties with any of these flags. 0 means every object of the type.
	 * - rootClass: an ObjectClass, or 0xFF. Objects under that class's category root are the type's too, such as DynDOLOD's tree LOD
	 *   shapes in object LOD blocks. They never cast or occlude.
	 * - itemClass: the FrameValues class of its skinless objects that have a palette block.
	 * - moves: its objects change every frame without events, so they are placed every frame.
	 * - entry: the entry class its objects get under a parent of parentKind. holdsParent keeps that parent alive as the entry's source.
	 * - ranges, copy, paletteUnits: on the capturing thread in a copy group member, once per record capture. They give the index ranges to
	 *   draw, what the feature keeps of the renderer data (GeometryRecord::copy) and the palette units needed. A geometry that outgrows
	 *   its block asks for a new capture with Extensions::PushPaletteUnitsUpdate.
	 */
	struct GeometryTypeContribution
	{
		struct EntryRule
		{
			EntryClass entryClass{};
			std::uint32_t parentKind = 0;  // kMirroredKind* bits
			bool perFrame = false;
			bool holdsParent = false;
		};

		std::uint8_t geometryType = 0xFF;
		bool ported = false;
		std::uint64_t propertyFlags = 0;
		std::uint8_t rootClass = 0xFF;
		FrameValueItemClass itemClass{};
		bool moves = false;
		EntryRule entry;
		void (*ranges)(const void* a_geometry, std::vector<EntryRange>& a_out) = nullptr;
		std::shared_ptr<const GeometryCopy> (*copy)(const void* a_geometry) = nullptr;
		std::uint32_t (*paletteUnits)(const void* a_geometry) = nullptr;
	};

	/** @brief An engine parent class whose leaves need a parent contribution to be drawn. */
	enum class EngineParent : std::uint8_t
	{
		Billboard,  // NiBillboardNode. Its OnVisible turns it to face each culling camera.
		Switch,     // NiSwitchNode. Its OnVisible culls all but the selected child.
		Actor,      // A node whose reference is an actor.
		Count,
	};

	enum class ParentLeaves : std::uint8_t
	{
		// Every leaf but particle systems. Its row, and a skin's palette, are turned to the drawn camera.
		TurnedShapes,
		ParticleSystems,
		// Every leaf, drawn only in the frames where each switch selects its branch.
		SelectedLeaves,
		AllLeaves,
		Count,
	};

	struct ParentContribution
	{
		EngineParent parent = EngineParent::Billboard;
		ParentLeaves leaves = ParentLeaves::TurnedShapes;
	};

	/** @brief An object class that is drawn only once a feature takes it. */
	enum class ObjectClass : std::uint8_t
	{
		// Decals (accumulation hints 2 and 3) and the opaque effects drawn through the opaque decal group.
		Decal,
		// The layers of a multi-index shape and the MultiIndexSparkle technique.
		Layer,
		// Object LOD sub-index shapes under TES::lodLandRoot, drawn by their visible segments.
		LodObjects,
		// Terrain LOD land block shapes under TES::lodLandRoot.
		LodTerrain,
		// Tree LOD instance groups, drawn from mirrored instance records as the TreeInstances draw family.
		TreeLod,
		Effect,
		// Drawn through the opaque decal group without its bias.
		OpaqueEffect,
		// Shapes with a single-partition NiSkinInstance.
		Skinned,
		// Skins with several partitions, or a BSDismemberSkinInstance.
		SkinPartitions,
		// Blended objects. This class gates the whole forward epoch.
		Forward,
		// Refraction objects, drawn into the refraction normals.
		Refraction,
		// Grass instance shapes, drawn from mirrored instance records as the Grass draw family.
		Grass,
		Water,
		// Particle shader geometry under the shader effects' particle root (BSParticleShaderProperty without an emitter).
		ParticleShader,
		Count,
	};

	class CategoryRootSink
	{
	public:
		/** @brief The engine must keep the root alive while it is listed, as it does a cell's category nodes. */
		virtual void Add(RE::NiNode* a_root) = 0;

	protected:
		~CategoryRootSink() = default;
	};

	/**
	 * @brief Makes an object class DCLF's. categoryRoot or categoryRoots gives the engine roots its objects live under, called once per game
	 * update on the game thread. A root that moves or goes away must also leave the list.
	 */
	struct ObjectClassContribution
	{
		ObjectClass objectClass = ObjectClass::Count;
		RE::NiNode* (*categoryRoot)() = nullptr;
		void (*categoryRoots)(CategoryRootSink& a_sink) = nullptr;
	};

	class UnheldRootSink
	{
	public:
		/** @brief The root must stay alive until leave is called. */
		virtual void Add(RE::NiNode* a_root) = 0;

	protected:
		~UnheldRootSink() = default;
	};

	/**
	 * @brief Parentless roots owned by an engine array, such as the particle manager's master particle systems. The engine frees them on a
	 * low reference count, so DCLF never holds one, and every removal must arrive as an event. One contribution only.
	 *
	 * - owner: the node whose child edits add or remove roots.
	 * - enter, leave: bracket gather and the mirror pushes, so no removal lands between listing a root and capturing it.
	 */
	struct UnheldRootsContribution
	{
		RE::NiNode* (*owner)() = nullptr;
		void (*enter)() = nullptr;
		void (*leave)() = nullptr;
		void (*gather)(UnheldRootSink& a_sink) = nullptr;
	};

	/**
	 * @brief A geometry class that draws a parentless node of its own, such as a mesh particle system's node of meshes. The node joins,
	 * leaves and hides with the geometry, which must keep the same node while it is in the world. The feature reports the node's moves.
	 */
	struct GeometryRootContribution
	{
		const void* (*rtti)() = nullptr;
		RE::NiNode* (*rootOf)(const RE::BSGeometry& a_geometry) = nullptr;
	};

	/**
	 * @brief An engine geometry that no Lighting or Effect entry draws. propertyRtti is null without a property. rootName is its category
	 * root's name, or that of the world scene node's child it is under, and never null.
	 */
	struct GeometryClaimFacts
	{
		const void* propertyRtti = nullptr;
		std::uint8_t geometryType = 0;
		const char* rootName = "";
	};

	/**
	 * @brief A draw family's claim on geometry it draws outside the entries, such as the sky's. The coverage check
	 * (CS_DCLF_COVERAGE_STRICT) names every geometry that nothing takes. claims may run on any thread and must not read the engine.
	 */
	struct GeometryClaimContribution
	{
		std::string_view family;
		bool (*claims)(const GeometryClaimFacts& a_facts) = nullptr;
	};

	/** @brief Tracked entries whose records wait on the coordinator component that follows the class. */
	enum class EntryClass : std::uint8_t
	{
		None,
		// An NPC's face shape or one under any other node. Its positions come from its dynamic data, not its buffers.
		DynamicShape,
		// Includes carried items. An entry can be both this and DynamicShape.
		ActorOwned,
		Count,
	};

	/**
	 * @brief An owner class: the tracked entries whose leaf's reference has form type ownerFormType.
	 *
	 * - everyFrame: the records change without events, such as an actor's equipment, so they are rebuilt every frame.
	 * - ownMotion: the entries move with nothing on their chain to say so, such as an actor's skeleton. Needs everyFrame.
	 * - published: the members are listed each frame for shading fields that name the class.
	 */
	struct EntryClassContribution
	{
		EntryClass entryClass = EntryClass::None;
		std::string_view name;
		std::uint8_t ownerFormType = 0;
		bool everyFrame = false;
		bool ownMotion = false;
		bool published = false;
	};

	/** @brief Size of the feature block in the shading row and object record, as in DCLFObjects.hlsli. */
	inline constexpr std::uint32_t kShadingBlockWords = 8;

	struct ShadingVariable
	{
		std::uint32_t variable = 0;
		std::uint8_t firstWord = 0, floats = 0;
	};

	/**
	 * @brief Per-object values SetupGeometry derives for the feature's property, such as tree parameters and wind timers.
	 *
	 * - derive: writes the zero-filled block, once per sampled property with the flags.
	 * - objectFlags, blockWords, vsVariables: one contribution owns the feature block. Objects with any of objectFlags draw vsVariables
	 *   (static storage) from it instead of the pipeline template.
	 */
	struct ShadingContribution
	{
		std::string_view name;
		std::uint64_t propertyFlags = 0;  // BSShaderProperty::EShaderPropertyFlag bits
		void (*derive)(const ShadingDerivation& a_derivation) = nullptr;
		std::uint32_t objectFlags = 0;
		std::uint32_t blockWords = 0;
		std::span<const ShadingVariable> vsVariables;
	};

	struct FrameGlobalsSlot
	{
		std::uint32_t first = ~0u;
		explicit operator bool() const { return first != ~0u; }
	};

	/** @brief Engine globals the derivations read, captured once per game half so workers never read the engine. a_out is zeroed. */
	struct FrameGlobalsContribution
	{
		std::string_view name;
		std::uint32_t floats = 0;
		void (*capture)(float* a_out) = nullptr;
	};

	/**
	 * @brief A port's constants for one stage, indexed as the engine shader's Setup functions write them.
	 * Each variable is 4 floats except the `sized` ones. `scratch` variables are never read and share one region.
	 */
	struct MaterialStageSpace
	{
		std::uint32_t variables = 0;
		std::span<const std::pair<std::uint32_t, std::uint32_t>> sized;
		std::span<const std::uint32_t> scratch;
		std::uint64_t groups[3]{};
		std::uint32_t first[3]{};
		std::span<const std::string_view> names;
	};

	struct MaterialPortRules
	{
		std::uint32_t passEnumBase = 0;      // Engine pass enum minus the pass descriptor. Gives the order key.
		std::uint32_t deferredPixelBit = 0;  // G-buffer bit in the pixel descriptor, dropped for a forward decal
		std::uint32_t projectedPassBit = 0;  // ProjectedUV bit in the pass descriptor, or 0
		// The pixel slot a ProjectedUV pass reads the projected noise at, when that is the only projected texture it reads.
		std::uint32_t projectedNoiseSlot = ~0u;
		std::uint32_t frameVSVariable = ~0u;  // VS variable a record takes from the frame
		std::uint32_t cubeSlots = 0;          // the pixel texture slots the shader declares as cubes, a bit each
		// Offset of the material's alpha, a float that blends the object below 1. A writer that takes it across 1 reports the material.
		std::uint32_t materialAlpha = ~0u;
		bool techniqueRows = true;          // false: keys read technique row 0
		bool rawPermutation = false;        // permutation is the raw VS and PS bits with no feature bits
		bool signatureComponents = true;    // false: no signature-sourced components
		bool emissiveAlwaysListed = false;  // emissive colour is listed whatever the property flags
		bool particleGeometry = false;      // particle geometry leaves with this property belong to this port
		// The port's "material" is the property itself: Core keys and holds the property (materialVtable is the property's vtable), takes no
		// material database lock and lets go of it through the engine lane (EngineReleases).
		bool propertySnapshot = false;
	};

	/** @brief A material row has this many places, so grow both together. */
	inline constexpr std::size_t kMaxMaterialFrameVariables = 4;

	/** @brief The float at `source`, times the float at `scale` unless it is kNoScale. */
	struct MaterialFrameComponent
	{
		static constexpr std::uint16_t kNoScale = 0xFFFF;
		std::uint16_t source = 0;
		std::uint16_t scale = kNoScale;
	};

	/**
	 * @brief A record variable read from the live material each frame, like TexcoordOffset. Writes that touch only bytes [first, end)
	 * need no record rewrite. `alternate` applies under a pass descriptor with any of alternateBits. A workingColour variable's rgb is
	 * converted by Linear Lighting to its working space, except under a pass descriptor with any of workingColourExceptBits.
	 */
	struct MaterialFrameVariable
	{
		bool pixel = false;
		std::uint32_t variable = 0;
		std::uint16_t first = 0, end = 0;
		std::array<MaterialFrameComponent, 4> components{};
		std::uint32_t alternateBits = 0;
		std::array<MaterialFrameComponent, 4> alternate{};
		bool workingColour = false;
		std::uint32_t workingColourExceptBits = 0;
		const std::array<MaterialFrameComponent, 4>& ComponentsFor(std::uint32_t a_passDescriptor) const
		{
			return (a_passDescriptor & alternateBits) ? alternate : components;
		}
		bool WorkingColourFor(std::uint32_t a_passDescriptor) const { return workingColour && !(a_passDescriptor & workingColourExceptBits); }
	};

	/**
	 * @brief Ports an engine shader other than Lighting.
	 *
	 * - textureFields: offsets of the NiSourceTexture fields in the material.
	 * - vs, ps: at most 64 variables per stage.
	 * - frameVariables: at most kMaxMaterialFrameVariables, in static storage.
	 * - capture: runs in a copy group member or under the engine call that holds the property.
	 * - derive, evaluate, shading: pure. evaluate returns false for a material the port does not cover.
	 * - emissiveOf: the colour the emissive points at after SetExternalEmittance. Any thread. Null if it is never re-pointed.
	 * - colourOf: a colour of the material that a feature follows per property (LightingShadingInputs::portColour). Runs in the write
	 *   hooks, and the port calls NotePropertyShading when a writer moves it. Read a_material, which is held, not the property's pointer.
	 */
	struct MaterialPortContribution
	{
		std::string_view name;
		std::uint8_t shaderType = 0xFF;
		ObjectClass objectClass = ObjectClass::Count;
		const void* (*propertyRtti)() = nullptr;
		const void* (*materialVtable)() = nullptr;
		std::uint32_t materialBytes = 0;
		std::span<const std::uint16_t> textureFields;
		MaterialStageSpace vs, ps;
		MaterialPortRules rules;
		std::span<const MaterialFrameVariable> frameVariables;
		void (*capture)(const MaterialPortCapture& a_capture) = nullptr;
		void (*derive)(MaterialPortDerivation& a_derivation) = nullptr;
		bool (*evaluate)(MaterialPortEvaluation& a_evaluation) = nullptr;
		void (*shading)(MaterialPortShading& a_shading) = nullptr;
		std::uint32_t (*variants)(const MaterialPortDerivation& a_derivation) = nullptr;
		std::span<const std::string_view> variantNames;
		const void* (*emissiveOf)(const RE::BSShaderProperty& a_property) = nullptr;
		void (*colourOf)(const RE::BSShaderProperty& a_property, const RE::BSShaderMaterial& a_material, float (&a_colour)[4]) = nullptr;
	};

	struct ReferenceFactId
	{
		std::uint32_t index = ~0u;
		std::uint32_t width = 1;
		explicit operator bool() const { return index != ~0u; }
	};

	struct GeometryExtraId
	{
		std::uint32_t index = ~0u;
		explicit operator bool() const { return index != ~0u; }
	};

	/**
	 * @brief A per-reference engine fact a join rule reads, captured with the node's record in a copy group member: a bit (sample) or a
	 * small value of width bits. `none` and `noneValue` are for a node without a reference.
	 */
	struct ReferenceFact
	{
		std::string_view name;
		bool none = true;
		bool (*sample)(const RE::TESObjectREFR& a_reference) = nullptr;
		std::uint32_t width = 1;
		std::uint32_t noneValue = 0;
		std::uint32_t (*value)(const RE::TESObjectREFR& a_reference) = nullptr;
	};

	/**
	 * @brief Per-property bits captured with a Lighting property's record. a_material is the property's, held, or null. Never read
	 * a_property.material, which another thread may swap and free.
	 */
	struct PropertyBits
	{
		std::string_view name;
		std::uint16_t bits = 0;
		std::uint16_t (*capture)(const RE::BSShaderProperty& a_property, const RE::BSShaderMaterial* a_material) = nullptr;
		bool ports = false;  // also for the properties a material port draws, such as the Effect shader's
	};

	/** @brief A per-object flag a feature's Lighting hook sets, carried as an object flag and a record flag. applies runs per join. */
	struct LightingObjectFlag
	{
		std::uint32_t objectFlag = 0;
		std::uint32_t recordFlag = 0;
		bool (*applies)(const LightingJoinView& a_view) = nullptr;
	};

	/**
	 * @brief A bit of SceneTables::featureBits, the second per-object word, set by a Lighting join rule. applies runs per join.
	 *
	 * - excludesSunCasters: a sun view whose frame turns the bit on (BuildDrawsLatch::viewExcludedFeatureBits) drops the object.
	 * - emissiveScale: what the emissive colour of the bit's objects is multiplied by. Read once a scene walk.
	 * - recordFlag: the DCLFRecordFlags bit the shaders read it by, or 0. It may share a refraction variant's bit
	 *   (LightingConstants.h, kRecordRefraction*), since a refraction draw's record never carries it.
	 */
	struct FeatureObjectBit
	{
		std::uint32_t bit = 0;
		bool (*applies)(const LightingJoinView& a_view) = nullptr;
		bool excludesSunCasters = false;
		float (*emissiveScale)(bool a_interior) = nullptr;
		std::uint32_t recordFlag = 0;
		bool ports = false;  // also asked of objects a material port draws, whose view holds only the property bits with ports
	};

	/** @brief The 3 spare bits of a Lighting key. permutation maps their value to bits of the permutation's extraFeatureDescriptor. */
	struct LightingKeyBits
	{
		std::uint32_t (*keyBits)(const LightingJoinView& a_view) = nullptr;
		std::uint32_t (*permutation)(std::uint32_t a_keyBits) = nullptr;
	};

	/**
	 * @brief What a feature's Lighting hooks change in the pass descriptor, as TruePBR's do.
	 *
	 * - pixelKeep: pixel split bits to keep. ORed across registrations.
	 * - pixelMoveFrom, pixelMoveTo: replaces one bit in the pixel descriptor, for a flag whose pixel bit means something else in a pass.
	 * - rawWhen, rawSet, rawFlip: a raw technique with any rawWhen bit gains rawSet, then flips rawFlip.
	 * - derivePass: pure. The pass descriptor as the feature's GetRenderPasses hook would leave it.
	 * Only one registration may set the move, and one the raw rule.
	 */
	struct LightingPassRules
	{
		std::uint32_t pixelKeep = 0;
		std::uint32_t pixelMoveFrom = 0, pixelMoveTo = 0;
		std::uint32_t rawWhen = 0, rawSet = 0, rawFlip = 0;
		std::uint32_t (*derivePass)(std::uint32_t a_pass, const LightingJoinView& a_view) = nullptr;
	};
}
