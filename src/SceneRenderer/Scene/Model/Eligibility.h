#pragma once

// Pure verdicts over the scene's records. The coordinator classifies with them and the observers recompute with them.

#include <cstdint>

#include "SceneRenderer/EngineAccess/Capture/SceneCapture.h"
#include "SceneRenderer/Extensions/ObjectContributors.h"
#include "SceneRenderer/Handoff/ShadowViews.h"
#include "SceneRenderer/Shading/LightingDescriptors.h"

namespace SceneRenderer::Eligibility
{
	// Geometry under a billboard turns to the drawn camera, so its rows need a turn. A switch draws one child at a time. An ordered node's order
	// of its leaves' blended passes does not survive DCLF's own sorting.
	inline Ineligible ParentReason(RE::NiNode* a_node)
	{
		if (a_node->AsSwitchNode())
			return Ineligible::Switch;
		if (netimmerse_cast<RE::BSOrderedNode*>(a_node))
			return Ineligible::UnsupportedParent;
		if (netimmerse_cast<RE::NiBillboardNode*>(a_node))
			return Ineligible::Billboard;
		return Ineligible::None;
	}

	inline Ineligible ParentReasonOf(const SceneCapture::NodeRecord& a_record)
	{
		return (a_record.kind & SceneCapture::kKindSwitch)    ? Ineligible::Switch :
		       (a_record.kind & SceneCapture::kKindOrdered)   ? Ineligible::UnsupportedParent :
		       (a_record.kind & SceneCapture::kKindBillboard) ? Ineligible::Billboard :
		                                                        Ineligible::None;
	}

	// A billboard outranks a switch, which outranks an ordered node. ClassifyFrame finds an ordered node under a switch by itself.
	inline Ineligible CombineParentReasons(Ineligible a_lhs, Ineligible a_rhs)
	{
		for (const auto reason : { Ineligible::Billboard, Ineligible::Switch, Ineligible::UnsupportedParent })
			if (a_lhs == reason || a_rhs == reason)
				return reason;
		return Ineligible::None;
	}

	/** @brief The engine gives the ordered group only to blended passes (AE 106570), so DCLF can take an opaque leaf under a BSOrderedNode. */
	inline bool OrderedLeaf(const SceneCapture::LeafView& a_leaf)
	{
		const auto* lighting = SceneCapture::LeafView::Lighting(a_leaf.property);
		return a_leaf.AlphaBlending() || (lighting && lighting->materialAlpha < 1.0f);
	}

	/** @brief The object is still a shadow caster DCLF can draw. One under a billboard has no turned place to cast from either. */
	inline bool ShadowOnlyReason(Ineligible a_reason)
	{
		return a_reason == Ineligible::Technique || a_reason == Ineligible::UnsupportedParent || a_reason == Ineligible::MultiIndex;
	}

	inline bool ShadowOnlyCaster(Ineligible a_reason, const SceneCapture::LeafView& a_leaf)
	{
		return ShadowOnlyReason(a_reason) && ShadowCasterReject(a_leaf) == ShadowReject::None;
	}

	/** @brief Without the per-frame checks. a_rootAdmitted: it hangs under its contribution's class root, so no property flag is needed. */
	Ineligible Static(const SceneCapture::LeafView& a_leaf, LightingDescriptors* a_descriptors, const AccumulatedPass* a_accumulated = nullptr,
		bool a_rootAdmitted = false);
	/** @brief It has no triangles, or a material alpha of 0, for which GetRenderPasses registers no pass. */
	inline bool EmptyLayer(const SceneCapture::LeafView& a_leaf)
	{
		if (a_leaf.geometry && !a_leaf.geometry->Layer())
			return true;
		const auto* layer = SceneCapture::LeafView::Lighting(a_leaf.layer);
		return layer && layer->materialAlpha <= 0.0f;
	}
	/** @brief Drawn as decal group 3. */
	Ineligible Layer(const SceneCapture::LeafView& a_leaf, LightingDescriptors* a_descriptors, const AccumulatedPass* a_accumulated);

	struct EntryVerdict
	{
		bool record = false;                   // it holds an object slot
		bool classified = false;               // Tracked::candidateFrame != 0
		Ineligible reason = Ineligible::None;  // Tracked::candidateReason
	};

	inline constexpr std::uint8_t kEntryNotOurs = 0, kEntryMember = 1, kEntryHiddenStatic = 2;

	/** @brief A hidden leaf whose hidden bit changes only by events. An actor's parts change it through the behaviour graph instead. */
	inline bool HiddenStatic(const SceneCapture::LeafView& a_leaf) { return !(a_leaf.node && Extensions::OwnerClassOf(*a_leaf.node).everyFrame); }

	/** @brief DCLF draws the geometry or no cascade does, so its scene entry can be a candidate. a_leaf() is called only where a rule reads it. */
	template <class Leaf>
	bool Candidate(const EntryVerdict& a_entry, bool a_switchNodes, Leaf&& a_leaf)
	{
		if (a_entry.record)
			return true;
		if (!a_entry.classified)
			return false;
		// The answer must hold for a frame or two. An actor's hidden part's does not: the behaviour graph can show it during Main::Draw, as it does
		// a shield.
		switch (a_entry.reason) {
		case Ineligible::NotLightingShader:  // no class but Lighting casts into the cascades
		case Ineligible::AlphaBlend:         // the caster rule: no pass for an alpha-blended property
			return true;
		case Ineligible::Hidden:  // app-culled, so no view draws it
			return HiddenStatic(a_leaf());
		case Ineligible::Switch:  // an unselected child: only the selected one is drawn
			return a_switchNodes;
		default:
			// A property no shadow view takes, such as refraction.
			return CastsNoShadow(a_leaf());
		}
	}

	/**
	 * @brief Whether a refusal leaves an object undrawn until it changes. Hidden, unselected and loading ones are drawn again by themselves,
	 * other shaders' objects are their own families', and an empty overlay shows nothing.
	 */
	inline bool LastingReason(Ineligible a_reason)
	{
		switch (a_reason) {
		case Ineligible::None:
		case Ineligible::Hidden:
		case Ineligible::Switch:
		case Ineligible::NoRendererData:
		case Ineligible::NotLightingShader:
		case Ineligible::WaterVariant:
		case Ineligible::EmptyOverlay:
			return false;
		default:
			return true;
		}
	}

	/** @brief Only a main-pass table object whose main pass the synthetic pass reproduces lets DCLF own its scene entry. */
	bool Owned(const EntryVerdict& a_entry, const SceneCapture::LeafView& a_leaf);

	/** @brief A hidden static's unhiding is an event that changes this verdict, so its entry is planned again. */
	template <class Leaf>
	std::uint8_t OwnVerdict(const EntryVerdict& a_entry, Leaf&& a_leaf)
	{
		if (a_entry.record && a_entry.classified && a_entry.reason == Ineligible::None && Owned(a_entry, a_leaf()))
			return kEntryMember;
		return a_entry.classified && a_entry.reason == Ineligible::Hidden && HiddenStatic(a_leaf()) ? kEntryHiddenStatic : kEntryNotOurs;
	}
}
