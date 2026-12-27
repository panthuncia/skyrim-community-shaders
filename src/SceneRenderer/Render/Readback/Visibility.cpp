// The visibility readback. VisibilityEventsCS reports main-camera visibility changes as GPU events.
// The depth commit arms and harvests them on the render thread, and a task on DCLF's executor decodes them into verdicts.
// The main thread then writes them as kAccumulated at Main::Update's entry, on the roots DCLF lists and their geometry.
// See dclf-architecture.md, "The visibility events".

#include "RenderGraph/Async/Retirement.h"
#include "RenderGraph/Fatal.h"
#include "SceneRenderer/EngineAccess/EngineReleases.h"
#include "SceneRenderer/EngineAccess/Walkers.h"
#include "SceneRenderer/Gpu/ScenePublish.h"
#include "SceneRenderer/Render/Direct/Cull.h"
#include "SceneRenderer/Render/Internal.h"
#include "SceneRenderer/Scene/Coordinator/EntrySpaceTable.h"
#include "Snapshot/EngineReads.h"
#include "Utils/AtomicStats.h"
#include "Utils/Zones.h"
#include <OpenRenderGraph/Host/HostAccess.h>
#include <bit>

namespace SceneRenderer
{
	using namespace Draws;

	namespace
	{
		using Readback = VisibilityReadback;

		// Lock-free stack of CPU batches. Any thread pushes, and the frame start takes it whole.
		org::runtime::IntrusiveStack<Readback::Batch, &Readback::Batch::next, org::runtime::QueueTeardown::Leak> cpuVisibility;

		inline constexpr std::uint32_t kUnlisted = ~0u;
		// An object's share in its plain entry.
		inline constexpr std::uint8_t kShareListed = 1, kShareVisible = 2, kShareResidue = 4;

		/** @brief The decode task's state. A pass visits only slots that can have changed, plus the objects those changes reach.
		 * Only a reset, a camera cut or a refresh visits everything. */
		struct VisibilityDecode
		{
			struct Expiry
			{
				std::uint32_t frame = 0;  // the frame it went out of view
				std::uint32_t slot = 0;
				bool root = false;
				bool operator>(const Expiry& a_other) const { return frame > a_other.frame; }
			};
			MarkedList roots, objects, entries;
			std::vector<Expiry> expiries;  // a min-heap by frame
			LogCursor changes;             // tables.changeLog
			std::uint64_t rootEpoch = 0;   // root states' journal epoch the root classes were judged at
			bool rootsHeld = false;
			std::uint32_t cutVisited = 0;                  // the cut whose pass visited everything
			std::uint32_t resetEpoch = 0;                  // the reported words' epoch the verdicts are of
			std::uint32_t startedFrame = 0;                // the frame of the batch the verdicts began again with
			std::uint32_t passedFrame = 0;                 // the newest frame a write pass was made for
			bool restarted = false;                        // the verdicts began again since that pass
			std::shared_ptr<const EntrySpace> candidates;  // the snapshot entryMembers indexes into
			// Per root slot: class as last judged (0 not written, 1 owned, 2 wide), node, and the object slots under it.
			std::vector<std::uint8_t> rootClass;
			std::vector<const void*> rootNode;
			std::vector<std::vector<std::uint32_t>> rootMembers;
			// Per object slot: its root and plain entry with its place in each list, its share in the entry, and its last judged occupant.
			std::vector<std::uint32_t> objectRoot, objectRootAt, objectEntry, objectEntryAt;
			std::vector<std::uint8_t> objectShare;
			std::vector<const void*> objectGeometry;
			ankerl::unordered_dense::map<const void*, std::uint32_t> geometrySlot;
			// Per plain entry: its object slots, and how many count as listed, in view, or engine residue.
			std::vector<std::vector<std::uint32_t>> entryMembers;
			std::vector<std::uint32_t> entryListed, entryVisible, entryResidue;
			// CS_DCLF_STATS counters since the last line.
			std::uint64_t passes = 0, prepareNs = 0, visits = 0, wholePasses = 0;
		};

		/** @brief The decode task's state, made on first use. Only the decode task touches it. */
		VisibilityDecode& DecodeOf(Readback& a_readback)
		{
			if (!a_readback.decodeState)
				a_readback.decodeState = std::make_shared<VisibilityDecode>();
			return *static_cast<VisibilityDecode*>(a_readback.decodeState.get());
		}

		/** @brief Clears the verdicts at a new reset epoch, whose first frame reports everything in view again. */
		void StartAgain(Readback& a_readback, VisibilityDecode& a_decode)
		{
			a_readback.roots.assign(a_readback.roots.size(), {});
			a_readback.objects.assign(a_readback.objects.size(), {});
			a_readback.rootApplied.assign(a_readback.rootApplied.size(), 0u);
			a_readback.objectApplied.assign(a_readback.objectApplied.size(), 0u);
			a_readback.decodedFrame = a_readback.previousDecodedFrame = 0;
			a_decode.expiries.clear();
		}

		/** @brief Judge a_slot again once the window reaches a_frame, the frame it went out of view. */
		void Expire(VisibilityDecode& a_decode, std::uint32_t a_frame, std::uint32_t a_slot, bool a_root)
		{
			a_decode.expiries.push_back({ a_frame, a_slot, a_root });
			std::push_heap(a_decode.expiries.begin(), a_decode.expiries.end(), std::greater<>{});
		}

		/** @brief Applies one batch to the verdicts, against its frame's tables. Each slot it touches is visited. True when they started again. */
		bool Apply(Readback& a_readback, VisibilityDecode& a_decode, const Readback::Batch& a_batch)
		{
			const auto& tables = *a_batch.tables;
			const auto rootList = Extensions::RootListOf(tables);
			const bool reset = a_batch.reset || (a_batch.resetEpoch && a_batch.resetEpoch != a_decode.resetEpoch);
			if (reset) {
				StartAgain(a_readback, a_decode);
				a_decode.startedFrame = a_batch.frame;
			}
			if (a_batch.resetEpoch)
				a_decode.resetEpoch = a_batch.resetEpoch;
			if (a_readback.roots.size() < rootList.rows.size()) {
				a_readback.roots.resize(rootList.rows.size());
				a_readback.rootApplied.resize(rootList.rows.size(), 0u);
			}
			if (a_readback.objects.size() < tables.objects.size()) {
				a_readback.objects.resize(tables.objects.size());
				a_readback.objectApplied.resize(tables.objects.size(), 0u);
			}
			const std::uint32_t frame = a_batch.frame;
			std::uint64_t stale = 0;
			for (const VisibilityEvent& event : a_batch.events) {
				const bool visible = (event.bits & kVisibilityBitVisible) != 0;
				if (event.kind == kVisibilityKindRoot) {
					// Must match its listing in its frame's tables and be no older than the last applied event.
					if (event.slot >= rootList.rows.size() || rootList.rows[event.slot].generation != event.generation || !rootList.nodes[event.slot] ||
						frame < a_readback.rootApplied[event.slot]) {
						++stale;
						continue;
					}
					a_readback.rootApplied[event.slot] = frame;
					auto& root = a_readback.roots[event.slot];
					root.generation = event.generation;
					root.known = (event.bits & kVisibilityBitVerdict) != 0;
					if (root.visible && !visible) {
						root.outFrame = frame;
						Expire(a_decode, frame, event.slot, true);
					}
					root.visible = visible;
					a_decode.roots.Add(event.slot);
				} else {
					// Also for a slot whose object is gone: the event that says so comes once, and the slot's next object starts from it.
					if (event.slot >= tables.objects.size() || frame < a_readback.objectApplied[event.slot]) {
						++stale;
						continue;
					}
					a_readback.objectApplied[event.slot] = frame;
					auto& object = a_readback.objects[event.slot];
					if (object.visible && !visible) {
						object.outFrame = frame;
						Expire(a_decode, frame, event.slot, false);
					}
					object.visible = visible;
					a_decode.objects.Add(event.slot);
				}
			}
			if (frame > a_readback.decodedFrame) {
				a_readback.previousDecodedFrame = a_readback.decodedFrame;
				a_readback.decodedFrame = frame;
			}
			a_readback.batches.fetch_add(1, std::memory_order_relaxed);
			a_readback.events.fetch_add(a_batch.events.size(), std::memory_order_relaxed);
			a_readback.stale.fetch_add(stale, std::memory_order_relaxed);
			return reset;
		}

		struct Pass
		{
			Readback& readback;
			VisibilityDecode& decode;
			const SceneTables& tables;
			const Api::RootListView& rootList;
			const EntrySpace* candidates;
			std::uint32_t entries;  // the candidates' index space
			std::size_t roots, objects;
			std::uint32_t window;  // the older of the last two decoded frames
			bool cutPending, full;
			Readback::Writes& list;
		};

		/** @brief Takes a_slot out of its owner's list. a_of holds each slot's owner and a_at its place there. */
		void Unlist(std::vector<std::vector<std::uint32_t>>& a_lists, std::vector<std::uint32_t>& a_of, std::vector<std::uint32_t>& a_at, std::uint32_t a_slot)
		{
			const std::uint32_t owner = a_of[a_slot];
			if (owner == kUnlisted)
				return;
			auto& list = a_lists[owner];
			const std::uint32_t at = a_at[a_slot];
			list[at] = list.back();
			a_at[list[at]] = at;
			list.pop_back();
			a_of[a_slot] = kUnlisted;
		}

		void List(std::vector<std::vector<std::uint32_t>>& a_lists, std::vector<std::uint32_t>& a_of, std::vector<std::uint32_t>& a_at, std::uint32_t a_slot,
			std::uint32_t a_owner)
		{
			if (a_lists.size() <= a_owner)
				a_lists.resize(std::size_t(a_owner) + 1);
			a_of[a_slot] = a_owner;
			a_at[a_slot] = static_cast<std::uint32_t>(a_lists[a_owner].size());
			a_lists[a_owner].push_back(a_slot);
		}

		void SizeRoots(VisibilityDecode& a_decode, std::size_t a_count)
		{
			if (a_decode.rootClass.size() >= a_count)
				return;
			a_decode.rootClass.resize(a_count, 0u);
			a_decode.rootNode.resize(a_count, nullptr);
			if (a_decode.rootMembers.size() < a_count)
				a_decode.rootMembers.resize(a_count);
		}

		void SizeObjects(VisibilityDecode& a_decode, std::size_t a_count)
		{
			if (a_decode.objectRoot.size() >= a_count)
				return;
			a_decode.objectRoot.resize(a_count, kUnlisted);
			a_decode.objectRootAt.resize(a_count, 0u);
			a_decode.objectEntry.resize(a_count, kUnlisted);
			a_decode.objectEntryAt.resize(a_count, 0u);
			a_decode.objectShare.resize(a_count, 0u);
			a_decode.objectGeometry.resize(a_count, nullptr);
		}

		void SizeEntries(VisibilityDecode& a_decode, std::size_t a_count)
		{
			if (a_decode.entryListed.size() >= a_count)
				return;
			a_decode.entryListed.resize(a_count, 0u);
			a_decode.entryVisible.resize(a_count, 0u);
			a_decode.entryResidue.resize(a_count, 0u);
			if (a_decode.entryMembers.size() < a_count)
				a_decode.entryMembers.resize(a_count);
		}

		/** @brief Sets an object's share in its plain entry. The entry is visited when its counts move. */
		void Share(VisibilityDecode& a_decode, std::uint32_t a_object, std::uint8_t a_share)
		{
			const std::uint8_t previous = a_decode.objectShare[a_object];
			if (previous == a_share)
				return;
			a_decode.objectShare[a_object] = a_share;
			const std::uint32_t entry = a_decode.objectEntry[a_object];
			if (entry == kUnlisted)
				return;
			const auto count = [&](std::uint8_t a_bits, bool a_add) {
				const auto step = [&](std::uint32_t& a_counter) { a_counter = a_add ? a_counter + 1 : a_counter - 1; };
				if (a_bits & kShareListed)
					step(a_decode.entryListed[entry]);
				if (a_bits & kShareVisible)
					step(a_decode.entryVisible[entry]);
				if (a_bits & kShareResidue)
					step(a_decode.entryResidue[entry]);
			};
			count(previous, false);
			count(a_share, true);
			a_decode.entries.Add(entry);
		}

		/** @brief Writes a root slot when it differs from the last ask. A changed class or node visits the objects under it. */
		void JudgeRoot(Pass& a_pass, std::uint32_t a_root)
		{
			auto& readback = a_pass.readback;
			auto& decode = a_pass.decode;
			SizeRoots(decode, std::size_t(a_root) + 1);
			const auto& rootList = a_pass.rootList;
			const void* node = a_root < a_pass.roots ? rootList.nodes[a_root] : nullptr;
			std::uint8_t rootClass = 0;
			if (!node || a_root >= rootList.rows.size()) {
				// Forget the last write so the slot writes again if it returns.
				node = nullptr;
				if (a_root < readback.rootWritten.size())
					readback.rootWritten[a_root] = Readback::kWrittenNone;
			} else {
				const auto& row = rootList.rows[a_root];
				const bool entryOwned = (row.bits & kFadeRootEntryOwned) != 0;
				rootClass = entryOwned ? 1 : 2;
				bool visible = a_pass.cutPending;
				const bool listed = a_root < readback.roots.size() && readback.roots[a_root].generation == row.generation && readback.roots[a_root].known;
				if (!visible)
					visible = !listed || readback.roots[a_root].visible || readback.roots[a_root].outFrame > a_pass.window;
				const std::uint8_t wanted = visible ? Readback::kWrittenSet : Readback::kWrittenClear;
				const std::uint8_t wideBit = entryOwned ? 0 : 1;
				if (a_pass.full || readback.rootWritten[a_root] != wanted || readback.rootWrittenGeneration[a_root] != row.generation ||
					readback.rootWrittenWide[a_root] != wideBit) {
					readback.rootWritten[a_root] = wanted;
					readback.rootWrittenGeneration[a_root] = row.generation;
					readback.rootWrittenWide[a_root] = wideBit;
					a_pass.list.writes.push_back({ const_cast<void*>(node), node, visible, Readback::kWriteRoot, !entryOwned });
				}
			}
			if (rootClass == decode.rootClass[a_root] && node == decode.rootNode[a_root])
				return;
			// Its geometry takes its class. Listing or unlisting a node as a fade root also flips its plain entry's geometry.
			for (const std::uint32_t object : decode.rootMembers[a_root])
				decode.objects.Add(object);
			if (a_pass.candidates)
				for (const void* changed : { decode.rootNode[a_root], node })
					if (const auto it = changed ? a_pass.candidates->entries.find(static_cast<const RE::NiAVObject*>(changed)) : a_pass.candidates->entries.end();
						it != a_pass.candidates->entries.end() && it->second < decode.entryMembers.size())
						for (const std::uint32_t object : decode.entryMembers[it->second])
							decode.objects.Add(object);
			decode.rootClass[a_root] = rootClass;
			decode.rootNode[a_root] = node;
		}

		/** @brief Indexes an object slot's geometry by node and records its place under its root. */
		inline void IndexObject(VisibilityDecode& a_decode, std::uint32_t a_object, RE::BSGeometry* a_geometry, bool a_drawn, std::uint32_t a_root)
		{
			if (a_decode.objectGeometry[a_object] != a_geometry) {
				if (const auto it = a_decode.geometrySlot.find(a_decode.objectGeometry[a_object]); it != a_decode.geometrySlot.end() && it->second == a_object)
					a_decode.geometrySlot.erase(it);
				if (a_geometry)
					a_decode.geometrySlot.insert_or_assign(a_geometry, a_object);
				a_decode.objectGeometry[a_object] = a_geometry;
			}
			if (const std::uint32_t memberOf = a_drawn && a_root != kNoFadeRoot ? a_root : kUnlisted; memberOf != a_decode.objectRoot[a_object]) {
				Unlist(a_decode.rootMembers, a_decode.objectRoot, a_decode.objectRootAt, a_object);
				if (memberOf != kUnlisted) {
					SizeRoots(a_decode, std::size_t(memberOf) + 1);
					List(a_decode.rootMembers, a_decode.objectRoot, a_decode.objectRootAt, a_object, memberOf);
				}
			}
		}

		/** @brief A drawn object's class (1 owned, 2 wide) and the root it writes through. */
		struct ObjectClass
		{
			std::uint8_t objectClass = 0;
			const void* rootNode = nullptr;
			std::uint32_t entry = EntrySpace::kNone, entryOf = kUnlisted;
		};

		inline ObjectClass ClassifyObject(Pass& a_pass, std::uint32_t a_object, RE::BSGeometry* a_geometry, bool a_drawn, std::uint32_t a_root)
		{
			auto& readback = a_pass.readback;
			const auto& decode = a_pass.decode;
			const auto& rootList = a_pass.rootList;
			ObjectClass out;
			const auto* candidates = a_pass.candidates;
			if (a_drawn) {
				if (a_root != kNoFadeRoot && a_root < a_pass.roots && a_root < decode.rootClass.size() && decode.rootClass[a_root]) {
					out.objectClass = decode.rootClass[a_root];
					out.rootNode = rootList.nodes[a_root];
				} else if (a_root == kNoFadeRoot && candidates) {
					if (readback.objectEntryGeometry[a_object] != a_geometry) {
						readback.objectEntryGeometry[a_object] = a_geometry;
						readback.objectEntry[a_object] = EntrySpace::kNone;
						if (const auto it = candidates->geometries.find(a_geometry); it != candidates->geometries.end() && it->second < candidates->geometryEntry.size())
							readback.objectEntry[a_object] = candidates->geometryEntry[it->second];
					}
					out.entry = readback.objectEntry[a_object];
					if (out.entry < a_pass.entries && candidates->entryNodes[out.entry]) {
						out.entryOf = out.entry;
						if (!rootList.Contains(candidates->entryNodes[out.entry])) {
							out.objectClass = 2;
							out.rootNode = candidates->entryNodes[out.entry];
						} else {
							out.entry = EntrySpace::kNone;
						}
					} else {
						out.entry = EntrySpace::kNone;
					}
				}
			}
			return out;
		}

		/** @brief Moves an object slot to its plain entry's list. A move takes its share out first. */
		inline void ListUnderEntry(Pass& a_pass, std::uint32_t a_object, std::uint32_t a_entryOf)
		{
			auto& readback = a_pass.readback;
			auto& decode = a_pass.decode;
			// The cached entry holds only while the object is listed under it.
			if (a_entryOf == kUnlisted && a_object < readback.objectEntryGeometry.size())
				readback.objectEntryGeometry[a_object] = nullptr;
			if (a_entryOf != decode.objectEntry[a_object]) {
				Share(decode, a_object, 0);
				Unlist(decode.entryMembers, decode.objectEntry, decode.objectEntryAt, a_object);
				if (a_entryOf != kUnlisted) {
					SizeEntries(decode, std::size_t(a_entryOf) + 1);
					List(decode.entryMembers, decode.objectEntry, decode.objectEntryAt, a_object, a_entryOf);
				}
			}
		}

		/** @brief Writes an object slot when it differs from the last ask, and lists it under its root and plain entry. */
		void JudgeObject(Pass& a_pass, std::uint32_t a_object)
		{
			auto& readback = a_pass.readback;
			auto& decode = a_pass.decode;
			const auto& tables = a_pass.tables;
			SizeObjects(decode, std::size_t(a_object) + 1);
			const bool held = a_object < a_pass.objects;
			auto* geometry = held ? tables.objectGeometry[a_object] : nullptr;
			const bool drawn = geometry && !tables.IsLayer(a_object);
			const auto& rootList = a_pass.rootList;
			const std::uint32_t root = held ? rootList.RootOf(a_object) : kNoFadeRoot;
			IndexObject(decode, a_object, geometry, drawn, root);
			auto [objectClass, rootNode, entry, entryOf] = ClassifyObject(a_pass, a_object, geometry, drawn, root);
			ListUnderEntry(a_pass, a_object, entryOf);
			// A wide geometry DCLF does not draw in the main view, such as engine residue or shadow-only, gets no verdict.
			// Its bit stays the engine cull's.
			std::uint8_t share = 0;
			if (objectClass == 2 && a_object < tables.objects.size() &&
				(!(tables.objects[a_object].flags & kObjectMember) || (tables.objects[a_object].flags & (kObjectNoBindings | kObjectShadowOnly | kObjectFree)))) {
				if (entry != EntrySpace::kNone)
					share = kShareResidue;
				objectClass = 0;
			}
			if (!objectClass) {
				Share(decode, a_object, share);
				if (a_object < readback.objectWrittenGeometry.size())
					readback.objectWrittenGeometry[a_object] = nullptr;
				return;
			}
			bool visible = a_pass.cutPending;
			if (!visible && a_object < readback.objects.size())
				visible = readback.objects[a_object].visible || readback.objects[a_object].outFrame > a_pass.window;
			if (entry != EntrySpace::kNone)
				share = visible ? kShareListed | kShareVisible : kShareListed;
			Share(decode, a_object, share);
			const std::uint8_t wideBit = objectClass == 2 ? 1 : 0;
			const std::uint8_t wanted = visible ? Readback::kWrittenSet : Readback::kWrittenClear;
			if (!a_pass.full && readback.objectWritten[a_object] == wanted && readback.objectWrittenGeometry[a_object] == geometry &&
				readback.objectWrittenWide[a_object] == wideBit)
				return;
			readback.objectWritten[a_object] = wanted;
			readback.objectWrittenGeometry[a_object] = geometry;
			readback.objectWrittenWide[a_object] = wideBit;
			a_pass.list.writes.push_back({ geometry, rootNode, visible, Readback::kWriteGeometry, wideBit != 0 });
		}

		/** @brief A plain entry root is visible when any counted geometry is, and unwritten while one is engine residue. */
		void JudgeEntry(Pass& a_pass, std::uint32_t a_entry)
		{
			if (a_entry >= a_pass.entries)
				return;
			auto& readback = a_pass.readback;
			const auto& decode = a_pass.decode;
			const bool counted = a_entry < decode.entryListed.size();
			const std::uint32_t listed = counted ? decode.entryListed[a_entry] : 0u, inView = counted ? decode.entryVisible[a_entry] : 0u;
			if (!listed || (counted && decode.entryResidue[a_entry])) {
				readback.entryWritten[a_entry] = Readback::kWrittenNone;
				return;
			}
			const bool visible = a_pass.cutPending || inView;
			const std::uint8_t wanted = visible ? Readback::kWrittenSet : Readback::kWrittenClear;
			const auto* candidates = a_pass.candidates;
			const std::uint32_t version = a_entry < candidates->entryVersion.size() ? candidates->entryVersion[a_entry] : 0u;
			if (!a_pass.full && readback.entryWritten[a_entry] == wanted && readback.entryWrittenVersion[a_entry] == version)
				return;
			readback.entryWritten[a_entry] = wanted;
			readback.entryWrittenVersion[a_entry] = version;
			const void* node = candidates->entryNodes[a_entry];
			a_pass.list.writes.push_back({ const_cast<void*>(node), node, visible, Readback::kWriteEntry, true });
		}

		/** @brief Visits the object slots changed since the last pass. Returns whether the pass must visit everything. */
		bool VisitChangedObjects(VisibilityDecode& a_decode, const SceneTables& a_tables, bool a_full, std::uint32_t a_cut, bool a_cutPending)
		{
			bool everything = a_full;
			// The log is invalidated whenever the slots are cleared, so the cursor can follow the log alone.
			if (!a_decode.changes.Continues(a_tables.changeLog, 0u)) {
				everything = true;
				a_decode.changes.Restart(0u);
			} else {
				for (const auto& change : a_decode.changes.Unread(a_tables.changeLog))
					a_decode.objects.Add(change.slot);
			}
			a_decode.changes.Advance(a_tables.changeLog);
			if (a_cutPending && a_decode.cutVisited != a_cut) {
				a_decode.cutVisited = a_cut;
				everything = true;
			}
			return everything;
		}

		/** @brief Visits the plain entries the candidates moved, with their members before and after. */
		void VisitMovedEntries(Readback& a_readback, VisibilityDecode& a_decode, const Readback::Batch& a_newest, std::uint32_t a_entries, bool& a_everything)
		{
			const EntrySpace* candidates = a_newest.candidates.get();
			if (candidates != a_readback.entryCandidates) {
				a_readback.entryCandidates = candidates;
				if (!candidates || !a_decode.candidates) {
					a_everything = true;
				} else if (!a_everything) {
					std::vector<std::uint32_t> moved;
					ChangedEntriesByLog(a_decode.candidates.get(), *candidates, moved);
					const auto forget = [&](std::uint32_t a_object) {
						a_decode.objects.Add(a_object);
						if (a_object < a_readback.objectEntryGeometry.size())
							a_readback.objectEntryGeometry[a_object] = nullptr;
					};
					for (const std::uint32_t e : moved) {
						a_decode.entries.Add(e);
						if (e < a_decode.entryMembers.size())
							for (const std::uint32_t object : a_decode.entryMembers[e])
								forget(object);
						if (e < a_entries)
							for (const std::uint32_t g : candidates->entryGeometries[e]) {
								if (g < candidates->geometrySlot.size() && candidates->geometrySlot[g] >= 0)
									forget(static_cast<std::uint32_t>(candidates->geometrySlot[g]));
								if (const auto it = g < candidates->geometryNodes.size() ? a_decode.geometrySlot.find(candidates->geometryNodes[g]) : a_decode.geometrySlot.end();
									it != a_decode.geometrySlot.end())
									forget(it->second);
							}
					}
				}
				if (a_everything) {
					a_readback.objectEntry.assign(a_readback.objectEntry.size(), EntrySpace::kNone);
					a_readback.objectEntryGeometry.assign(a_readback.objectEntryGeometry.size(), nullptr);
				}
				a_decode.candidates = a_newest.candidates;
			}
		}

		/** @brief Visits the root rows the journal marked since the classes were judged. */
		void VisitMarkedRoots(VisibilityDecode& a_decode, const SceneTables& a_tables, const Api::RootListView& a_rootList, std::size_t a_roots, bool& a_everything)
		{
			if (a_everything || !a_decode.rootsHeld) {
				a_everything = true;
			} else if (const auto* family = RootFamilyOf(a_tables)) {
				family->Journal().Take().ForEachRun(a_decode.rootEpoch, a_roots, [&](std::uint64_t a_first, std::uint64_t a_count) {
					for (std::uint64_t r = a_first; r < a_first + a_count; ++r)
						a_decode.roots.Add(static_cast<std::uint32_t>(r));
				});
			}
			a_decode.rootEpoch = a_rootList.contentEpoch;
			a_decode.rootsHeld = true;
		}

		void VisitExpired(VisibilityDecode& a_decode, std::uint32_t a_window)
		{
			while (!a_decode.expiries.empty() && a_decode.expiries.front().frame <= a_window) {
				std::pop_heap(a_decode.expiries.begin(), a_decode.expiries.end(), std::greater<>{});
				const auto expiry = a_decode.expiries.back();
				a_decode.expiries.pop_back();
				(expiry.root ? a_decode.roots : a_decode.objects).Add(expiry.slot);
			}
		}

		/** @brief Every root, object and plain entry slot, including those only the decoder still has state for. */
		void VisitEverything(VisibilityDecode& a_decode, std::size_t a_roots, std::size_t a_objects, std::uint32_t a_entries)
		{
			for (std::size_t r = 0, end = std::max(a_roots, a_decode.rootClass.size()); r < end; ++r)
				a_decode.roots.Add(static_cast<std::uint32_t>(r));
			for (std::size_t o = 0, end = std::max(a_objects, a_decode.objectRoot.size()); o < end; ++o)
				a_decode.objects.Add(static_cast<std::uint32_t>(o));
			for (std::size_t e = 0, end = std::max<std::size_t>(a_entries, a_decode.entryListed.size()); e < end; ++e)
				a_decode.entries.Add(static_cast<std::uint32_t>(e));
		}

		/** @brief Logs the decode line every 300 passes (CS_DCLF_STATS) and resets its counters. */
		void ReportDecode(VisibilityDecode& a_decode)
		{
			if (++a_decode.passes >= 300) {
				if (DCLF::Diagnostics::Observe().stats)
					logger::info("[DCLF] accumulated writes decode: {} passes, {:.1f} us preparing ({:.2f} us a pass), {} slots visited ({:.1f} a pass), {} whole",
						a_decode.passes, double(a_decode.prepareNs) / 1000.0, double(a_decode.prepareNs) / 1000.0 / double(a_decode.passes), a_decode.visits,
						double(a_decode.visits) / double(a_decode.passes), a_decode.wholePasses);
				a_decode.passes = a_decode.prepareNs = a_decode.visits = a_decode.wholePasses = 0;
			}
		}

		/** @brief The kAccumulated writes that differ from the last ask, or all of them on a full write. Null when there is nothing to write.
		 * A slot is visible if in view in either of the last two decoded frames or during an unanswered camera cut.
		 * A root without a verdict yet is visible, an object without one is not. */
		Readback::Writes* PrepareWrites(Readback& a_readback, VisibilityDecode& a_decode, const Readback::Batch& a_newest, bool a_reset)
		{
			DCLF_ZONE("CS.DCLF.VisibilityPrepare");
			const auto start = std::chrono::steady_clock::now();
			const auto& tables = *a_newest.tables;
			const std::uint32_t cut = a_readback.cutFrame.load(std::memory_order_acquire);
			const bool cutPending = cut && a_readback.decodedFrame < cut;
			// The first batch at or after a cut rewrites everything. The main thread set every root at the cut and held back older clears.
			const bool cutAnswered = cut && !cutPending && a_readback.cutAnswered != cut;
			const bool full = a_reset || cutAnswered || a_readback.refreshWanted.exchange(false, std::memory_order_acq_rel);
			if (cutAnswered)
				a_readback.cutAnswered = cut;
			const auto rootList = Extensions::RootListOf(tables);
			const std::size_t roots = rootList.nodes.size(), objects = tables.objectGeometry.size();
			if (a_readback.rootWritten.size() < roots) {
				a_readback.rootWritten.resize(roots, Readback::kWrittenNone);
				a_readback.rootWrittenGeneration.resize(roots, 0u);
				a_readback.rootWrittenWide.resize(roots, 0u);
			}
			if (a_readback.objectWritten.size() < objects) {
				a_readback.objectWritten.resize(objects, Readback::kWrittenNone);
				a_readback.objectWrittenGeometry.resize(objects, nullptr);
				a_readback.objectWrittenWide.resize(objects, 0u);
			}
			const EntrySpace* candidates = a_newest.candidates.get();
			const std::uint32_t entries = candidates ? candidates->Capacity() : 0u;
			bool everything = VisitChangedObjects(a_decode, tables, full, cut, cutPending);
			VisitMovedEntries(a_readback, a_decode, a_newest, entries, everything);
			if (a_readback.objectEntry.size() < objects) {
				a_readback.objectEntry.resize(objects, EntrySpace::kNone);
				a_readback.objectEntryGeometry.resize(objects, nullptr);
			}
			if (a_readback.entryWritten.size() < entries) {
				a_readback.entryWritten.resize(entries, Readback::kWrittenNone);
				a_readback.entryWrittenVersion.resize(entries, 0u);
			}
			VisitMarkedRoots(a_decode, tables, rootList, roots, everything);
			const std::uint32_t window = a_readback.previousDecodedFrame;
			VisitExpired(a_decode, window);
			if (everything)
				VisitEverything(a_decode, roots, objects, entries);
			auto* list = new Readback::Writes();
			list->frame = a_newest.frame;
			Pass pass{ a_readback, a_decode, tables, rootList, candidates, entries, roots, objects, window, cutPending, full, *list };
			// Roots first, since objects take their class. Objects next, since entries count their shares.
			for (const std::uint32_t r : a_decode.roots.list)
				JudgeRoot(pass, r);
			for (std::size_t k = 0; k < a_decode.objects.list.size(); ++k)
				JudgeObject(pass, a_decode.objects.list[k]);
			for (const std::uint32_t e : a_decode.entries.list)
				JudgeEntry(pass, e);
			a_decode.visits += a_decode.roots.Size() + a_decode.objects.Size() + a_decode.entries.Size();
			a_decode.wholePasses += everything ? 1 : 0;
			a_decode.roots.Clear();
			a_decode.objects.Clear();
			a_decode.entries.Clear();
			a_decode.prepareNs += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count());
			ReportDecode(a_decode);
			if (list->writes.empty()) {
				delete list;
				return nullptr;
			}
			a_readback.fullWrites.fetch_add(full ? 1 : 0, std::memory_order_relaxed);
			list->tables = a_newest.tables;
			list->publication = a_newest.publication;
			list->retirement = a_newest.retirement;
			if (candidates)
				list->candidates = a_newest.candidates;
			return list;
		}

		using Engine::FlagsOf;
		using Engine::kFlagAccumulated;
		using Engine::kFlagHidden;
		using Engine::kObjectFlags;

		/** @brief Main thread. Sets or clears one node's kAccumulated atomically, skipping the write when it is already right. */
		void Store(Readback& a_readback, void* a_node, bool a_set, bool a_wide = false)
		{
			std::atomic_ref<std::uint32_t> flags(*reinterpret_cast<std::uint32_t*>(static_cast<std::byte*>(a_node) + kObjectFlags));
			if (((flags.load(std::memory_order_relaxed) & kFlagAccumulated) != 0) == a_set) {
				(a_wide ? a_readback.wideUnchanged : a_readback.writesUnchanged).fetch_add(1, std::memory_order_relaxed);
				return;
			}
			if (a_set) {
				flags.fetch_or(kFlagAccumulated, std::memory_order_relaxed);
				(a_wide ? a_readback.wideSet : a_readback.writesSet).fetch_add(1, std::memory_order_relaxed);
			} else {
				flags.fetch_and(~kFlagAccumulated, std::memory_order_relaxed);
				(a_wide ? a_readback.wideCleared : a_readback.writesCleared).fetch_add(1, std::memory_order_relaxed);
			}
		}

		/** @brief Main thread. Sets kAccumulated on the nodes between a visible geometry and its root, since receivers test every level.
		 * Set only, as a stale bit above an out-of-view geometry is harmless. Written only if the chain reaches the root. */
		void SetChain(Readback& a_readback, RE::NiAVObject* a_geometry, const void* a_root)
		{
			auto& chain = a_readback.chain;
			chain.clear();
			RE::NiAVObject* node = a_geometry->parent;
			for (; node && node != a_root; node = node->parent)
				chain.push_back(node);
			if (!node) {
				a_readback.wideNoChain.fetch_add(1, std::memory_order_relaxed);
				return;
			}
			for (auto* between : chain) {
				std::atomic_ref<std::uint32_t> flags(*reinterpret_cast<std::uint32_t*>(reinterpret_cast<std::byte*>(between) + kObjectFlags));
				if (!(flags.load(std::memory_order_relaxed) & kFlagAccumulated)) {
					flags.fetch_or(kFlagAccumulated, std::memory_order_relaxed);
					a_readback.wideNodesSet.fetch_add(1, std::memory_order_relaxed);
				}
			}
		}

		/** @brief Main thread. Sets kAccumulated on the object root's non-hidden children, as DrawWorld_BuildSceneLists does each frame. */
		void CellRoots(Readback& a_readback)
		{
			const auto* shaderState = CS_ENGINE_READ(ShaderManagerState, CapturePoint, globals::game::smState);
			const auto* sceneNode = shaderState ? shaderState->shadowSceneNode[0] : nullptr;
			if (!sceneNode)
				return;
			auto* root = Engine::ObjectRoot(*sceneNode);
			auto* objectRoot = root ? root->AsNode() : nullptr;
			if (!objectRoot || Engine::IsHidden(objectRoot))
				return;
			// Matches DrawWorld_BuildSceneLists (AE 0x14064bc20). In an exterior it sets every non-hidden child from the third on.
			// Children 0 and 1 are list entries whose bit the list cull owns. In an interior only the cell's 3D is a cell root.
			const auto* tes = CS_ENGINE_READ(TES, CapturePoint, RE::TES::GetSingleton());
			auto* interior = tes ? tes->interiorCell : nullptr;
			const auto* loaded = interior ? interior->GetRuntimeData().loadedData : nullptr;
			const RE::NiAVObject* interior3D = loaded ? loaded->cell3D.get() : nullptr;
			std::uint32_t index = 0;
			for (const auto& child : Engine::Children(*objectRoot)) {
				const bool container = interior ? child.get() != interior3D : index < 2;
				++index;
				auto* node = child ? child->AsNode() : nullptr;
				if (!node || node->GetFlags().any(RE::NiAVObject::Flag::kHidden))
					continue;
				if (!container)
					a_readback.cellRootsSeen.fetch_add(1, std::memory_order_relaxed);
				std::atomic_ref<std::uint32_t> flags(*reinterpret_cast<std::uint32_t*>(reinterpret_cast<std::byte*>(node) + kObjectFlags));
				if (flags.load(std::memory_order_relaxed) & kFlagAccumulated)
					continue;
				flags.fetch_or(kFlagAccumulated, std::memory_order_relaxed);
				a_readback.cellRootsSet.fetch_add(1, std::memory_order_relaxed);
			}
		}

		/** @brief Render thread, once a region's run is done and before the next one is submitted. Copies the region's events into a
		 * batch if its copy was found. */
		void Harvest(Readback& a_readback, Readback::Armed&& a_armed, const org::RunReadback::ListRead& a_read)
		{
			// Events past the list's end are appended again next frame, and the list grows.
			if (a_read.words) {
				auto* batch = new Readback::Batch();
				batch->frame = a_armed.frame;
				batch->resetEpoch = a_armed.resetEpoch;
				batch->tables = std::move(a_armed.tables);
				batch->publication = a_armed.publication;
				batch->retirement = std::move(a_armed.retirement);
				batch->candidates = std::move(a_armed.candidates);
				batch->complete = a_read.count <= a_read.capacity;
				const auto* list = reinterpret_cast<const VisibilityEvent*>(a_read.words + kVisibilityEventHeaderWords);
				batch->events.assign(list, list + std::min(a_read.count, a_read.capacity));
				a_readback.pending.push_back(batch);
			}
			// Without words no readback ran for that frame, so the GPU reports its changes next frame.
		}

		/** @brief Render thread. Harvests the regions whose GPU work is done, so none keeps its scene until its run commits again. */
		void HarvestCompleted(Readback& a_readback)
		{
			a_readback.armed.Submitted([] { return ::RenderGraph::Frame::Retirement::SubmittedPoint(); });
			a_readback.armed.TakeCompleted(::RenderGraph::Frame::Retirement::Clock()->Completed(), [&](std::uint32_t a_region, Readback::Armed&& a_armed) {
				a_readback.list->ReadList(a_region, [&](const org::RunReadback::ListRead& a_read) { Harvest(a_readback, std::move(a_armed), a_read); });
			});
		}
	}

	namespace
	{
		/** @brief Render thread. Releases the last task's decoded batches. */
		void ReleaseDecoded(Readback& a_readback)
		{
			auto* batch = a_readback.decoded.TakeAll();
			while (batch) {
				auto* following = batch->next;
				delete batch;
				batch = following;
			}
		}

		/** @brief Render thread. Hands the harvested batches to one decode task on DCLF's executor. Only one runs at a time. */
		void Dispatch(const std::shared_ptr<Readback>& a_readback)
		{
			auto& readback = *a_readback;
			if (bool idle = false; !readback.running.compare_exchange_strong(idle, true, std::memory_order_acq_rel)) {
				readback.busy.fetch_add(1, std::memory_order_relaxed);
				return;
			}
			if (readback.pending.empty()) {
				readback.running.store(false, std::memory_order_release);
				readback.running.notify_all();
				return;
			}
			auto batches = std::exchange(readback.pending, {});
			std::stable_sort(batches.begin(), batches.end(), [](const auto* a_a, const auto* a_b) { return a_a->frame < a_b->frame; });
			auto decode = [readback = a_readback, batches = std::move(batches)] {
				DCLF_ZONE("CS.DCLF.VisibilityDecode");
				auto& state = DecodeOf(*readback);
				const auto start = std::chrono::steady_clock::now();
				for (auto* batch : batches) {
					// A GPU frame's batch can arrive after the CPU batch that began the verdicts again. Its verdicts are over.
					if (batch->frame < state.startedFrame)
						readback->stale.fetch_add(batch->events.size(), std::memory_order_relaxed);
					else
						state.restarted = Apply(*readback, state, *batch) || state.restarted;
				}
				// A pass never goes back to older tables: what a late batch marked is judged by the next newer one.
				if (batches.back()->frame >= state.passedFrame) {
					state.passedFrame = batches.back()->frame;
					if (auto* writes = PrepareWrites(*readback, state, *batches.back(), std::exchange(state.restarted, false)))
						readback->writes.Push(writes);
				}
				// Back to the render thread, which releases their tables.
				for (auto* batch : batches)
					readback->decoded.Push(batch);
				readback->decodeNs.fetch_add(static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count()),
					std::memory_order_relaxed);
				readback->running.store(false, std::memory_order_release);
				readback->running.notify_all();
			};
			if (!::RenderGraph::Frame::SharedExecutor().Dispatch(SceneScheduler::Scope(), ::RenderGraph::Frame::Executor::Preparation, org::async::TaskDispatch::Cpu, "visibility decode",
					[decode = std::move(decode)](const auto&) { decode(); }))
				::RenderGraph::Fatal("Drawcall Limit Fix", "the visibility decode was refused by DCLF's executor");
		}
	}

	void IndirectDraws::Impl::ArmVisibilityReadback(SceneBuffers& a_scene, CommitUploads& a_uploads)
	{
		if (!a_scene.visibilityReadback || !a_scene.visibilityReadback->list || !a_scene.visibilityEvents)
			return;
		auto& readback = *a_scene.visibilityReadback;
		auto* host = RenderGraphRuntime::Get().Host();
		if (!host)
			return;
		// Reads the run's region if its last run was not harvested yet (it is done: the lease retired), and stamps this run.
		const std::size_t harvested = readback.pending.size();
		const auto commit = readback.list->CommitList(org::host::CurrentRun(*host), [&](const org::RunReadback::ListRead& a_read) {
			if (auto last = readback.armed.Take(a_read.region))
				Harvest(readback, std::move(*last), a_read);
		});
		const std::uint32_t frameSlot = commit.region;
		if (frameSlot >= readback.armed.Size())
			return;
		// A reported-words version the decoder has not followed is zero-filled from growth. Only one of the two may be new, so both start again.
		auto& followed = a_scene.visibilityReportedFollowed;
		const auto &roots = Adopted().Of(a_scene.visibilityRootReported), &objects = Adopted().Of(a_scene.visibilityObjectReported);
		if (!followed[0].Holds(roots) || !followed[1].Holds(objects)) {
			followed[0].Filled(roots);
			followed[1].Filled(objects);
			++readback.resetEpoch;
		}
		// After CPU frames the reported words are of the last GPU frame, not of what the decoder last heard.
		if (std::exchange(readback.cpuReported, false))
			++readback.resetEpoch;
		// A zero count, the run's stamp, which the read matches, and the reset epoch, which the pass reads.
		const std::uint32_t header[kVisibilityEventHeaderWords]{ 0u, commit.stamp, readback.resetEpoch, 0u };
		a_uploads(a_scene.visibilityEvents, header, sizeof(header), 0);
		VisibilityReadback::Armed armed;
		armed.frame = Scene::FrameView::Get().SceneStep();
		armed.resetEpoch = readback.resetEpoch;
		armed.tables = Scene::FrameView::Get().AcceptedTables();
		armed.publication = Scene::FrameView::Get().InstalledSequence();
		armed.retirement = Scene::FrameView::Get().InstalledRetirement();
		armed.candidates = Scene::FrameView::Get().GetEntryCandidates();
		readback.armed.Arm(frameSlot, std::move(armed));
		// Decode a harvested batch now so its writes reach the next Main::Update, a frame sooner.
		if (readback.pending.size() > harvested)
			Dispatch(a_scene.visibilityReadback);
	}

	void Draws::PostCpuVisibility(VisibilityReadback::Batch* a_batch)
	{
		cpuVisibility.Push(a_batch);
	}

	void IndirectDraws::KickVisibilityReadback()
	{
		// CPU batches join the harvested ones. Without a readback they are freed here.
		for (auto* batch = cpuVisibility.TakeAll(); batch;) {
			auto* following = batch->next;
			batch->next = nullptr;
			if (impl->scene && impl->scene->visibilityReadback) {
				impl->scene->visibilityReadback->pending.push_back(batch);
				impl->scene->visibilityReadback->cpuReported = true;
			} else {
				delete batch;
			}
			batch = following;
		}
		if (!impl->scene || !impl->scene->visibilityReadback)
			return;
		HarvestCompleted(*impl->scene->visibilityReadback);
		ReleaseDecoded(*impl->scene->visibilityReadback);
		Dispatch(impl->scene->visibilityReadback);
	}

	void IndirectDraws::LeaveWorldVisibility()
	{
		if (!impl->scene || !impl->scene->visibilityReadback)
			return;
		auto& r = *impl->scene->visibilityReadback;
		// The next world gives the slots to other objects, and what the frames below reported is dropped unread.
		++r.resetEpoch;
		Direct::RestartCpuVisibility();
		r.armed.Clear();
		for (auto* batch : r.pending)
			delete batch;
		r.pending.clear();
		ReleaseDecoded(r);
		for (auto* batch = cpuVisibility.TakeAll(); batch;) {
			auto* following = batch->next;
			delete batch;
			batch = following;
		}
	}

	void IndirectDraws::LeaveWorldWrites()
	{
		if (!impl->scene || !impl->scene->visibilityReadback)
			return;
		auto& r = *impl->scene->visibilityReadback;
		for (auto* list = r.writes.TakeInOrder(); list;) {
			auto* following = list->next;
			delete list;
			list = following;
		}
		r.writtenTables.reset();
		r.writtenRoots = {};
		r.writtenCandidates.reset();
		// The writes dropped here are wanted again in full.
		r.refreshWanted.store(true, std::memory_order_release);
	}

	void IndirectDraws::NoteCameraCut(std::uint32_t a_frame)
	{
		if (!impl->scene || !impl->scene->visibilityReadback)
			return;
		// The two halves note cuts, and the render half may be an update behind.
		Util::AtomicMax(impl->scene->visibilityReadback->cutFrame, a_frame);
		impl->scene->visibilityReadback->cuts.fetch_add(1, std::memory_order_relaxed);
	}

	void IndirectDraws::WriteAccumulated(const std::function<bool(const void*)>& a_owned)
	{
		if (!impl->scene || !impl->scene->visibilityReadback)
			return;
		auto& r = *impl->scene->visibilityReadback;
		const auto start = std::chrono::steady_clock::now();
		// In push order, which is frame order.
		Readback::Writes* ordered = r.writes.TakeInOrder();
		const std::uint32_t cut = r.cutFrame.load(std::memory_order_acquire);
		const bool wrote = ordered != nullptr;
		for (auto* list = ordered; list;) {
			// A batch older than the last cut applies sets only. The full write after the cut restores the clears.
			const bool beforeCut = cut && list->frame < cut;
			// Its nodes stay alive while it holds its publication's retirement node. If the publication was released anyway, which is a defect,
			// it writes nothing and asks for a full write.
			const bool alive = EngineReleases::Alive(list->publication);
			const std::uint32_t age = Scene::FrameView::Get().SceneStep() - list->frame;
			Util::AtomicMax(r.writeAgeMax, age);
			if (!alive) {
				static std::uint32_t expiredLogged = 0;
				if (expiredLogged++ < 6)
					logger::info("[DCLF] readback writes of a released publication: list publication {} (frame {}), released through {}, handed over through {}, installed {} (frame {})",
						list->publication, list->frame, EngineReleases::releasedThrough.load(), EngineReleases::pushedThrough.load(), Scene::FrameView::Get().InstalledSequence(),
						Scene::FrameView::Get().SceneStep());
				r.writesExpired.fetch_add(list->writes.size(), std::memory_order_relaxed);
				r.refreshWanted.store(true, std::memory_order_release);
			}
			static const std::vector<Readback::Writes::Write> kNoWrites;
			for (const auto& write : alive ? list->writes : kNoWrites) {
				const bool held = beforeCut && !write.set;
				if (held) {
					r.writesHeldByCut.fetch_add(1, std::memory_order_relaxed);
					continue;
				}
				Store(r, write.node, write.set, write.wide);
				if (write.kind != Readback::kWriteGeometry) {
					r.rootVerdicts.insert_or_assign(write.node, write.set);
					// An owned root with controllers, such as a water wheel or windmill: the animation gate reads this bit.
					if (const auto* root = static_cast<const RE::NiAVObject*>(write.node); !write.wide && root->GetControllers())
						(write.set ? r.animatedSet : r.animatedCleared).fetch_add(1, std::memory_order_relaxed);
				} else if (write.set) {
					SetChain(r, static_cast<RE::NiAVObject*>(write.node), write.root);
				}
			}
			r.writeBatches.fetch_add(1, std::memory_order_relaxed);
			auto* following = list->next;
			delete list;
			list = following;
		}
		// The installed publication's tables and candidates, alive while installed. Replaced every call, so nothing older is kept past a frame.
		r.writtenTables = Scene::FrameView::Get().AcceptedTables();
		r.writtenRoots = r.writtenTables ? Extensions::RootListOf(*r.writtenTables) : Api::RootListView{};
		r.writtenCandidates = Scene::FrameView::Get().GetEntryCandidates();
		// On a new camera cut, set every listed root, its geometry and the plain entry roots visible now.
		if (cut && r.cutWritten != cut && r.writtenTables) {
			r.cutWritten = cut;
			const auto& tables = *r.writtenTables;
			const auto& rootList = r.writtenRoots;
			std::vector<std::uint8_t> written(rootList.nodes.size(), 0u);
			for (std::size_t root = 0; root < rootList.nodes.size(); ++root) {
				const void* node = rootList.nodes[root];
				if (!node || root >= rootList.rows.size())
					continue;
				const bool entryOwned = (rootList.rows[root].bits & kFadeRootEntryOwned) && a_owned(node);
				written[root] = 1;
				Store(r, const_cast<void*>(node), true, !entryOwned);
				r.rootVerdicts.insert_or_assign(node, true);
				r.cutWrites.fetch_add(1, std::memory_order_relaxed);
			}
			const auto* candidates = r.writtenCandidates.get();
			for (std::size_t o = 0; o < tables.objectGeometry.size(); ++o) {
				auto* geometry = tables.objectGeometry[o];
				if (!geometry || tables.IsLayer(static_cast<std::uint32_t>(o)))
					continue;
				const std::uint32_t root = rootList.RootOf(static_cast<std::uint32_t>(o));
				if (root < written.size() && written[root]) {
					Store(r, geometry, true, !(rootList.rows[root].bits & kFadeRootEntryOwned));
					SetChain(r, geometry, rootList.nodes[root]);
					continue;
				}
				if (root != kNoFadeRoot || !candidates)
					continue;
				const auto it = candidates->geometries.find(geometry);
				const std::uint32_t entry = it != candidates->geometries.end() && it->second < candidates->geometryEntry.size() ? candidates->geometryEntry[it->second] : EntrySpace::kNone;
				const RE::NiAVObject* entryNode = entry < candidates->entryNodes.size() ? candidates->entryNodes[entry] : nullptr;
				if (!entryNode || rootList.Contains(entryNode))
					continue;
				r.rootVerdicts.insert_or_assign(entryNode, true);
				Store(r, const_cast<RE::NiAVObject*>(entryNode), true, true);
				Store(r, geometry, true, true);
				SetChain(r, geometry, entryNode);
			}
		}
		// Every 60th write pass, forget verdicts of roots no longer listed.
		if (wrote && ++r.verdictPrunes >= 60) {
			r.verdictPrunes = 0;
			for (auto it = r.rootVerdicts.begin(); it != r.rootVerdicts.end();)
				it = (r.writtenTables && r.writtenRoots.Contains(it->first)) ||
				             (r.writtenCandidates && r.writtenCandidates->entries.contains(static_cast<const RE::NiAVObject*>(it->first))) ?
				         std::next(it) :
				         r.rootVerdicts.erase(it);
		}
		CellRoots(r);
		r.writeNs.fetch_add(static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count()),
			std::memory_order_relaxed);
	}

	bool IndirectDraws::AccumulatedVerdict(const void* a_root) const
	{
		if (!impl->scene || !impl->scene->visibilityReadback)
			return true;
		const auto& verdicts = impl->scene->visibilityReadback->rootVerdicts;
		const auto it = verdicts.find(a_root);
		return it == verdicts.end() || it->second;
	}

	bool IndirectDraws::AccumulatedVerdictOf(const void* a_root, bool& a_visible) const
	{
		if (!impl->scene || !impl->scene->visibilityReadback)
			return false;
		const auto& r = *impl->scene->visibilityReadback;
		const auto it = r.rootVerdicts.find(a_root);
		if (it == r.rootVerdicts.end())
			return false;
		// Must still be listed, so a kept verdict for a freed node cannot answer for another at its address.
		if (!(r.writtenTables && r.writtenRoots.Contains(a_root)) &&
			!(r.writtenCandidates && r.writtenCandidates->entries.contains(static_cast<const RE::NiAVObject*>(a_root))))
			return false;
		a_visible = it->second;
		return true;
	}
}
