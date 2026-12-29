#pragma once

// The frame state both halves read, the per-frame set, and the evaluation rounds' results and counters.

#include "SceneRenderer/Extensions/ClassifyInputs.h"
#include "SceneRenderer/Scene/Coordinator/State/Mirror.h"
#include "SceneRenderer/Scene/Coordinator/State/Timing.h"
#include "SceneRenderer/Scene/Coordinator/State/Tracked.h"
#include "SceneRenderer/Shading/FrameGlobals.h"
#include "SceneRenderer/Shading/LightingDescriptors.h"
#include "Snapshot/Holders.h"

namespace SceneRenderer::Scene
{
	struct CoordinatorWalk
	{
		// They are walked once per frame input.
		std::uint32_t perFrameFrame = ~0u;
		bool perFrameWalked = true;
		// Read once by the walk, so the joins agree with it.
		bool sceneBuilt = false;  // the walk ran
		bool frameInterior = false;
		std::array<std::uint32_t, 4> frameDecalBias{};
		/** @brief Bindings that may hold a decal bias mode. A view's forward decals carry only the forward flag. */
		static constexpr std::uint32_t kDecalBindings = kObjectDecal | kObjectForward;
		/** @brief frameDecalBias in one value. */
		std::uint32_t DecalBiasWitness() const { return frameDecalBias[1] | (frameDecalBias[2] << 8) | (frameDecalBias[3] << 16); }
		enum PerFrameTrait : std::uint32_t
		{
			kTraitEntryClass = 1u << 0,  // a per-frame entry class's, such as a face shape
			kTraitOwnerClass = 1u << 1,  // a per-frame owner class's, such as an actor (EntryClassContribution::everyFrame)
			kTraitSkin = 1u << 2,
			kTraitAnimatedShading = 1u << 3,  // a controller on its shader or alpha property. Events name its shading
			kTraitMoves = 1u << 4,            // a controller or non-fixed rigid body on its chain, or a geometry type contribution's mover
			kTraitRootMoves = 1u << 5,        // RootMoves
		};
		static constexpr std::size_t kFanoutGrain = 64;
		static constexpr std::size_t kFanoutMinEntries = 128;
		/** @brief Merged in chunk order, so first-named strings match the serial walk. */
		struct EvalCounters
		{
			std::array<std::uint32_t, static_cast<std::size_t>(Ineligible::Count)> ineligible{};
			std::array<std::uint32_t, 64> techniqueRejects{};
			std::array<std::uint32_t, 16> notTriShapeByType{};  // by the geometry's type byte (+0x150)
			std::uint32_t rootAdmitted = 0;
			std::uint64_t leafMissing = 0;
			std::array<double, static_cast<std::size_t>(BuildPart::Count)> partMs{};
			std::array<double, static_cast<std::size_t>(EvaluateKind::Count)> evaluateKindMs{};
			CoordinatorMirror::MirrorReadStats mirror;
			ankerl::unordered_dense::map<const RE::NiAVObject*, bool> rootMotion;  // RootMovesNow's answers
		};
		struct TrackedDelta
		{
			bool entryClassSet = false;
			Api::EntryClass entryClass = Api::EntryClass::None;
			bool ownerSet = false;
			Extensions::OwnerClassRule owner;
			bool candidateSet = false;  // classified, or its frame verdict changed
			std::uint32_t candidateFrame = 0;
			Ineligible candidateReason = Ineligible::None;
		};
		/** @brief Made from the frozen mirror, the entry's own Tracked and the pass snapshot alone. */
		struct EvalResult
		{
			enum class Write : std::uint8_t
			{
				None,
				NoLeaf,
				Rejected,
				Record,
			};
			EvaluateKind kind = EvaluateKind::Event;
			bool light = false;
			bool lightRecorded = false;
			bool lightSkin = false;
			std::uint32_t skinRows = 0;
			Write write = Write::None;
			TrackedDelta delta;
			SceneCapture::LeafView leaf;
			Ineligible reason = Ineligible::None;
			bool shadowOnly = false;
			bool focusOnly = false;   // a hidden actor part that only focus views draw (kObjectFocusOnly)
			bool entryTaken = false;  // a taken entry class's, which the merge resolves (ComponentsResolve)
			std::uint16_t drawnRanges = 0;
			bool lodChain = false;
			bool mapHidden = false;          // kObjectMapHidden
			std::uint32_t boneRows = 0;      // 0 without a palette that fits
			std::uint32_t particleRows = 0;  // its block's, for a particle member
			std::uint8_t shadowReject = 0;
			std::uint32_t shadowTechnique = 0;
			const RE::BSShaderMaterial* shadowMaterial = nullptr;  // for the alpha-tested techniques' diffuse
			ID3D11ShaderResourceView* shadowDiffuse = nullptr;
			std::array<std::uint32_t, kOcclusionViews> occlusion{};
			bool classified = false;
			std::uint32_t traits = 0;
			bool mayRecord = false;
			const RE::NiAVObject* rootCandidate = nullptr;
			bool rootMovesNow = false;
			const void* moveKey = nullptr;
			const void* moveKeyOuter = nullptr;
		};
		/** @brief What a pass's evaluations read in place of the live toggles and classify inputs. */
		struct PassSnapshot
		{
			ToggleSet toggles;
			Extensions::ClassifyInputSet inputs;
		};
		PassSnapshot passSnapshot;
		std::shared_ptr<const FrameGlobals> passGlobals;
		std::vector<EvalResult> evalResults;
		std::vector<EvalCounters> evalCounters;
		struct FanoutStats
		{
			std::uint64_t rounds = 0, parallelRounds = 0, entries = 0, parallelEntries = 0, chunks = 0;
			std::uint64_t joinRounds = 0, joinParallelRounds = 0, joinEntries = 0;
			std::uint64_t lightMissed = 0;  // rewritten in full at the merge
			std::uint64_t subtreeRounds = 0, subtreeParallelRounds = 0, subtreeRoots = 0, subtreeParallelRoots = 0, subtreeGeometries = 0;
			double subtreePrepareMs = 0.0, subtreeMergeMs = 0.0;
		} fanoutStats;
		bool fullEvaluation = true;  // after a reset, a load or a live toggle
		std::uint32_t walkSerial = 0;
		/** @brief Its addresses are trusted only while trackedLayout equals perFrameLayout. */
		struct PerFrameItem
		{
			RE::BSGeometry* geometry = nullptr;
			CoordinatorTracked::Tracked* tracked = nullptr;
		};
		std::vector<PerFrameItem> perFrameSet;
		std::uint64_t trackedLayout = 0;
		std::uint64_t perFrameLayout = ~0ull;
		std::uint32_t validatedFrame = ~0u;  // the pass that ran the validation slice
		std::vector<RE::BSGeometry*> pendingEvaluation;
		std::array<std::uint32_t, static_cast<std::size_t>(Ineligible::Count)> buckets{};
		struct DeltaStats
		{
			std::uint32_t walks = 0, full = 0;
			std::uint64_t evaluated = 0, perFrame = 0, pending = 0, property = 0, node = 0, roots = 0, geometryDirty = 0, restored = 0, moved = 0, kept = 0;
			std::uint64_t propertyEvents = 0, nodeEvents = 0;
			std::uint64_t switchChanges = 0, switchCatchUps = 0, switchReclassified = 0;
			std::uint64_t live = 0;
			std::uint32_t evaluatedMax = 0;
		} delta;
	};
}
