#pragma once

#include "SceneRenderer/Gpu/Pipelines/DrawPipelines.h"
#include "SceneRenderer/Scene/Model/Publication.h"
#include "SceneRenderer/Scene/Model/SceneSet.h"
#include "SceneRenderer/Settings/Toggles.h"

// The DCLF set and the claims: the waiting slots, the commit's queue and decision, and the claims pool.

namespace SceneRenderer::Scene
{
	struct CoordinatorSet
	{
		LogCursor setCommitCursor;
		// Bound slots waiting for readiness, read again when a source moved.
		std::vector<std::uint32_t> setWaiting;
		std::vector<std::uint8_t> setWaitingMark;
		std::vector<std::uint32_t> setQueue;
		std::vector<std::uint8_t> setQueueMark;
		std::vector<std::uint8_t> setLacking;            // per slot: occluder and reflection phases it takes part in without being a member
		std::array<std::uint32_t, 3> setLackingCount{};  // per occlusion map, then the reflection
		std::vector<std::uint8_t> setPartialMark;        // per slot: out of the set with some phases ready
		std::uint32_t setPartialCount = 0;
		// The last commit's decision, for the next ApplySet.
		std::vector<std::uint8_t> setPhasesNext, setLackingNext;
		std::vector<std::pair<std::uint32_t, const RE::BSGeometry*>> setApply;
		std::vector<const RE::BSGeometry*> setGeometryNext;
		std::vector<std::uint32_t> setApplyMark;  // per slot: its index in setApply + 1, or 0
		std::uint32_t setCommitFrame = 0;
		std::uint32_t setCommitToggles = 0;  // of the last commit
		ToggleSet setCommitToggleSet{};
		std::vector<std::uint8_t> setPhasesApplied;
		std::vector<const RE::BSGeometry*> setGeometryApplied;
		LogCursor claimCheckCursor;
		std::uint32_t claimCheckLookups = 0;  // development builds: Lookups::generation at the last check
		// Claims whose tables do not draw them. A defect.
		std::uint64_t undrawnClaims = 0;
		std::string undrawnFirst;
		std::vector<const RE::BSGeometry*> setGeometry;  // per slot: the geometry a base is published under
		ankerl::unordered_dense::map<const RE::BSGeometry*, std::uint32_t> setMemberSlot;
		LogCursor setCursor;
		static constexpr std::uint32_t kWaitSources = 4;
		static constexpr std::uint8_t kWaitLookups = 1, kWaitShadow = 2, kWaitConstants = 4, kWaitFit = 8;
		static constexpr std::uint8_t kWaitOther = 16;  // any source retakes it
		std::array<std::uint64_t, kWaitSources> setReadiness{ ~0ull, ~0ull, ~0ull, ~0ull };
		// Held so no other catalog can take its address.
		std::shared_ptr<const PipelineCatalog> setReadinessCatalog;
		std::vector<std::uint8_t> setWaitCause;
		std::vector<std::uint8_t> setWaitWhy;      // per slot: the first WaitReason of its last wait
		std::uint64_t setShadowModes = ~0ull;      // the modes and states caster readiness was last taken under
		std::uint32_t setPhaseMask = ~0u;          // at the last commit
		std::shared_ptr<SetSnapshot> setBuilding;  // the next publication's, kept current by each commit
		EventLog<const RE::BSGeometry*> setPhaseLog;
		// Pooled like the tables. The phase log brings a free one up to date, or it is copied whole.
		struct ClaimsTraits
		{
			using Payload = LogCursor;  // into setPhaseLog
			using Spare = org::async::ReplaySpare;
		};
		org::async::ReplayPool<SetSnapshot, ClaimsTraits> claimsPool;
		std::size_t claimsPublished = ~std::size_t(0);
		bool claimsFresh = false;      // made by this publication. One shared from the last is never written
		bool setSnapshotDirty = true;  // setBuilding changed since
		using PendingMap = ankerl::unordered_dense::map<const RE::BSGeometry*, std::uint8_t>;
		PendingMap setPending;
		bool setPendingDirty = true;
		// Face shapes that wait for the head snapshot their component promised (Resolution::Waiting), claimed but not drawn meanwhile.
		ankerl::unordered_dense::set<const RE::BSGeometry*> streamWaiting;
		bool setPendingChanged = false;
		struct SlotDecision
		{
			std::uint8_t phases = 0;  // every phase it takes part in once ready for all, else 0
			bool wait = false;
			bool partial = false;
			std::array<WaitReason, 8> whys{};
			std::uint8_t whyCount = 0;
		};
	};
}
