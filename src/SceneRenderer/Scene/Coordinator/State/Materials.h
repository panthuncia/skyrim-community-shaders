#pragma once

#include <optional>

#include "SceneRenderer/EngineAccess/Capture/ChangeOrder.h"
#include "SceneRenderer/Shading/MaterialPort.h"
#include "SceneRenderer/Shading/MaterialWrites.h"

// The held material captures, their evaluations, and the signatures' applications.

namespace SceneRenderer::Scene
{
	struct CoordinatorMaterials
	{
		/** @brief The newest capture, held while a mirror property names the material (LetGoUnnamedMaterials). */
		struct HeldMaterial
		{
			std::unique_ptr<MaterialPort::HeldSnapshot> held;
			bool listed = false;  // on materialsCaptured
		};
		ankerl::unordered_dense::map<const RE::BSShaderMaterial*, HeldMaterial> materialSnapshots;
		// Let go once every event numbered before their captures is applied.
		ankerl::unordered_dense::set<const RE::BSShaderMaterial*> materialsUnnamed;
		std::uint64_t materialCaptureFloor = 0;                                // every capture numbered below it was taken
		ChangeOrder::LateValues<MaterialWrites::TextureLoaded> textureLoaded;  // kept while an older capture may still come
		struct MaterialSnapshotStats
		{
			std::uint64_t captured = 0, replaced = 0, stale = 0, aged = 0, made = 0, uncovered = 0, missing = 0;
			std::uint64_t deduped = 0, transformsOnly = 0, relisted = 0;
			std::uint64_t fieldsMoved = 0;
			std::array<std::uint32_t, MaterialPort::kMaxMaterialBytes / 4> wordMoved{};
			const void* fieldsMovedVtable = nullptr;
			std::array<std::pair<const void*, std::uint32_t>, 8> fieldsMovedBy{};  // by vtable, the first eight seen
		} materialSnapshotStats;
		struct MaterialEvaluation
		{
			enum class Outcome : std::uint8_t
			{
				Made,
				Retry,      // an input the frame lacks yet, such as Advanced Skin's textures
				Uncovered,  // a class the port does not cover
			};
			MaterialRecord record;
			Outcome outcome = Outcome::Made;
			bool same = false;  // equal to the slot's record
		};
		static constexpr std::uint32_t kNoMaterialSlot = ~0u;
		struct MaterialRewriteItem
		{
			const RE::BSShaderMaterial* material = nullptr;
			const MaterialPort::MaterialSnapshot* snapshot = nullptr;
			std::uint32_t slot = 0;
		};
		std::vector<MaterialRewriteItem> materialRewriteItems;
		std::vector<MaterialEvaluation> materialRewriteResults;
		// A (material, pass) that joins key and no slot holds, evaluated once before the merges.
		struct JoinMaterialItem
		{
			const RE::BSShaderMaterial* material = nullptr;
			const MaterialPort::MaterialSnapshot* snapshot = nullptr;
			std::uint32_t pass = 0;
		};
		std::vector<JoinMaterialItem> joinMaterialItems;
		std::vector<MaterialEvaluation> joinMaterialResults;
		ankerl::unordered_dense::map<std::pair<const RE::BSShaderMaterial*, std::uint32_t>, std::uint32_t> joinMaterialPrepared;
		// Written in place by chunks over disjoint slots, then versioned in order.
		struct MaterialApplyItem
		{
			std::uint32_t slot = 0;
			std::uint8_t changed = 0;  // bit 0: the record (its textures), bit 1: frame floats
		};
		std::vector<MaterialApplyItem> materialApplyItems;
		// Kept for a retry when an Advanced Skin key is not set up yet.
		std::vector<const RE::BSShaderMaterial*> materialsCaptured;
		std::vector<const RE::BSShaderMaterial*> materialRewritesPending;
		// A contributor may write any part of a record, so a change evaluates every one again.
		std::optional<Extensions::MaterialContributorWitness> contributorWitness;
		struct MaterialSignature
		{
			std::vector<std::uint32_t> slots;      // dropped as the list is walked
			MaterialPort::MaterialSnapshot probe;  // a capture of one of its materials, as pure data
			std::uint32_t probePass = 0;
			bool probeValid = false;
			bool probeFailed = false;  // an Advanced Skin key was not set up: the next slot noted replaces it
			MaterialRecord applied;    // the frame components last written
			bool appliedValid = false;
		};
		ankerl::unordered_dense::map<std::uint32_t, MaterialSignature> materialSignatures;
		/** @brief What every applied signature was last evaluated against. */
		struct SignatureWitness
		{
			std::optional<MaterialPort::FrameComponentsWitness> applied;
			std::uint64_t passes = 0, moved = 0, held = 0;
		} signatureWitness;
		std::vector<std::uint32_t> materialSignatureListed;  // per slot: its signature + 1, 0 when unlisted
		struct MaterialRecordStats
		{
			std::uint64_t passes = 0, captured = 0, rewritten = 0, retried = 0, uncovered = 0, samples = 0, applications = 0, slotsApplied = 0,
						  transformsWatched = 0;
			std::uint64_t evaluationsPooled = 0, poolRounds = 0, joinPrepared = 0, joinInline = 0,
						  appliedPooled = 0;
		} materialRecordStats;
		std::uint32_t materialReportWindow = ~0u;  // sceneFrame / Reports::Interval() when the material lines were last printed
		// Joined materials without a capture, each counted once as a miss until one arrives.
		ankerl::unordered_dense::set<const RE::BSShaderMaterial*> materialMissNoted;
		// Joins whose material the port did not cover, such as a face material still without its tint map. The material's next capture with
		// other fields binds them again.
		ankerl::unordered_dense::map<const RE::BSShaderMaterial*, std::vector<std::uint32_t>> materialUncoveredJoins;
	};
}
