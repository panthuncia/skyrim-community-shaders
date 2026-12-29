#pragma once

// Core's side of Api/ObjectContributors.h: the registered contributions and the Lighting join rules, which eligibility, the walk, captures
// and classification read as data.

#include "SceneRenderer/Api/FrameValues.h"
#include "SceneRenderer/Api/ObjectContributors.h"
#include "SceneRenderer/EngineAccess/Capture/SceneCapture.h"
#include "SceneRenderer/Extensions/ClassifyInputs.h"
#include "SceneRenderer/Settings/Toggles.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace RE
{
	class BSFadeNode;
	class BSShaderProperty;
	class NiNode;
	class TESObjectREFR;
}

namespace SceneRenderer::Api
{
	// block comes zero-filled. Read the fade node from fadeNode, never from property.fadeNode, which can name a freed node.
	class ShadingDerivation
	{
	public:
		const RE::BSShaderProperty& property;
		const RE::BSFadeNode* fadeNode;  // the property's while it is alive (Lifetime::FadeNodeOf), or null
		std::span<float, kShadingBlockWords> block;
	};

	// What a Lighting join rule reads of an object. Built per join and per derive.
	class LightingJoinView
	{
	public:
		const SceneCapture::PropertyRecord& property;
		const SceneCapture::LeafView& leaf;
		std::uint32_t referenceFacts = 0;  // each ReferenceFactId's bits
		std::uint16_t contributorBits = 0;

		std::uint64_t PropertyFlags() const { return property.flags; }  // BSShaderProperty::EShaderPropertyFlag bits
		bool Fact(ReferenceFactId a_fact) const { return a_fact.index < 32 && ((referenceFacts >> a_fact.index) & 1u); }
		std::uint32_t FactValue(ReferenceFactId a_fact) const
		{
			return a_fact.index < 32 ? (referenceFacts >> a_fact.index) & ((1u << a_fact.width) - 1u) : 0u;
		}
		// A declared geometry extra's value, or GeometryRecord::kNoExtra or kWrongExtra.
		std::int64_t Extra(GeometryExtraId a_extra) const
		{
			return leaf.geometry && a_extra.index < leaf.geometry->extraValues.size() ? leaf.geometry->extraValues[a_extra.index] : SceneCapture::GeometryRecord::kNoExtra;
		}
		bool Skinned() const { return leaf.Skinned(); }
	};
}

namespace SceneRenderer::Extensions
{
	inline constexpr std::uint32_t kTechniqueSlots = 32;
	// For the features' contributions. Grow it before registering more.
	inline constexpr std::uint32_t kFrameGlobalsFloats = 64;

	struct TechniqueEntry  // by technique
	{
		bool taken = false;
		std::uint32_t objectFlags = 0;
		Api::ObjectExtras extras = Api::ObjectExtras::None;
	};
	using TechniqueEntries = std::array<TechniqueEntry, kTechniqueSlots>;

	const TechniqueEntries& RegisteredTechniques();

	inline std::uint32_t TechniqueObjectFlags(const TechniqueEntries& a_techniques, std::uint32_t a_technique)
	{
		return a_technique < a_techniques.size() ? a_techniques[a_technique].objectFlags : 0u;
	}

	inline bool TechniqueOn(const TechniqueEntries& a_techniques, std::uint32_t a_technique)
	{
		return a_technique < a_techniques.size() && a_techniques[a_technique].taken;
	}

	// Core's extras rows a_technique's objects take.
	inline Api::ObjectExtras TechniqueExtras(std::uint32_t a_technique)
	{
		const auto& techniques = RegisteredTechniques();
		return a_technique < techniques.size() ? techniques[a_technique].extras : Api::ObjectExtras::None;
	}

	// The contribution of exactly the class a_rtti, or null.
	const Api::GeometryRootContribution* GeometryRootOf(const void* a_rtti);
	bool GeometryRootsRegistered();

	inline constexpr std::uint32_t kGeometryTypeSlots = 16;
	using GeometryTypesPorted = std::array<bool, kGeometryTypeSlots>;
	const GeometryTypesPorted& RegisteredGeometryTypes();

	inline bool GeometryTypeOn(std::uint8_t a_type)
	{
		const auto& types = RegisteredGeometryTypes();
		return a_type < types.size() && types[a_type];
	}

	using GeometryTypeContributions = std::array<Api::GeometryTypeContribution, kGeometryTypeSlots>;
	const GeometryTypeContributions& RegisteredGeometryTypeContributions();

	// Empty past the slots.
	inline const Api::GeometryTypeContribution& GeometryTypeContributionOf(std::uint8_t a_type)
	{
		static constexpr Api::GeometryTypeContribution kNone{};
		const auto& types = RegisteredGeometryTypeContributions();
		return a_type < types.size() ? types[a_type] : kNone;
	}

	inline bool GeometryTypeMoves(std::uint8_t a_type)
	{
		const auto& type = GeometryTypeContributionOf(a_type);
		return type.moves && type.ported;
	}

	// Null when a_type's objects draw whole.
	inline auto GeometryRangesOf(std::uint8_t a_type)
	{
		return GeometryTypeContributionOf(a_type).ranges;
	}

	inline bool GeometryTypeRanged(std::uint8_t a_type)
	{
		return GeometryRangesOf(a_type) != nullptr;
	}

	// For a_type's skinless objects.
	inline Api::FrameValueItemClass GeometryItemClassOn(std::uint8_t a_type)
	{
		const auto& type = GeometryTypeContributionOf(a_type);
		return type.ported ? type.itemClass : Api::FrameValueItemClass::None;
	}

	// The item class the coordinator plans a record as, which the frame values parity tests too. Only a skinless geometry with a palette
	// block gets its contribution's class.
	inline Api::FrameValueItemClass PlannedItemClass(bool a_paletteBlock, std::uint8_t a_type, bool a_skinned)
	{
		return a_paletteBlock && !a_skinned ? GeometryTypeContributionOf(a_type).itemClass : Api::FrameValueItemClass::None;
	}

	using EntryClassRules = std::array<Api::GeometryTypeContribution::EntryRule, static_cast<std::size_t>(Api::EntryClass::Count)>;
	const EntryClassRules& RegisteredEntryClassRules();

	// For a geometry of a_type under a parent of mirrored kind a_parentKind.
	inline Api::EntryClass EntryClassOf(std::uint8_t a_type, std::uint32_t a_parentKind)
	{
		const auto& entry = GeometryTypeContributionOf(a_type).entry;
		return (entry.parentKind & a_parentKind) ? entry.entryClass : Api::EntryClass::None;
	}

	inline const Api::GeometryTypeContribution::EntryRule& EntryClassRuleOf(Api::EntryClass a_class)
	{
		return RegisteredEntryClassRules()[a_class < Api::EntryClass::Count ? static_cast<std::size_t>(a_class) : 0];
	}

	// Tracked entries hold a copy, resolved once.
	struct OwnerClassRule
	{
		Api::EntryClass ownerClass = Api::EntryClass::None;
		bool everyFrame = false;
		bool ownMotion = false;
		bool published = false;
	};
	// By RE::FormType.
	using OwnerClasses = std::array<OwnerClassRule, 256>;
	const OwnerClasses& RegisteredOwnerClasses();

	inline const OwnerClassRule& OwnerClassOfForm(std::uint8_t a_formType)
	{
		return RegisteredOwnerClasses()[a_formType];
	}

	// Of a mirrored node's reference.
	inline const OwnerClassRule& OwnerClassOf(const SceneCapture::NodeRecord& a_record)
	{
		static constexpr OwnerClassRule kNone{};
		return a_record.userData ? OwnerClassOfForm(a_record.formType) : kNone;
	}

	// The timing report's label for owner class entries. "owned" while none is registered.
	std::string_view OwnedEntriesLabel(bool a_withoutRecord);

	using ParentsTaken = std::array<std::array<bool, static_cast<std::size_t>(Api::ParentLeaves::Count)>, static_cast<std::size_t>(Api::EngineParent::Count)>;
	const ParentsTaken& RegisteredParents();

	// Whether a_leaves under a_parent are DCLF's.
	inline bool ParentAdmits(Api::EngineParent a_parent, Api::ParentLeaves a_leaves)
	{
		return RegisteredParents()[static_cast<std::size_t>(a_parent)][static_cast<std::size_t>(a_leaves)];
	}

	using ObjectClassesTaken = std::array<bool, static_cast<std::size_t>(Api::ObjectClass::Count)>;
	const ObjectClassesTaken& RegisteredObjectClasses();

	inline bool ObjectClassOn(Api::ObjectClass a_class)
	{
		return RegisteredObjectClasses()[static_cast<std::size_t>(a_class)];
	}

	using CategoryRoots = std::array<RE::NiNode* (*)(), static_cast<std::size_t>(Api::ObjectClass::Count)>;
	const CategoryRoots& RegisteredCategoryRoots();
	using CategoryRootGathers = std::array<void (*)(Api::CategoryRootSink&), static_cast<std::size_t>(Api::ObjectClass::Count)>;
	// A null entry means the class lists no roots this way.
	const CategoryRootGathers& RegisteredCategoryRootGathers();
	// A null gather means none.
	const Api::UnheldRootsContribution& RegisteredUnheldRoots();
	// The family whose geometry claim takes a_facts, or empty.
	std::string_view ClaimedBy(const Api::GeometryClaimFacts& a_facts);

	// Runs every shading contribution matching a_flags, a_property's shader flags, in registration order. a_fadeNode is the property's
	// live fade node (Lifetime::FadeNodeOf), or null.
	void DeriveShading(const RE::BSShaderProperty& a_property, std::uint64_t a_flags, const RE::BSFadeNode* a_fadeNode,
		std::span<float, Api::kShadingBlockWords> a_block);
	// Whether a contribution matches a_flags. Its derive reads the property's fade node.
	bool DerivesShading(std::uint64_t a_flags);
	// From the shading contribution that claims the feature block. Empty when none does.
	struct ShadingBlock
	{
		std::uint32_t objectFlags = 0;
		std::uint32_t blockWords = 0;
		std::span<const Api::ShadingVariable> variables;
		std::uint64_t vsMask = 0;
	};
	const ShadingBlock& ShadingBlockRule();
	// Game thread, in the game half. a_out comes zeroed.
	void CaptureFrameGlobals(std::array<float, kFrameGlobalsFloats>& a_out);

	// ---- The Lighting join rules.

	// Grow these before registering more. Facts share the node record's 32 bits, and property bits the property record's 16.
	inline constexpr std::size_t kReferenceFactSlots = 4;
	inline constexpr std::size_t kPropertyBitsSlots = 4;
	inline constexpr std::size_t kLightingObjectFlagSlots = 2;
	inline constexpr std::size_t kFeatureObjectBitSlots = 9;
	inline constexpr std::size_t kLightingPassDeriveSlots = 2;
	// Pass descriptor bits 3-8, the light counts, which the engine's GetPixelTechnique drops.
	inline constexpr std::uint32_t kLightingPixelSplitBits = 0x1f8u;
	inline constexpr std::uint32_t kLightingKeySpareBits = 3;

	struct ReferenceFactEntry
	{
		std::string name;
		bool none = true;
		decltype(Api::ReferenceFact::sample) sample = nullptr;
		decltype(Api::ReferenceFact::value) value = nullptr;
		std::uint32_t first = 0;
		std::uint32_t width = 1;
	};
	struct PropertyBitsEntry
	{
		std::string name;
		std::uint16_t bits = 0;
		decltype(Api::PropertyBits::capture) capture = nullptr;
		bool ports = false;
	};
	// The pass rules' masks, ORed across registrations.
	struct LightingPassMasks
	{
		std::uint32_t pixelKeep = 0;
		std::uint32_t pixelMoveFrom = 0, pixelMoveTo = 0;
		std::uint32_t rawWhen = 0, rawSet = 0, rawFlip = 0;
	};
	struct LightingJoinRules
	{
		std::array<ReferenceFactEntry, kReferenceFactSlots> facts{};  // by ReferenceFactId::index
		std::uint32_t factCount = 0;
		std::uint32_t factBits = 0;                                                   // node record fact bits taken
		std::uint32_t factsNone = 0;                                                  // each fact's none value in its bits
		std::array<std::string, SceneCapture::kGeometryExtraSlots> geometryExtras{};  // by GeometryExtraId::index
		std::uint32_t geometryExtraCount = 0;
		float (*projectedValue)(const Api::LightingJoinView& a_view) = nullptr;  // null means 0
		std::array<PropertyBitsEntry, kPropertyBitsSlots> propertyBits{};
		std::uint32_t propertyBitsCount = 0;
		std::uint16_t propertyBitsTaken = 0;
		std::array<Api::LightingObjectFlag, kLightingObjectFlagSlots> objectFlags{};
		std::uint32_t objectFlagCount = 0;
		std::array<Api::FeatureObjectBit, kFeatureObjectBitSlots> featureBits{};
		std::uint32_t featureBitCount = 0;
		std::uint32_t featureBitsTaken = 0;
		std::uint32_t sunCasterExclusions = 0;  // the feature bits that exclude sun casters
		std::uint32_t emissiveScaleBit = 0;     // the feature bit with an emissiveScale, or 0
		decltype(Api::FeatureObjectBit::emissiveScale) emissiveScale = nullptr;
		Api::LightingKeyBits keyBits{};
		LightingPassMasks passMasks{};
		std::array<decltype(Api::LightingPassRules::derivePass), kLightingPassDeriveSlots> derives{};
		std::uint32_t deriveCount = 0;
	};
	const LightingJoinRules& RegisteredLightingJoinRules();

	// Runs in a copy group member. A null reference, or one whose forms were freed, gives each fact's none value.
	std::uint32_t ReferenceFactsOf(const RE::TESObjectREFR* a_reference);
	inline std::uint32_t ReferenceFactsNone() { return RegisteredLightingJoinRules().factsNone; }
	inline std::span<const std::string> GeometryExtraNames()
	{
		const auto& rules = RegisteredLightingJoinRules();
		return { rules.geometryExtras.data(), rules.geometryExtraCount };
	}
	// For a_view's ProjectedUV colour row. 0 without a registration.
	inline float ProjectedValueOf(const Api::LightingJoinView& a_view)
	{
		const auto value = RegisteredLightingJoinRules().projectedValue;
		return value ? value(a_view) : 0.0f;
	}
	// a_material is the property's, held by the caller, or null when there is none to read.
	std::uint16_t CapturePropertyBits(const RE::BSShaderProperty& a_property, const RE::BSShaderMaterial* a_material, bool a_port);
	// Per join.
	std::uint32_t LightingObjectFlagsOf(const Api::LightingJoinView& a_view);
	std::uint32_t FeatureObjectBitsOf(const Api::LightingJoinView& a_view, bool a_port);
	// The record flags paired with a_featureBits (Api::FeatureObjectBit::recordFlag).
	inline std::uint32_t FeatureRecordFlagsOf(std::uint32_t a_featureBits)
	{
		const auto& rules = RegisteredLightingJoinRules();
		std::uint32_t flags = 0;
		for (std::uint32_t i = 0; i < rules.featureBitCount; ++i)
			flags |= (a_featureBits & rules.featureBits[i].bit) ? rules.featureBits[i].recordFlag : 0u;
		return flags;
	}
	// The feature object bit whose objects' emissive colour is scaled, and its scale now. No bit without a registration.
	struct EmissiveScale
	{
		std::uint32_t bit = 0;
		float scale = 1.0f;

		float Of(std::uint32_t a_featureBits) const { return (a_featureBits & bit) ? scale : 1.0f; }
	};
	EmissiveScale CurrentEmissiveScale(bool a_interior);
	// The rest of the sun and caster state is the render thread's unless noted.
	// In a shadow commit's hooks: the feature bits this frame's sun views drop casters by. Each shadow commit starts with none.
	void ExcludeSunCasters(std::uint32_t a_bits);
	// For BuildDrawsLatch::viewExcludedFeatureBits.
	std::uint32_t FrameSunCasterExclusions();
	// At a shadow commit's start. Clears the frame's caster exclusions and clip textures.
	void ResetFrameSunCasterExclusions();
	// While on, the sun cascades draw their casters with window-clip pipelines: a view's clip texture discards what lies sunward of a window
	// pane (Interior Sun). Taken at the next frame's shadow capture.
	void SetSunWindowClip(bool a_on);
	bool SunWindowClip();
	// In a shadow commit's hooks: the clip textures the sun needs this cell are not made yet. The load hold waits on it.
	void SetSunWindowMapsPending(bool a_pending);
	bool SunWindowMapsPending();
	// How the shadow views (the sun's and the local lights', not the occlusion maps) cull their casters' back faces this frame.
	struct CasterCulling
	{
		// The views' unculled pipelines are kept ready, so `unculled` can change without a caster missing.
		bool ready = false;
		// Casters draw without culling, except those with kShadowKeepsCulling. Only with `ready`.
		bool unculled = false;
	};
	// At install. a_rule is asked once a frame, before the shadow views are captured.
	void SetCasterCullingRule(CasterCulling (*a_rule)());
	// Any thread, after install.
	bool HasCasterCullingRule();
	// The engine's culling without a rule.
	CasterCulling FrameCasterCulling();
	// At install. Whether the sun lights the interior the frame shows. Asked once a frame on the game thread, while the globals are captured.
	void SetSunlitInteriorRule(bool (*a_rule)());
	// Game thread. False without a rule.
	bool SunlitInterior();
	// What a view block carries when its view has no clip texture this frame.
	inline constexpr std::uint32_t kNoCasterClipTexture = ~0u;
	struct CasterClipTexture
	{
		std::uint32_t index = kNoCasterClipTexture;  // in the heap
		float scale = 1.0f;                          // texels per pixel of the view
	};
	// In a shadow commit's hooks, for the view in shadow slot a_slot.
	void SetSunCasterClipTexture(std::uint32_t a_slot, CasterClipTexture a_texture);
	// kNoCasterClipTexture when none was set for a_slot this frame.
	CasterClipTexture SunCasterClipTexture(std::uint32_t a_slot);
	// At install. The published ids of the caster clip textures. The shadow draws declare reads of them in every graph, so the graph orders
	// their writes first.
	void SetSunCasterClipIds(std::span<const std::string_view> a_ids);
	// Any thread, after install.
	std::span<const std::string_view> SunCasterClipIds();
	// The feature bits a sun view can drop its casters by. Any thread.
	inline std::uint32_t SunCasterExclusionBits() { return RegisteredLightingJoinRules().sunCasterExclusions; }
	inline std::uint32_t LightingRecordFlagsOf(std::uint32_t a_objectFlags)
	{
		const auto& rules = RegisteredLightingJoinRules();
		std::uint32_t flags = 0;
		for (std::uint32_t i = 0; i < rules.objectFlagCount; ++i)
			flags |= (a_objectFlags & rules.objectFlags[i].objectFlag) ? rules.objectFlags[i].recordFlag : 0u;
		return flags;
	}
	// Per join. The Lighting key's spare bits for a_view, or 0 without a claimant.
	std::uint32_t LightingKeyBitsOf(const Api::LightingJoinView& a_view);
	// Per new pipeline key. The extraFeatureDescriptor for a_keyBits, or 0 without a claimant.
	std::uint32_t LightingKeyPermutation(std::uint32_t a_keyBits);
	inline const LightingPassMasks& LightingPassRule() { return RegisteredLightingJoinRules().passMasks; }
	// The pixel split bits PixelDescriptorFromPass clears.
	inline std::uint32_t LightingPixelDropped() { return kLightingPixelSplitBits & ~LightingPassRule().pixelKeep; }
	inline std::uint32_t LightingRawTechnique(std::uint32_t a_raw)
	{
		const auto& rule = LightingPassRule();
		if (a_raw & rule.rawWhen) {
			a_raw |= rule.rawSet;
			a_raw ^= rule.rawFlip;
		}
		return a_raw;
	}
	// Per derive. a_pass after every derivePass, in registration order.
	std::uint32_t DeriveLightingPass(std::uint32_t a_pass, const Api::LightingJoinView& a_view);
}
