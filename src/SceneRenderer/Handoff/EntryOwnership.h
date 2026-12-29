#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <ankerl/unordered_dense.h>

#include "SceneRenderer/Scene/Channels.h"

namespace SceneRenderer
{
	struct EntryCutPlan;
	struct EntrySpace;
	class SceneMirror;

	/**
	 * @brief The scene entries DCLF draws whole, for which it also produces what the engine's cull of their root would leave on it
	 * (kAccumulated, the fade, the tree update).
	 *
	 * An entry is a reference's root with a plan from the coordinator's mirror. A plan is rejected when a node under the root has an
	 * OnVisible whose effects DCLF does not know. The others are admitted once every member they show is in the frame's set, and own their
	 * root until the entry changes.
	 */
	class EntryOwnership
	{
	public:
		static EntryOwnership& Get();

		/** @brief Reads the engine's OnVisible slots the plans are judged by. Main thread, before DCLF's threads start. */
		void Install();
		bool Installed() const { return installed; }

		/** @brief The game half, as the shadow casters are selected. Follows the frame's candidates and switches and admits entries. */
		void Update();
		/** @brief Main thread at Main::Update's entry, where no animation job reads the flags. Writes the owned roots' kAccumulated. */
		void AtUpdateEntry();
		/** @brief Main thread, at the world's end. Every owned root leaves, and the observers let go of what they hold for them. */
		void LeaveWorld();
		/** @brief The World rows' end (Holders::EndOrder::EntryOwnership). Observers' rows name it too. */
		static void EndWorld() { Get().LeaveWorld(); }
		/** @brief Game side. */
		std::size_t OwnedRootCount() const { return ownedRoots.size(); }
		/** @brief The game half, on install: checks the joined members' entries for admission. */
		void NoteJoined(const std::vector<const RE::BSGeometry*>& a_joined);
		/**
		 * @brief Coordinator thread. The entry's plan from a walk of a_mirror's records under a_root. a_geometry gives a geometry's object
		 * slot and own verdict. Null before Install.
		 */
		std::shared_ptr<const EntryCutPlan> PlanFromMirror(const SceneMirror& a_mirror, const RE::NiAVObject* a_root,
			const std::function<std::pair<std::int32_t, std::uint8_t>(const RE::BSGeometry*)>& a_geometry) const;

		/** @brief A report window's counters. */
		struct Counters
		{
			std::uint64_t frames = 0, updatedFrames = 0;
			// Plans taken from the candidates, and those rejected for a node without a record in the mirror.
			std::uint64_t plans = 0, plansUnrecorded = 0;
			std::uint64_t admitted = 0, compactions = 0;
			std::uint64_t switchesReadWhole = 0, switchEntriesRead = 0;
			std::int64_t ticks = 0;
			struct Rejection
			{
				const char* reason = nullptr;
				std::uint64_t entries = 0;
				std::string first;  // the first such root's name
			};
			std::uint64_t entries = 0, owned = 0, waiting = 0;
			std::vector<Rejection> rejected;  // most entries first
		};
		/** @brief Any thread. The last window's counters, or null before one ended. Asks the next update to end another. */
		std::shared_ptr<const Counters> TakeCounters();

	private:
		EntryOwnership() = default;

		/** @brief The selected child index at AE's offset, which CommonLib has wrong. */
		static std::int32_t SwitchIndex(const RE::NiSwitchNode* a_switch);
		bool PathSelected(const auto& a_member) const
		{
			for (std::uint32_t w = a_member.switchBegin; w < a_member.switchEnd; ++w)
				if (SwitchIndex(cut.switchPaths[w].first) != cut.switchPaths[w].second)
					return false;
			return true;
		}
		/** @brief Whether the member is not hidden up to the root and every switch above it selects its path. */
		bool MemberShown(std::uint32_t a_m, const RE::NiAVObject* a_root) const;
		/** @brief A set hash of an entry's DCLF members in the current snapshot. */
		std::uint64_t MemberSignature(std::uint32_t a_e) const;
		static bool MemberDrawable(std::int32_t a_object);
		void RefreshLive(std::uint32_t a_e);
		/** @brief Brings the entries up to a_candidates. Changed entries are let go and take the snapshot's plans. */
		void SyncCut(const std::shared_ptr<const EntrySpace>& a_candidates, std::span<const std::uint32_t> a_changed);
		void SplicePlan(std::uint32_t a_e, const EntryCutPlan& a_plan);
		/** @brief Repacks the member and switch pools without the let-go ranges. */
		void CompactCut();
		/** @brief Admits entries. One with an untracked member waits a frame, since its geometry may be released. */
		void RunAdmission();

		enum class EntryPlan : std::uint8_t
		{
			Plain,     // no node under it needs OnVisible
			FadeRoot,  // the root is exactly a BSFadeNode, so DCLF runs its fade update
			LeafRoot,  // a BSLeafAnimNode: its LOD step, then the fade update
			TreeRoot,  // a BSTreeNode: height test, leaf node update and LOD fix-up
			Rejected,
		};

		bool installed = false;
		std::uintptr_t geometryOnVisible = 0;  // vtable slot 0x34, read from BSTriShape's vtable
		/** @brief OnVisibles (slot 0x34) whose effects DCLF makes itself or does not need, read from vtables at Install. */
		struct WideOnVisible
		{
			std::uintptr_t node = 0, engineNode = 0, multiBound = 0, switchNode = 0, billboard = 0, ordered = 0, dynamic = 0, subIndex = 0, segmented = 0;
		};
		WideOnVisible wideOnVisible;

		struct Cut
		{
			std::shared_ptr<const EntrySpace> candidates;
			std::vector<EntryPlan> plans;
			struct Member
			{
				const RE::BSGeometry* geometry = nullptr;
				bool ours = false;         // DCLF draws it in the main view
				std::int32_t object = -1;  // its object slot, -1 for none
				// The switches above it. Shown only while each selects this path.
				std::uint32_t switchBegin = 0, switchEnd = 0;
			};
			std::vector<std::pair<const RE::NiSwitchNode*, std::int32_t>> switchPaths;
			// Per entry, its ranges in switches and members.
			std::vector<std::uint32_t> switchBegin, switchEnd;
			std::vector<const RE::NiSwitchNode*> switches;
			std::vector<std::uint32_t> memberBegin, memberEnd;
			std::vector<Member> members;
			// Whether every switch above the member selects its path, kept current by switch events.
			std::vector<std::uint8_t> memberLive;
			ankerl::unordered_dense::map<const RE::NiAVObject*, std::uint32_t> switchEntry;
			std::vector<const RE::NiAVObject*> roots;
			std::vector<std::uint8_t> admitted;
			std::vector<const char*> rejectReason;
			// A root whose members changed is admitted again only once the new ones are drawn.
			ankerl::unordered_dense::map<const RE::NiAVObject*, std::uint64_t> admittedRoots;
			std::vector<std::uint32_t> pendingAdmission;
			std::size_t garbage = 0;  // members of let-go ranges
		};
		Cut cut;
		std::vector<const RE::NiAVObject*> switchChanges;  // scratch
		bool liveStale = true;                             // a frame skipped the switch changes, so memberLive is read again
		Counters counters;
		std::atomic<bool> countersWanted{ false };
		std::atomic<std::shared_ptr<const Counters>> countersTaken;  // Update stores, TakeCounters takes
		void EndWindow();

		enum : std::uint8_t
		{
			kOwnNone,
			kOwnPlain,
			kOwnFade,  // a fade, leaf or tree root: FadeStateCS and TreeWind follow it
		};
		std::uint8_t OwnStateOf(std::uint32_t a_e) const;
		/** @brief Updates the owned roots and their observers from the changed entries. */
		void SyncRootOwnership();
		std::vector<std::uint8_t> ownState;
		std::vector<const RE::NiAVObject*> ownRoot;
		std::vector<std::uint32_t> ownDirty;
		// No engine cull writes these roots' kAccumulated, so AtUpdateEntry does.
		ankerl::unordered_dense::set<const void*> ownedRoots;
		// The owned fade roots, which the coordinator takes whole.
		std::vector<const void*> ownedFadeRoots;
		ankerl::unordered_dense::map<const void*, std::uint32_t> ownedFadeRootPosition;
	};
}
