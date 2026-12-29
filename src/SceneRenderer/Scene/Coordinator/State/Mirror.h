#pragma once

#include "SceneRenderer/Scene/Model/SceneMirror.h"

// The scene mirror, its read counters, and the batch's pins.

namespace SceneRenderer::Scene
{
	struct CoordinatorMirror
	{
		enum class MirrorRead : std::uint8_t
		{
			CategoryNode,
			Subtree,
			SwitchEvent,
			NodeEvent,
			HiddenChain,
			MoveKey,
			SunEntry,
			Reference,  // the mirror's walk found a geometry without a pin
			kCount
		};
		static constexpr std::array<const char*, static_cast<std::size_t>(MirrorRead::kCount)> kMirrorReadNames{ "category node", "subtree", "switch event", "node event",
			"hidden chain", "move key", "sun entry", "unpinned geometry" };
		struct MirrorReadStats
		{
			std::array<std::uint64_t, static_cast<std::size_t>(MirrorRead::kCount)> reads{}, unmirrored{};
		};
		mutable MirrorReadStats mirrorReads;
		static inline thread_local MirrorReadStats* mirrorReadSink = nullptr;
		std::vector<SceneMirror::Prepared> mirrorPreps;
		static constexpr std::size_t kMirrorFanoutRecords = 256;
		/** @brief Valid while the batch is applied. */
		ankerl::unordered_dense::map<const void*, RE::NiRefObject*> batchPins;
		// A pin of every object the mirror records that an attach or a leaf update brought, released only when the mirror lets go of the record, so
		// a key cannot name a newer object at the same address. The category walks take their references from here, since a cell's content
		// attaches before its nodes join the category set, and the worldspace's LOD stays attached over a world's end.
		ankerl::unordered_dense::map<const void*, RE::NiPointer<RE::NiRefObject>> recordPins;
		// Held from the attach's pin until the mirror lets go of the record (ListSwitchCatchUps).
		ankerl::unordered_dense::map<const void*, RE::NiPointer<RE::NiAVObject>> worldSwitches;
		// Open while TrackAppearedCategories walks, the only reader of the record pins through PinOf. Elsewhere only the batch's own pins rule
		// out that a key names an object that has since moved.
		bool categoryWalkOpen = false;
		struct ReferenceStats
		{
			std::uint64_t pins = 0, pinned = 0, refused = 0;
			std::uint64_t recordPins = 0;
			std::uint64_t properties = 0, propertiesRefused = 0;  // held anew, and refused without a pin
			std::uint64_t fadeNodes = 0, fadeNodesRefused = 0;    // the same
			std::uint64_t fadeNodesFromRoots = 0;
			std::uint64_t fadeNodesOffChain = 0, fadeNodesMissing = 0;  // without either: off its mirror chain, and on it (a pin is missing)
			std::uint32_t fadeNodeNamed = 0;
			std::string fadeNodeFirst;
			std::uint64_t fadeRootsUnowned = 0;  // left unlisted without their entry's reference
			std::string firstPropertyRefused;
		} referenceStats;
		struct LeafStats
		{
			std::uint64_t missing = 0, rescheduled = 0;
		} leafStats;
		struct RecordFollowStats
		{
			std::uint64_t records = 0, followed = 0;
		} recordFollowStats;
		/** @brief Waits for the parent's record (ResolveUnparented). */
		struct Unparented
		{
			RE::NiPointer<RE::NiAVObject> root;
			const void* parent = nullptr;
			std::vector<const void*> ancestors;
			std::uint64_t sequence = 0, round = 0;
		};
		std::vector<Unparented> unparented;
		SceneMirror mirror;
	};
}
