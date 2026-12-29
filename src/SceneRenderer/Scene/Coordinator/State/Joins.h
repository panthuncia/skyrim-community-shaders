#pragma once

#include "SceneRenderer/EngineAccess/Capture/SceneCapture.h"
#include "SceneRenderer/Scene/Model/Records.h"
#include "SceneRenderer/Shading/LightingDescriptors.h"

// The pass's membership passes, the bind queue and its evaluations, and the patches they make.

namespace SceneRenderer::Scene
{
	struct CoordinatorJoins
	{
		ankerl::unordered_dense::map<const RE::BSGeometry*, AccumulatedPass> accumulatedPasses;
		ankerl::unordered_dense::map<const RE::BSGeometry*, AccumulatedPass> accumulatedLayerPasses;
		// Settled fades' pipelines asked for ahead of their rebind. The pipeline lane builds a key once, so each is asked for once per table set.
		ankerl::unordered_dense::set<PipelineKey, PipelineKeyHash> settledAsked;
		// Values only, so nothing is dereferenced when it is applied.
		struct AccumulatePatch
		{
			std::uint32_t object = 0, material = 0, pipeline = 0, flags = 0;
			std::uint32_t featureBits = 0;
			float fadeDistance = 0.0f;
			ObjectAncestorValue ancestorValue{};
			bool projectedUV = false, landBlend = false;
			std::uint64_t decalKey = 0;
		};
		/** @brief Pure. The merge stores the results in queue order. */
		struct JoinPre
		{
			enum class Kind : std::uint8_t
			{
				Skip,    // not a record to bind, such as a free, shadow only or rejected one
				Kept,    // a member whose binding stands
				Failed,  // no membership pass
				Pass,    // joined by BindObjects
			};
			Kind kind = Kind::Skip;
			RE::BSGeometry* geometry = nullptr;
			bool layer = false;
			SceneCapture::LeafView leaf;
			MembershipDerived derived;  // the pass's cache entry
			AccumulatedPass pass;
		};
		/** @brief Pure. The merge does the derivation cache's slots. */
		struct JoinResult
		{
			enum class Kind : std::uint8_t
			{
				Skip,      // the mirror's property is not the held one: a swap not applied yet
				Rejected,  // a verdict of this frame leaves it without bindings
				Joined,
			};
			Kind kind = Kind::Skip;
			SceneCapture::LeafView leaf;
			RE::BSShaderProperty* property = nullptr;        // the entry's
			const RE::BSShaderMaterial* material = nullptr;  // a witness, and the material slot's key
			std::uint64_t flags = 0;                         // of the property record, a witness
			bool alphaBelowOne = false;
			std::uint32_t alphaState = 0;  // 0 for a layer, whose draws apply no alpha property
			std::uint32_t geometrySlot = 0;
			bool derivedWitness = false;
			bool classified = false;  // descriptors, key and static flags are this join's
			Ineligible reason = Ineligible::None;
			LightingDescriptors descriptors;
			PipelineKey key{};
			std::uint32_t staticFlags = 0;
			std::uint32_t featureBits = 0;  // made with the static flags
			bool ancestorSet = false;       // taken again, since the ancestor map moved
			std::int32_t ancestorValue = -1;
		};
		std::vector<JoinPre> joinPres;
		std::vector<JoinResult> joinResults;
		// Bound by the joins and kept as residents.
		std::vector<std::uint32_t> bindQueue;
		std::vector<std::uint8_t> materialMember;  // per slot: a resident was bound to it (diagnostic)
		std::uint32_t membershipWitness = ~0u;     // MembershipWitness at the residents' binding
		std::vector<std::uint32_t> bindRetry;      // waited for a material, bound by the next joins
	};
}
