// The simulation publication's scene family: the scene's records, kept from events, and the tables a lane makes of them. See ScenePublish.h.

#include "SceneRenderer/Gpu/ScenePublish.h"
#include "SceneRenderer/Gpu/SceneLightLane.h"
#include "SceneRenderer/Gpu/SceneTreeLane.h"
#include "SceneRenderer/Gpu/SceneValueLane.h"
#include "SceneRenderer/Gpu/SceneValues.h"
#include "SceneRenderer/Gpu/WriterPublish.h"

#include "SceneRenderer/EngineAccess/Lifetime.h"
#include "SceneRenderer/EngineAccess/LiveReads.h"

#include "Globals.h"
#include "RenderGraph/Async/Lanes.h"
#include "RenderGraph/Async/LatestSlot.h"
#include "RenderGraph/Fatal.h"
#include "SceneRenderer/EngineAccess/Capture/AlwaysRender.h"
#include "SceneRenderer/EngineAccess/Capture/GeometryRoots.h"
#include "SceneRenderer/EngineAccess/Capture/SceneCapture.h"
#include "SceneRenderer/EngineAccess/Capture/SceneWriter.h"
#include "SceneRenderer/EngineAccess/EngineAccess.h"
#include "SceneRenderer/EngineAccess/EngineReleases.h"
#include "SceneRenderer/EngineAccess/Walkers.h"
#include "SceneRenderer/Runtime/SceneScheduler.h"
#include "SceneRenderer/Shading/LightingDescriptors.h"
#include "Simulation/Lane/Lane.h"
#include "Simulation/Publication.h"
#include "Snapshot/EngineReads.h"
#include "Utils/AtomicStats.h"
#include "Utils/MenuState.h"
#include "Utils/Switches.h"

#include <ORGModuleServices/Async/InboxQueue.h>
#include <ORGModuleServices/Async/ThreadLogs.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <limits>
#include <mutex>
#include <thread>

namespace SceneRenderer::ScenePublish
{
	namespace
	{
		using Simulation::Publication::Family;

		// The numbers of the [SimPub] line.
		struct
		{
			std::atomic<std::uint64_t> passes{ 0 }, passNs{ 0 }, passMaxNs{ 0 };
			// The tables' cuts, and how long one waits for its table.
			std::atomic<std::uint64_t> cuts{ 0 }, tableNs{ 0 }, tableMaxNs{ 0 };
			std::array<std::atomic<std::uint64_t>, 3> readMissing{};  // rows without another half, by ReadKind
			std::atomic<std::uint64_t> lightsMissing{ 0 };
		} g_stats;

		// Answers about gates that had to wait for the lane (GatesVersion).
		std::atomic<std::uint64_t> g_gatesPending{ 0 };
	}

	bool MainOwner(const void* a_reference, RE::FormType a_type)
	{
		static const void* const player = RE::PlayerCharacter::GetSingleton();
		return a_reference == player || (a_type >= RE::FormType::ProjectileMissile && a_type <= RE::FormType::ProjectileBarrier);
	}

	/** @brief What composing reads of a geometry. */
	struct GeometryInputs
	{
		GeometryValues pointers;
		SortPlace place;
	};

	struct SceneValues : KeyedValues<NodeValues, PropertyValues, AlphaValues, GeometryInputs, PlacementEntry, std::array<float, 3>>
	{
		enum Kind : std::size_t
		{
			kNodes,
			kProperties,
			kAlphas,
			kGeometries,
			kPlacements,
			kColours  // the shared ones that external emittance points at
		};
	};

	namespace
	{
		// ---- Composing an entry's other half from the values (no engine reads) ----

		/** @brief The keys an entry's other half reads, by role. */
		struct EntryKeys
		{
			enum Role : std::size_t
			{
				kGeometry,
				kRoot,
				kProperty,
				kAlpha,
				kLayer,
				kFade,
				kLayerFade,
				kSort,
				kRoles
			};
			std::array<const void*, kRoles> keys{};
			bool operator==(const EntryKeys&) const = default;
		};

		// All that Compose reads of these three values (Changes::ComposesAlike).
		bool Fades(const NodeValues& a_node) { return a_node.currentFade < 1.0f; }
		bool Fades(const PropertyValues& a_property) { return a_property.material.alpha < 1.0f; }
		bool Blends(const AlphaValues& a_alpha) { return (a_alpha.flags & 1) != 0; }

		/** @brief Finds nodes of values that don't change meanwhile. The parts of one object, which come together, ask for the same few. */
		struct NodeReads
		{
			const SceneValues& values;
			std::array<std::pair<const void*, const NodeValues*>, 4> last{};
			const NodeValues* Find(const void* a_key)
			{
				for (const auto& [key, value] : last)
					if (key == a_key)
						return value;
				const auto* found = values.Find<SceneValues::kNodes>(a_key);
				last[next++ % last.size()] = { a_key, found };
				return found;
			}
			std::size_t next = 0;
		};

		/** @brief The fade node row of a property (LodFadeNodeOf). False when its fade node has no values. */
		bool FadeRow(NodeReads& a_nodes, const PropertyValues* a_property, float (&a_out)[4])
		{
			// The engine's readers treat its shared empty node as none.
			if (!a_property || !a_property->flags.fadeNode || a_property->flags.fadeNode == Engine::EmptyFadeNode()) {
				const auto none = a_property ? LodFadeNodeRow(a_property->flags.flags, nullptr, 0, false, a_property->flags.lighting != 0) :
				                               LodFadeNodeRow(0, nullptr, 0, false, false);
				std::memcpy(a_out, none.data(), sizeof(a_out));
				return true;
			}
			const auto* fade = a_nodes.Find(a_property->flags.fadeNode);
			if (!fade)
				return false;
			const auto row = LodFadeNodeRow(a_property->flags.flags, fade->bound, fade->lodType, fade->ignoreFade, a_property->flags.lighting != 0);
			std::memcpy(a_out, row.data(), sizeof(a_out));
			return true;
		}

		/**
		* @brief An entry's other half from a_values: false when one it needs is missing. Mirrors FrameValues' StoreListedRoot, StoreFadeNode
		* and StoreForwardSort, which still read the engine for the first person. CS_DCLF_VALUE_CHECK=n compares the two at every n-th cut.
		*/
		bool Compose(const SceneValues& a_values, NodeReads& a_nodes, const void* a_geometry, const void* a_listedRoot, bool a_layer, OtherHalf& a_out, EntryKeys& a_keys)
		{
			a_keys = {};
			a_keys.keys[EntryKeys::kGeometry] = a_geometry;
			a_keys.keys[EntryKeys::kRoot] = a_listedRoot;
			std::memset(&a_out, 0, sizeof(a_out));
			const auto* inputs = a_values.Find<SceneValues::kGeometries>(a_geometry);
			if (!inputs)
				return false;
			const auto& geometry = inputs->pointers;
			a_keys.keys[EntryKeys::kProperty] = geometry.property;
			a_keys.keys[EntryKeys::kAlpha] = geometry.alpha;
			// The sun entry: the listed root's bound, or an unbounded sphere.
			const auto* root = a_listedRoot ? a_nodes.Find(a_listedRoot) : nullptr;
			if (a_listedRoot && !root)
				return false;
			if (root && root->bound[3] >= 0.0f)
				std::memcpy(a_out.half, root->bound, sizeof(root->bound));
			else
				std::ranges::copy(kUnboundedSunEntry, a_out.half);
			// The fade node.
			const auto* property = geometry.property ? a_values.Find<SceneValues::kProperties>(geometry.property) : nullptr;
			if (geometry.property && !property)
				return false;
			const void* fadeNode = property ? property->flags.fadeNode : nullptr;
			a_keys.keys[EntryKeys::kFade] = fadeNode;
			float fadeRow[4];
			if (!FadeRow(a_nodes, property, fadeRow))
				return false;
			std::memcpy(a_out.half + 4, fadeRow, sizeof(fadeRow));
			// The forward sort: a blended or fading part sorts at its ordered node's centre, or with its root's parts at the fade node's
			// centre, last child first.
			bool blended = false;
			if (geometry.alpha) {
				const auto* alpha = a_values.Find<SceneValues::kAlphas>(geometry.alpha);
				if (!alpha)
					return false;
				blended = Blends(*alpha);
			}
			if (!blended && property && property->flags.lighting)
				blended = Fades(*property);
			std::uint32_t fadeIndex = kNotFound;
			bool fadeOnChain = false;
			for (const auto& [node, index] : inputs->place.fadeNodes)
				if (node == fadeNode) {
					fadeOnChain = true;
					fadeIndex = index;
				}
			bool fading = false;
			if (fadeOnChain) {
				const auto* fade = a_nodes.Find(fadeNode);
				if (!fade)
					return false;
				fading = Fades(*fade);
			}
			if (blended || fading) {
				const void* sort = inputs->place.ordered;
				if (!sort && fading)
					sort = fadeNode;
				const std::uint32_t index = inputs->place.ordered ? inputs->place.orderedIndex : fadeIndex;
				a_keys.keys[EntryKeys::kSort] = sort;
				if (sort && index != kNotFound) {
					const auto* node = a_nodes.Find(sort);
					if (!node)
						return false;
					a_out.half[8] = node->bound[0];
					a_out.half[9] = node->bound[1];
					a_out.half[10] = node->bound[2];
					a_out.half[11] = ForwardSortOrdinal(index, sort == fadeNode && !inputs->place.ordered);
				}
			} else
				a_keys.keys[EntryKeys::kSort] = inputs->place.ordered;
			// The layer's fade node.
			if (a_layer && geometry.layer) {
				a_keys.keys[EntryKeys::kLayer] = geometry.layer;
				const auto* layer = a_values.Find<SceneValues::kProperties>(geometry.layer);
				if (!layer)
					return false;
				a_keys.keys[EntryKeys::kLayerFade] = layer->flags.fadeNode;
				if (!FadeRow(a_nodes, layer, a_out.layerFade))
					return false;
			} else if (a_layer) {
				a_out.layerFade[3] = -1.0f;
			}
			return true;
		}

		// ---- The lane's state: its copy of the values, and the kept set composed from it ----

		/** @brief An entry of the kept set, and its other half as it was composed last. */
		struct KeptEntry
		{
			EntryKey key;
			EntryKeys keys;
			OtherHalf value;
			std::uint64_t install = 0;  // the last set that had it. 0: none here
			bool layer = false;
			bool valid = false;
		};

		/** @brief The lane's own: only its pass has one (ComposerPass), and everything that reads or changes it takes it from there. */
		struct State
		{
			ValueCopies<SceneValues> copies;
			std::shared_ptr<const SceneValues> sealed;  // the last one
			std::shared_ptr<const Kept> kept;           // the installed set, which holds the objects that its entries name
			// Its entries. One that the next set has as well keeps its place.
			std::vector<KeptEntry> entries;
			std::vector<std::uint32_t> free;  // places without an entry
			ankerl::unordered_dense::map<EntryKey, std::uint32_t, EntryKeyHash> at;
			ankerl::unordered_dense::map<const void*, std::vector<std::uint32_t>> index;  // a value's key -> the entries that read it
			std::uint64_t installs = 0;
			ankerl::unordered_dense::set<const void*> changed;  // move keys of entries whose value changed since the last table
			std::uint64_t number = 0;                           // the last table's
			std::uint64_t placementWrites = 0;                  // Placement::write of the last one
			std::shared_ptr<const SceneTable> newest;           // the last table
			ValueLane::Latest latest;
			std::vector<const void*> written;                                  // what latest changed that other halves read, not composed yet
			ankerl::unordered_dense::map<const void*, std::uint64_t> colours;  // Sky's, each with the order of the read it has
			std::vector<const void*> placed;                                   // the geometries whose values came since their sort place was looked for
		};
		// Messages for the tree or values from the hooks wait: a pass is wanted.
		std::atomic<bool> g_dirtyPending{ false };
		// To the lane: the newest kept set that the sampling job handed over. To the main thread, for NewestTable: the newest table.
		RenderGraph::Frame::LatestSlot<std::shared_ptr<const Kept>, RenderGraph::Frame::WholeValue>& KeptSlot()
		{
			static auto* slot = new RenderGraph::Frame::LatestSlot<std::shared_ptr<const Kept>, RenderGraph::Frame::WholeValue>();
			return *slot;
		}
		RenderGraph::Frame::LatestSlot<std::weak_ptr<const SceneTable>, RenderGraph::Frame::WholeValue>& NewestSlot()
		{
			static auto* slot = new RenderGraph::Frame::LatestSlot<std::weak_ptr<const SceneTable>, RenderGraph::Frame::WholeValue>();
			return *slot;
		}

		void IndexEntry(State& a_state, std::uint32_t a_entry, const EntryKeys& a_keys, int a_delta)
		{
			for (std::size_t r = 0; r < a_keys.keys.size(); ++r) {
				const void* key = a_keys.keys[r];
				if (!key || std::find(a_keys.keys.begin(), a_keys.keys.begin() + r, key) != a_keys.keys.begin() + r)
					continue;
				if (a_delta > 0)
					a_state.index[key].push_back(a_entry);
				else if (const auto it = a_state.index.find(key); it != a_state.index.end()) {
					std::erase(it->second, a_entry);
					if (it->second.empty())
						a_state.index.erase(it);
				}
			}
		}

		/** @brief One entry composed again, before it is applied to the state. */
		struct Composed
		{
			OtherHalf value;
			EntryKeys keys;
			bool valid = false;
		};

		/**
		* @brief a_composed into the state. True when the entry's value changed. One that can't be composed keeps its last value, as its rows
		* do, and there is nothing to sample them again for yet. A row with no last value was sampled with neutral ones meanwhile, so the next
		* value counts as a change even when it equals the last.
		*/
		bool Apply(State& a_state, std::uint32_t a_entry, const Composed& a_composed)
		{
			auto& entry = a_state.entries[a_entry];
			if (!(entry.keys == a_composed.keys)) {
				IndexEntry(a_state, a_entry, entry.keys, -1);
				entry.keys = a_composed.keys;
				IndexEntry(a_state, a_entry, entry.keys, 1);
			}
			if (!a_composed.valid) {
				entry.valid = false;
				return false;
			}
			const bool changed = !std::exchange(entry.valid, true) || std::memcmp(&entry.value, &a_composed.value, sizeof(OtherHalf)) != 0;
			entry.value = a_composed.value;
			return changed;
		}

		/** @brief a_entries composed and applied, in parallel when many. a_changed(entry) for those whose value changed. */
		template <class Changed>
		void ComposeAll(State& a_state, const std::vector<std::uint32_t>& a_entries, Changed&& a_changed)
		{
			const auto& values = a_state.copies.Written();
			const auto compose = [&](NodeReads& a_nodes, std::uint32_t a_entry) {
				const auto& entry = a_state.entries[a_entry];
				Composed out;
				out.valid = Compose(values, a_nodes, entry.key.first, entry.key.second, entry.layer, out.value, out.keys);
				return out;
			};
			const auto apply = [&](std::uint32_t a_entry, const Composed& a_composed) {
				if (Apply(a_state, a_entry, a_composed))
					a_changed(a_state.entries[a_entry]);
			};
			// Below this, waking the others costs more than they save.
			constexpr std::size_t kMany = 1024;
			if (a_entries.size() < kMany) {
				NodeReads nodes{ values };
				for (const auto entry : a_entries)
					apply(entry, compose(nodes, entry));
				return;
			}
			std::vector<Composed> composed(a_entries.size());
			RenderGraph::Frame::SharedExecutor().ParallelFor("CS.SimPub.Scene", a_entries.size(), 256, [&](std::size_t a_begin, std::size_t a_end) {
				NodeReads nodes{ values };
				for (std::size_t at = a_begin; at < a_end; ++at)
					composed[at] = compose(nodes, a_entries[at]);
			});
			for (std::size_t at = 0; at < a_entries.size(); ++at)
				apply(a_entries[at], composed[at]);
		}
		void ComposeAll(State& a_state, const std::vector<std::uint32_t>& a_entries)
		{
			ComposeAll(a_state, a_entries, [&](const KeptEntry& a_entry) {
				a_state.changed.insert(a_entry.key.first);
				if (a_entry.key.second)
					a_state.changed.insert(a_entry.key.second);
			});
		}

		/** @brief The entries that read a_keys, composed again. */
		void ComposeAgain(State& a_state, const std::vector<const void*>& a_keys)
		{
			static std::vector<std::uint32_t> entries;  // the lane's
			entries.clear();
			for (const void* key : a_keys)
				if (const auto it = a_state.index.find(key); it != a_state.index.end())
					entries.insert(entries.end(), it->second.begin(), it->second.end());
			std::ranges::sort(entries);
			entries.erase(std::ranges::unique(entries).begin(), entries.end());
			ComposeAll(a_state, entries);
		}

		/**
		* @brief Installs a new kept set. An entry the last set held keeps its value unless a_keys has one of its records. The rest are
		* composed, and count as changed: their rows may have been sampled from a table before this one.
		*/
		void Install(State& a_state, std::shared_ptr<const Kept> a_kept, const std::vector<const void*>& a_keys)
		{
			ComposeAgain(a_state, a_keys);
			// The last set until its entries that this one drops are gone: it holds what they name.
			const auto last = std::exchange(a_state.kept, std::move(a_kept));
			const auto install = ++a_state.installs;
			std::vector<std::uint32_t> fresh;
			for (const auto& kept : a_state.kept->entries) {
				const EntryKey key{ kept.geometry.get(), kept.listedRoot.get() };
				const auto [it, added] = a_state.at.try_emplace(key, 0u);
				if (added) {
					if (a_state.free.empty()) {
						it->second = static_cast<std::uint32_t>(a_state.entries.size());
						a_state.entries.emplace_back();
					} else {
						it->second = a_state.free.back();
						a_state.free.pop_back();
					}
					a_state.entries[it->second] = { .key = key };
				}
				auto& entry = a_state.entries[it->second];
				// Kept twice under the same listed root: the first one stands.
				if (std::exchange(entry.install, install) == install)
					continue;
				if (added || entry.layer != kept.layer) {
					entry.layer = kept.layer;
					entry.valid = false;
					fresh.push_back(it->second);
				}
			}
			for (std::uint32_t at = 0; at < a_state.entries.size(); ++at)
				if (auto& entry = a_state.entries[at]; entry.install && entry.install != install) {
					IndexEntry(a_state, at, entry.keys, -1);
					a_state.at.erase(entry.key);
					entry = {};
					a_state.free.push_back(at);
				}
			ComposeAll(a_state, fresh);
		}

		// ---- The lane: takes the hooks' messages and values, composes what reads them and makes the tables, off the main thread ----

		// A pass is queued.
		std::atomic<bool> g_woken{ false };
		// The last pass's start. Writes within kPassGapNs of it wait for a later write or the next cut, so a burst of writes
		// makes a few passes, not one per write.
		std::atomic<std::uint64_t> g_lastPassNs{ 0 };
		constexpr std::uint64_t kPassGapNs = 250'000;

		void ComposerPass();

		org::async::SerializedTaskPump& ComposerLane()
		{
			// Never destroyed: writers may still wake it while the process tears down.
			static auto& lane = RenderGraph::Frame::MakeLane({ "CS.SimPub.Scene composer", RenderGraph::Frame::Executor::Preparation, org::async::TaskDispatch::Cpu },
				[] { ComposerPass(); });
			return lane;
		}

		/** @brief A delayed wake or a pass with more to do: a pass for what waits, whatever the gap. */
		void WakeWaiting()
		{
			if (g_dirtyPending.load(std::memory_order_acquire) && !g_woken.exchange(true, std::memory_order_acq_rel))
				(void)ComposerLane().Notify();
		}

		// A wake is posted for the gap's end: the last writes of a burst are composed then, not at the next cut.
		std::atomic<bool> g_delayedWake{ false };
		// A wake is posted while the scene tree keeps objects that left the world.
		std::atomic<bool> g_tidyWake{ false };

		/** @brief A hook sent a message or logged a value. Any thread. */
		void Wake()
		{
			// Pairs with TakeWrites': either the lane finds what was sent before this, or the flag is seen down and goes up again.
			std::atomic_thread_fence(std::memory_order_seq_cst);
			if (!g_dirtyPending.load(std::memory_order_relaxed))
				g_dirtyPending.store(true, std::memory_order_seq_cst);
			if (g_woken.load(std::memory_order_seq_cst))
				return;
			const auto since = Util::SteadyNowNs() - g_lastPassNs.load(std::memory_order_relaxed);
			if (since < kPassGapNs) {
				if (!g_delayedWake.exchange(true, std::memory_order_acq_rel))
					RenderGraph::Frame::DetachAfter(std::chrono::nanoseconds(kPassGapNs - since), RenderGraph::Frame::Executor::Preparation, "CS.SimPub.Scene wake", [] {
						// Down before the look for writes: a hook that still finds it up has raised its flag, and this finds that.
						(void)g_delayedWake.exchange(false, std::memory_order_seq_cst);
						WakeWaiting();
					});
				return;
			}
			if (!g_woken.exchange(true, std::memory_order_acq_rel))
				(void)ComposerLane().Notify();
		}

		/** @brief The main thread's cut, on its way to the lane. */
		struct Cut
		{
			std::shared_ptr<Promised<SceneTable>> table;
			std::uint64_t sentNs = 0;
		};
		org::async::InboxQueue<Cut>& Cuts()
		{
			// Never destroyed, as the lane.
			static auto* cuts = new org::async::InboxQueue<Cut>();
			return *cuts;
		}
		// Cuts sent and not taken by the lane yet: its long work stops for them.
		std::atomic<std::uint32_t> g_cutsWaiting{ 0 };
		bool CutsWait() { return g_cutsWaiting.load(std::memory_order_relaxed) != 0; }

		// The colours that external emittance points at (AE 105659): Sky's, regions' and light forms'. The engine writes them in place. A few fixed addresses.
		struct ColourWrite
		{
			const void* key = nullptr;
			std::uint64_t order = 0;  // taken after the engine's write and before the read: the highest one has seen the last write
			std::array<float, 3> colour{};
		};
		struct ColourTag;
		using ColourLogs = org::async::ThreadLogs<ColourTag, ColourWrite>;
		std::atomic<std::uint64_t> g_colourOrder{ 0 };

		/** @brief The newest values' changes, into the copies that the tables are made of. */
		struct Changes
		{
			State& state;
			template <std::size_t Kind, class V, class W>
			void Write(const void* a_key, const V& a_value, const W& a_write, std::span<const std::byte> a_bytes)
			{
				auto& copies = state.copies;
				bool composes = Kind != SceneValues::kPlacements;
				if constexpr (Kind == SceneValues::kGeometries) {
					const auto* held = copies.Written().Find<Kind>(a_key);
					if (!held)
						state.placed.push_back(a_key);
					auto inputs = held ? *held : GeometryInputs{};
					inputs.pointers = a_value;
					copies.Write<Kind>(a_key, std::move(inputs));
				} else if constexpr (Kind == SceneValues::kPlacements)
					copies.Write<Kind>(a_key, PlacementEntry(a_write, a_bytes, ++state.placementWrites));
				else {
					if (const auto* held = copies.Written().Find<Kind>(a_key))
						composes = !ComposesAlike(*held, a_value);
					copies.Write<Kind>(a_key, a_value);
				}
				Note<Kind>(a_key, composes);
			}
			template <std::size_t Kind>
			void Remove(const void* a_key)
			{
				state.copies.Remove<Kind>(a_key);
				Note<Kind>(a_key, Kind != SceneValues::kPlacements);
			}

		private:
			/** @brief Whether Compose makes the same of both. A fade or a material's alpha that changes every update seldom does more than that. */
			static bool ComposesAlike(const NodeValues& a_one, const NodeValues& a_two)
			{
				return !std::memcmp(a_one.bound, a_two.bound, sizeof(a_one.bound)) && a_one.lodType == a_two.lodType && a_one.ignoreFade == a_two.ignoreFade && Fades(a_one) == Fades(a_two);
			}
			static bool ComposesAlike(const PropertyValues& a_one, const PropertyValues& a_two)
			{
				return ValueTypes::Equal(a_one.flags, a_two.flags) && Fades(a_one) == Fades(a_two);
			}
			static bool ComposesAlike(const AlphaValues& a_one, const AlphaValues& a_two) { return Blends(a_one) == Blends(a_two); }
			template <std::size_t Kind>
			void Note(const void* a_key, bool a_composes)
			{
				if (a_composes)
					state.written.push_back(a_key);
			}
		};

		/** @brief Where the geometries sort that were moved, or whose values came, since the last call. One that left sorts where it did. */
		void TakeSortPlaces(State& a_state)
		{
			auto& tree = TreeLane::LaneTree();
			auto moved = tree.TakeMoved();
			moved.insert(moved.end(), a_state.placed.begin(), a_state.placed.end());
			a_state.placed.clear();
			if (moved.empty())
				return;
			auto& copies = a_state.copies;
			tree.Last().SortPlaces(moved, [&](const void* a_geometry, const SortPlace& a_place) {
				// One without values yet is in placed when they come.
				const auto* held = copies.Written().Find<SceneValues::kGeometries>(a_geometry);
				if (!held || held->place == a_place)
					return;
				copies.Write<SceneValues::kGeometries>(a_geometry, GeometryInputs{ held->pointers, a_place });
				a_state.written.push_back(a_geometry);
			});
		}

		void TakeEmittanceColours(State& a_state)
		{
			(void)ColourLogs::TakeAll([&](const ColourWrite& a_write, std::span<const std::byte>) {
				auto& order = a_state.colours[a_write.key];
				if (a_write.order < order)
					return;
				order = a_write.order;
				if (const auto* held = a_state.copies.Written().Find<SceneValues::kColours>(a_write.key); !held || *held != a_write.colour)
					a_state.copies.Write<SceneValues::kColours>(a_write.key, a_write.colour);
			});
		}

		/**
		* @brief The messages and the values that came since the last call, into the lane's own, while a_more(). False with messages left. a_tidy:
		* also what nobody waits for (TreeLane::Pass).
		*/
		bool TakeWrites(State& a_state, const std::function<bool()>& a_more, bool a_tidy)
		{
			g_dirtyPending.store(false, std::memory_order_relaxed);
			std::atomic_thread_fence(std::memory_order_seq_cst);  // see Wake
			// In this order: every attach numbered below the floor is among the messages, and whatever an object's hooks logged before its detach's
			// message was sent doesn't come before that message.
			const auto floor = SceneCapture::SequenceFloor();
			ValueLane::Logs::Mark();
			Changes changes{ a_state };
			const bool done = TreeLane::Pass(floor, a_more, [&](const AttachValues& a_values) { ValueLane::Seed(a_state.latest, a_values, changes); }, a_tidy);
			auto& tree = TreeLane::LaneTree();
			for (const void* key : tree.TakeApart())
				a_state.latest.Gone(key, changes);
			if (done) {
				ValueLane::Take(a_state.latest, tree, floor, changes);
				ValueLane::SendOwed(a_state.latest.TakeOwed());
				ValueLane::Check(a_state.latest, tree, [&](const void* a_key) { return a_state.copies.Written().Find<SceneValues::kPlacements>(a_key); });
			}
			ValueLane::NoteCounts(a_state.latest);
			TakeSortPlaces(a_state);
			TakeEmittanceColours(a_state);
			return done;
		}

		/** @brief What was taken since the last call, composed. */
		void ComposeWritten(State& a_state)
		{
			std::ranges::sort(a_state.written);
			a_state.written.erase(std::ranges::unique(a_state.written).begin(), a_state.written.end());
			if (auto kept = KeptSlot().Take(); kept && *kept != a_state.kept)
				Install(a_state, std::move(*kept), a_state.written);
			else if (a_state.kept)
				ComposeAgain(a_state, a_state.written);
			a_state.written.clear();
		}

		std::string KindsOf(const TreeReport& a_report)
		{
			std::string kinds;
			for (const auto& kind : a_report.kinds) {
				kinds += fmt::format("; {} x{}:", kind.name, kind.count);
				for (const auto& example : kind.examples)
					kinds += " " + example + ",";
			}
			return kinds;
		}

		void MakeTables(State& a_state);

		struct
		{
			std::uint64_t every = 0;  // CS_DCLF_TREE_CHECK, set at install: at every so many cuts
			std::uint64_t cuts = 0;   // the lane's
			std::atomic<std::uint64_t> checks{ 0 }, early{ 0 }, values{ 0 }, differences{ 0 }, ns{ 0 };
		} g_treeCheck;

		/** @brief After a_cuts cuts: the tree and the places made from it against the plain scene, when it is time. */
		void CheckTree(State& a_state, std::size_t a_cuts)
		{
			auto& check = g_treeCheck;
			if (!check.every)
				return;
			const auto before = check.cuts / check.every;
			check.cuts += a_cuts;
			if (check.cuts / check.every == before)
				return;
			const auto start = Util::SteadyNowNs();
			TreeReport report;
			const bool compared = TreeLane::Compare(
				[&](const void* a_geometry) {
					const auto* held = a_state.copies.Written().Find<SceneValues::kGeometries>(a_geometry);
					return held ? &held->place : nullptr;
				},
				report);
			if (!compared) {
				check.early.fetch_add(1, std::memory_order_relaxed);
				return;
			}
			const auto differences = report.Differences();
			check.checks.fetch_add(1, std::memory_order_relaxed);
			check.values.fetch_add(report.checked, std::memory_order_relaxed);
			check.differences.fetch_add(differences, std::memory_order_relaxed);
			check.ns.fetch_add(Util::SteadyNowNs() - start, std::memory_order_relaxed);
			static std::uint32_t logged = 0;
			if (differences && logged < 50) {
				++logged;
				logger::error("[SimPub] tree check at cut {}: {} objects, {} differ{}", check.cuts, report.checked, differences, KindsOf(report));
			}
		}

		/** @brief One pass of the lane: the tables of the cuts that wait, then what the hooks sent since. */
		void ComposerPass()
		{
			// Never destroyed: nothing may release engine objects at the process's end.
			static auto& state = *new State();
			const auto start = Util::SteadyNowNs();
			// Before the work is looked for: what comes later wakes another pass.
			g_woken.store(false, std::memory_order_seq_cst);
			MakeTables(state);
			// A waiting cut has a pass of its own coming, which takes everything.
			if (!CutsWait() && g_dirtyPending.load(std::memory_order_seq_cst)) {
				g_lastPassNs.store(start, std::memory_order_relaxed);
				const bool done = TakeWrites(state, [] { return !CutsWait(); }, true);
				if (!CutsWait())
					ComposeWritten(state);
				// A hook that wrote meanwhile posted a wake of its own, for the gap's end.
				if (!done) {
					g_dirtyPending.store(true, std::memory_order_release);
					WakeWaiting();
				}
			}
			// What left the world is let go of only by a pass, a level of each subtree at a time (SceneTree::LookAtKept), and only hooks wake
			// passes. Out of the world nothing sends, so while the tree keeps anything the lane wakes itself, or the menu keeps the world's objects.
			if (const auto& tree = TreeLane::LaneTree(); (tree.Kept() || tree.Ending() || tree.Waiting()) && !g_tidyWake.exchange(true, std::memory_order_acq_rel))
				RenderGraph::Frame::DetachAfter(std::chrono::milliseconds(TreeLane::Types::kRound), RenderGraph::Frame::Executor::Preparation, "CS.SimPub.Scene tidy", [] {
					g_tidyWake.store(false, std::memory_order_release);
					Wake();
				});
			const auto ns = Util::SteadyNowNs() - start;
			g_stats.passes.fetch_add(1, std::memory_order_relaxed);
			g_stats.passNs.fetch_add(ns, std::memory_order_relaxed);
			Util::AtomicMax(g_stats.passMaxNs, ns);
		}

		/** @brief The table of the writes before the cuts that were taken, and of any that came since. */
		std::shared_ptr<const SceneTable> MakeTable(State& a_state)
		{
			(void)TakeWrites(a_state, [] { return true; }, false);
			// What the tree has in the world below the floor has its values here: they came with its message.
			auto table = std::make_shared<SceneTable>();
			table->floor = TreeLane::Applied();
			ComposeWritten(a_state);
			const auto& last = a_state.newest;
			if (!last || a_state.copies.Changed() || !a_state.changed.empty()) {
				auto [values, written] = a_state.copies.Seal();
				a_state.sealed = std::move(values);
				++a_state.number;
				table->placed = { written, &written->keys[SceneValues::kPlacements] };
				table->changed = std::make_shared<const std::vector<const void*>>(std::exchange(a_state.changed, {}).extract());
			} else {
				// The same one, with the later floor.
				table->placed = last->placed;
				table->changed = last->changed;
			}
			table->values = a_state.sealed;
			table->number = a_state.number;
			// Before the last one goes. NewestTable may still find neither, and returns null then.
			NewestSlot().Post(std::make_unique<std::weak_ptr<const SceneTable>>(table));
			a_state.newest = table;
			return table;
		}

		std::uint64_t g_checkValuesEvery = 0;  // CS_DCLF_VALUE_CHECK, set at install: at every so many seals

		/** @brief The lane: one table for the cuts that wait. Their readers start from here. */
		void MakeTables(State& a_state)
		{
			std::size_t cuts = 0;
			(void)ShareTable(Cuts(), [&](const std::vector<Cut>& a_cuts) {
				cuts = a_cuts.size();
				g_cutsWaiting.fetch_sub(static_cast<std::uint32_t>(cuts), std::memory_order_relaxed);
				auto table = MakeTable(a_state);
				const auto now = Util::SteadyNowNs();
				for (const auto& cut : a_cuts) {
					g_stats.tableNs.fetch_add(now - cut.sentNs, std::memory_order_relaxed);
					Util::AtomicMax(g_stats.tableMaxNs, now - cut.sentNs);
				}
				g_stats.cuts.fetch_add(cuts, std::memory_order_relaxed);
				return table;
			});
			CheckTree(a_state, cuts);
		}

		// Every attach whose objects the main thread had adopted at its last cut is numbered below it.
		std::atomic<std::uint64_t> g_cutNumber{ 0 };

		/**
		* @brief Main thread, at a take: the game is paused or its time is frozen, so no step comes that would seal, and none is out whose writers
		* may be at the lights. Not under a loading screen, where other threads build the scene.
		*/
		bool StandsStill()
		{
			auto* ui = CS_ENGINE_READ(UI, Other, RE::UI::GetSingleton());
			auto* main = CS_ENGINE_READ(Timer, Other, RE::Main::GetSingleton());
			return ui && main && !Util::MenuState::Open(Util::MenuState::Menu::Loading) && (ui->GameIsPaused() || main->GetRuntimeData().freezeTime) && !Simulation::Lane::StepUnsealed();
		}

		/**
		* @brief The family's part of a step (Publication::Hooks::take): the lights. Main thread, at the lane's seal and at the takes between
		* seals. A game that stands still seals them at each take: a plugin's menu can change a light there.
		*/
		std::shared_ptr<const void> Take(bool a_seal, [[maybe_unused]] std::uint64_t a_step)
		{
			if (a_seal) {
				(void)LightLane::Seal();
				static std::uint64_t seals = 0;
				if (g_checkValuesEvery) {
					const bool reads = ++seals % g_checkValuesEvery == 0;
					LightLane::Check(reads);
					if (reads)
						ValueLane::ReadToCheck();
				}
			} else if (StandsStill()) {
				(void)LightLane::Seal();
			}
			auto step = std::make_shared<SceneStep>();
			step->lights = LightLane::Sealed();
			return step;
		}
	}

	Kept::~Kept()
	{
		if (entries.empty())
			return;
		// The last step holding the set may go on any thread: the references go to the engine lane.
		std::vector<RE::NiPointer<RE::NiRefObject>> references;
		references.reserve(entries.size());
		for (auto& entry : entries) {
			if (entry.geometry)
				references.emplace_back(std::move(entry.geometry));
			if (entry.listedRoot)
				references.emplace_back(std::move(entry.listedRoot));
		}
		EngineReleases::PushReferences(std::move(references));
	}

	ChainState SceneTable::Missing(const void* a_object) const
	{
		const auto tree = TreeLane::Read();
		const auto* entry = tree ? tree->Find(a_object) : nullptr;
		if (!entry)
			return ChainState::Unknown;
		return entry->link >= floor || !tree->InWorld(*entry) ? ChainState::OutOfWorld : ChainState::Unknown;
	}

	ChainState SceneTable::Compose(const void* a_geometry, const void* a_listedRoot, bool a_layer, OtherHalf& a_out) const
	{
		EntryKeys keys;
		NodeReads nodes{ *values };
		if (ScenePublish::Compose(*values, nodes, a_geometry, a_listedRoot, a_layer, a_out, keys))
			return ChainState::Known;
		if (Missing(a_geometry) == ChainState::OutOfWorld)
			return ChainState::OutOfWorld;
		// The geometry came to hang elsewhere, and its old root left: the next plan names the new one.
		return a_listedRoot && !values->Find<SceneValues::kNodes>(a_listedRoot) ? Missing(a_listedRoot) : ChainState::Unknown;
	}

	namespace
	{
		std::string ExplainPlace(const SceneTable& a_table, const void* a_object)
		{
			const auto tree = TreeLane::Read();
			const auto* entry = tree ? tree->Find(a_object) : nullptr;
			return fmt::format("table {}", a_table.number) + (!entry ? std::string(", not in the tree") : fmt::format(", {} the world, its link {} against {}", tree->InWorld(*entry) ? "in" : "out of", entry->link, a_table.floor));
		}
	}

	std::string SceneTable::ExplainBound(const void* a_node) const
	{
		const auto* node = values->Find<SceneValues::kNodes>(a_node);
		const auto tree = TreeLane::Read();
		const auto* entry = tree ? tree->Find(a_node) : nullptr;
		return ExplainPlace(*this, a_node) + fmt::format(", {} (the tree {} it)", node ? "no bound yet" : "no values", entry && tree->Watched(*entry) ? "watches" : "doesn't watch");
	}

	std::string SceneTable::ExplainCompose(const void* a_geometry, const void* a_listedRoot) const
	{
		std::string out = ExplainPlace(*this, a_geometry);
		const auto* geometry = values->Find<SceneValues::kGeometries>(a_geometry);
		if (!geometry)
			return out + ", no geometry values";
		if (a_listedRoot && !values->Find<SceneValues::kNodes>(a_listedRoot))
			out += fmt::format(", no values of the listed root {:p}", a_listedRoot);
		for (const void* key : { geometry->pointers.property, geometry->pointers.layer }) {
			if (!key)
				continue;
			const auto* property = values->Find<SceneValues::kProperties>(key);
			if (!property)
				out += fmt::format(", no values of the property {:p}", key);
			else if (const void* fadeNode = property->flags.fadeNode; fadeNode && !values->Find<SceneValues::kNodes>(fadeNode))  // lifetime-ok: CS's record, a key
				out += fmt::format(", no values of the fade node {:p}", fadeNode);
		}
		if (geometry->pointers.alpha && !values->Find<SceneValues::kAlphas>(geometry->pointers.alpha))
			out += ", no alpha values";
		return out;
	}

	ChainState SceneTable::PlacementOf(const void* a_geometry, const Placement*& a_out) const
	{
		a_out = nullptr;
		const auto* placement = values->Find<SceneValues::kPlacements>(a_geometry);
		if (!placement)
			return Missing(a_geometry);
		// Seeded before the world update: its transform is the one it was loaded with (identity at the origin) or an earlier place, and its
		// bones were read before it too, so nothing is drawn from it.
		if (!placement->worldUpdated)
			return ChainState::Pending;
		a_out = &placement->values;
		return ChainState::Known;
	}

	ChainState SceneTable::ShadingOf(const void* a_property, const void* a_geometry, LightingShadingInputs& a_out) const
	{
		const auto* property = values->Find<SceneValues::kProperties>(a_property);
		if (!property || !property->shading.read)
			return a_geometry ? Missing(a_geometry) : ChainState::Unknown;
		a_out = property->shading;
		if (a_out.emissiveKey)
			if (const auto* colour = values->Find<SceneValues::kColours>(a_out.emissiveKey))
				std::copy(colour->begin(), colour->end(), a_out.emissive);
		return ChainState::Known;
	}

	ChainState SceneTable::BoundOf(const void* a_node, float (&a_out)[4]) const
	{
		const auto* node = values->Find<SceneValues::kNodes>(a_node);
		if (!node || node->bound[3] < 0.0f)
			return Missing(a_node);
		std::copy(std::begin(node->bound), std::end(node->bound), a_out);
		return ChainState::Known;
	}

	std::shared_ptr<const SceneTable> NewestTable()
	{
		static std::weak_ptr<const SceneTable> newest;
		(void)NewestSlot().TakeInto(newest);
		return newest.lock();
	}

	namespace
	{
		// Written at install, read by the main thread's cuts.
		std::vector<CutFollower>& CutFollowers()
		{
			static std::vector<CutFollower> followers;
			return followers;
		}
	}

	void FollowCuts(CutFollower a_follower) { CutFollowers().push_back(a_follower); }

	std::shared_ptr<const Promised<SceneTable>> SendCut()
	{
		auto table = std::make_shared<Promised<SceneTable>>();
		ValueLane::PublishOwed();
		g_cutNumber.store(SceneCapture::NextSequence(), std::memory_order_release);
		g_cutsWaiting.fetch_add(1, std::memory_order_relaxed);
		Cuts().Push({ table, Util::SteadyNowNs() });
		// Frame-critical, as the job that waits for the table: the lane's own wakes are Preparation jobs, which can wait behind long ones.
		if (!RenderGraph::Frame::SharedExecutor().DispatchFrameCritical(SceneScheduler::Scope(), "CS.SimPub.Scene cut", [](const auto&) { RunLaneNow(ComposerLane()); }))
			RenderGraph::Fatal("scene publication", "the scene table's cut was refused by the executor");
		for (const auto follower : CutFollowers())
			follower(*table);
		return table;
	}

	void InstallScene()
	{
		g_treeCheck.every = Switches::Number("CS_DCLF_TREE_CHECK");
		g_checkValuesEvery = Switches::Number("CS_DCLF_VALUE_CHECK");
		ValueLane::Install(&Wake);
		TreeLane::Install(&Wake, g_treeCheck.every != 0);
		Simulation::Publication::RegisterFamily(Family::Scene, { .take = &Take, .beforeSeal = nullptr, .stats = &Stats });
		logger::info(
			"[SimPub] scene: the placement rows' other half (sun entry, fade node, forward sort) of FrameValues' kept geometries, kept from DCLF's "
			"scene events and the writers' publishes, in a table a lane makes for each sampling job");
	}

	ChainState ChainFactsOf(const void* a_object, ChainFacts& a_out)
	{
		a_out = {};
		if (!a_object)
			return ChainState::Unknown;
		const auto tree = TreeLane::Read();
		const auto* entry = tree ? tree->Find(a_object) : nullptr;
		if (!entry)
			return ChainState::Unknown;
		const auto owner = tree->OwnerOf(*entry);
		a_out.owner = owner.reference;
		a_out.ownerType = static_cast<RE::FormType>(owner.formType);
		a_out.ownerID = owner.formID;
		std::vector<const void*> above;
		const void* ordered = nullptr;
		a_out.keys.push_back(a_object);
		if (entry->reference)
			a_out.keys.push_back(entry->reference);
		const bool world = tree->Above(*entry, ~std::size_t{ 0 }, [&](const auto& a_node) {
			above.push_back(a_node.key);
			if (a_node.reference)
				a_out.keys.push_back(a_node.reference);
			if (!ordered && (a_node.kind & SceneCapture::kKindOrdered))
				ordered = a_node.key;
		});
		if (!world) {
			a_out.keys.assign(1, a_object);
			if (a_out.owner)
				a_out.keys.push_back(a_out.owner);
			return ChainState::OutOfWorld;
		}
		// No reference: its writers publish it under the nodes above it.
		if (a_out.keys.size() == 1)
			a_out.keys.insert(a_out.keys.end(), above.begin(), above.end());
		if (ordered)
			a_out.keys.push_back(ordered);
		std::ranges::sort(a_out.keys);
		a_out.keys.erase(std::ranges::unique(a_out.keys).begin(), a_out.keys.end());
		return ChainState::Known;
	}

	std::string NamesOf(const void* a_object, std::size_t a_most)
	{
		// While this version is read, the tree holds what it has in the world.
		const auto tree = TreeLane::Read();
		const auto* entry = tree ? tree->Find(a_object) : nullptr;
		std::string out;
		if (!entry || !a_most || !tree->InWorld(*entry))
			return out;
		const auto add = [&](const auto& a_entry) {
			// One that only a link named so far isn't held yet.
			const char* name = a_entry.list ? static_cast<const RE::NiAVObject*>(a_entry.key)->name.c_str() : "?";  // lifetime-ok: held, see above
			out += fmt::format("{}'{}'", out.empty() ? "" : " < ", name ? name : "");
		};
		add(*entry);
		(void)tree->Above(*entry, a_most - 1, add);
		return out;
	}

	void PublishPlacementsUnder(const void* a_node)
	{
		if (!a_node)
			return;
		// A write hook: its reads are on the writer's thread. So are those of the hooks below.
		const Engine::LiveReads::HookScope hook;
		ValueLane::PublishKey(a_node, true);
		LightLane::Refresh(a_node);
	}

	void PublishPhysicsSkins() { ValueLane::PublishPhysicsSkins(); }

	void SetPlacementSampler(PlacementSampler a_sample) { ValueLane::SetSampler(a_sample); }

	ChainState OnChainOf(const void* a_geometry, const void* a_node, bool& a_under)
	{
		a_under = false;
		if (!a_geometry)
			return ChainState::Unknown;
		const auto tree = TreeLane::Read();
		const auto* entry = tree ? tree->Find(a_geometry) : nullptr;
		if (!entry)
			return ChainState::Unknown;
		bool under = a_geometry == a_node;
		if (!tree->Above(*entry, ~std::size_t{ 0 }, [&](const auto& a_above) { under |= a_above.key == a_node; }))
			return ChainState::OutOfWorld;
		a_under = under;
		return ChainState::Known;
	}

	std::uint64_t GatesVersion()
	{
		// An answer that had to wait for the lane is to be asked for again too.
		const auto pending = g_gatesPending.load(std::memory_order_relaxed);
		const auto tree = TreeLane::Read();
		return (tree ? tree->gates : 0) + pending;
	}

	ChainState GateFactsOf(const void* a_object, GateFacts& a_out)
	{
		a_out.chain.clear();
		a_out.gates.clear();
		if (!a_object)
			return ChainState::Unknown;
		// Before the version: whoever finds the last cut applied finds its objects in the version read after.
		const bool applied = TreeLane::Applied() >= g_cutNumber.load(std::memory_order_acquire);
		const auto tree = TreeLane::Read();
		const auto* entry = tree ? tree->Find(a_object) : nullptr;
		if (!entry) {
			if (applied)
				return ChainState::Unknown;
			g_gatesPending.fetch_add(1, std::memory_order_relaxed);
			return ChainState::Pending;
		}
		const auto take = [&](const auto& a_node) {
			a_out.chain.push_back(a_node.key);
			if (a_node.gate)
				a_out.gates.push_back({ a_node.key, static_cast<GateNode::Kind>(a_node.gate - 1), a_node.cullingMode, a_node.shape });
		};
		take(*entry);
		if (!tree->Above(*entry, Engine::kMaxParentDepth, take)) {
			a_out.chain.assign(1, a_object);
			a_out.gates.clear();
			return ChainState::OutOfWorld;
		}
		return ChainState::Known;
	}

	void NearestGatesOf(std::span<const void* const> a_objects, std::uint32_t (*a_test)(const void* a_context, const void* a_node), const void* a_context,
		std::span<NearestGate> a_out)
	{
		// What GateFactsOf's walk finds from an entry up: the nearest hit and the farthest node it visits (the entry included), the steps
		// to the top, and whether the top is in the world.
		struct Above
		{
			const void* last = nullptr;
			std::uint32_t hit = kNoGateHit;
			std::uint32_t steps = 0;
			bool world = false;
		};
		thread_local ankerl::unordered_dense::map<std::uint32_t, Above> memo;
		thread_local std::vector<std::uint32_t> walk;
		memo.clear();
		// Before the version, as in GateFactsOf.
		const bool applied = TreeLane::Applied() >= g_cutNumber.load(std::memory_order_acquire);
		const auto tree = TreeLane::Read();
		const auto testOf = [&](const auto& a_entry) { return a_entry.gate ? a_test(a_context, a_entry.key) : kNoGateHit; };
		const auto aboveOf = [&](std::uint32_t a_at) {
			walk.clear();
			for (auto at = a_at; at != kNoEntry && !memo.contains(at); at = tree->entries[at].parent)
				walk.push_back(at);
			for (auto it = walk.rbegin(); it != walk.rend(); ++it) {
				const auto& entry = tree->entries[*it];
				const std::uint32_t own = entry.world ? kNoGateHit : testOf(entry);
				Above above;
				if (entry.parent == kNoEntry) {
					above = { entry.world ? nullptr : entry.key, own, 0, entry.world };
				} else {
					const Above up = memo.find(entry.parent)->second;
					above = { up.last ? up.last : (entry.world ? nullptr : entry.key), own != kNoGateHit ? own : up.hit, up.steps + 1, up.world };
				}
				memo.emplace(*it, above);
			}
			return memo.find(a_at)->second;
		};
		std::uint64_t pending = 0;
		for (std::size_t i = 0; i < a_objects.size(); ++i) {
			const void* object = a_objects[i];
			auto& out = a_out[i];
			out = { ChainState::Unknown, kNoGateHit, object };
			const auto* entry = object && tree ? tree->Find(object) : nullptr;
			if (!entry) {
				if (object && !applied) {
					out.state = ChainState::Pending;
					++pending;
				}
				continue;
			}
			// The object itself is always on its chain, in the world or not.
			const std::uint32_t own = testOf(*entry);
			out.hit = own;
			bool world = entry->world;
			if (entry->parent != kNoEntry) {
				const Above up = aboveOf(entry->parent);  // lifetime-ok: a tree entry's index
				world = up.world;
				if (up.steps + 1 > Engine::kMaxParentDepth) {
					// The chain is cut short of the top: walk it as GateFactsOf does.
					world = tree->Above(*entry, Engine::kMaxParentDepth, [&](const auto& a_node) {
						if (out.hit == kNoGateHit)
							out.hit = testOf(a_node);
						out.top = a_node.key;
					});
				} else if (world) {
					if (own == kNoGateHit)
						out.hit = up.hit;
					if (up.last)
						out.top = up.last;
				}
			}
			if (!world) {
				out = { ChainState::OutOfWorld, own, object };
				continue;
			}
			out.state = ChainState::Known;
		}
		if (pending)
			g_gatesPending.fetch_add(pending, std::memory_order_relaxed);
	}

	void Keep(std::shared_ptr<const Kept> a_kept)
	{
		if (!a_kept)
			return;
		KeptSlot().Post(std::make_unique<std::shared_ptr<const Kept>>(std::move(a_kept)));
		Wake();
	}

	void NoteMissing(ReadKind a_kind) noexcept
	{
		g_stats.readMissing[static_cast<std::size_t>(a_kind)].fetch_add(1, std::memory_order_relaxed);
	}

	void NoteFade(const void* a_fadeNode)
	{
		if (!a_fadeNode)
			return;
		const Engine::LiveReads::HookScope hook;
		ValueLane::PublishNode(*static_cast<const RE::NiAVObject*>(a_fadeNode));
	}

	void NoteUpdate(const SceneCapture::Update& a_update)
	{
		using NodeField = SceneCapture::NodeRecord::Field;
		using PropertyField = SceneCapture::PropertyRecord::Field;
		using GeometryField = SceneCapture::GeometryRecord::Field;
		const auto fields = a_update.fields;
		const Engine::LiveReads::HookScope hook;
		if (const auto* node = std::get_if<SceneCapture::NodeRecord>(&a_update.record)) {
			const bool flags = fields & (NodeField::kHidden | NodeField::kFlags);
			if (flags)
				LightLane::Written(node->key);
			constexpr auto kFade = NodeField::kFadeCurrent | NodeField::kFadeLevel | NodeField::kFadeDoor | NodeField::kFadeNear | NodeField::kFadeFar | NodeField::kFade109 | NodeField::kFadeType;
			// Of the flags only kIgnoreFade is kept, a fade node's.
			if (node->key && ((fields & kFade) || flags))
				ValueLane::PublishIfFade(node->key);
		} else if (const auto* property = std::get_if<SceneCapture::PropertyRecord>(&a_update.record); property && property->key) {
			const auto& live = *static_cast<const RE::BSShaderProperty*>(property->key);
			if (fields & (PropertyField::kFlags | PropertyField::kFadeNode))
				ValueLane::PublishFlags(live);
			if (fields & (PropertyField::kMaterial | PropertyField::kMaterialAlpha))
				ValueLane::PublishMaterialAlpha(live);
		} else if (const auto* alpha = std::get_if<SceneCapture::AlphaRecord>(&a_update.record); alpha && alpha->key) {
			if (fields & SceneCapture::AlphaRecord::kFlags)
				ValueLane::PublishAlpha(*static_cast<const RE::NiAlphaProperty*>(alpha->key));
		} else if (const auto* geometry = std::get_if<SceneCapture::GeometryRecord>(&a_update.record); geometry && geometry->key) {
			if (fields & (GeometryField::kProperty | GeometryField::kAlpha | GeometryField::kLayer))
				ValueLane::PublishPointers(*static_cast<const RE::BSGeometry*>(geometry->key));
		}
	}

	namespace
	{
		struct ParticleKey
		{
			const void* key = nullptr;
			bool alone = false;  // the object's own bound, else what answers to the key
			auto operator<=>(const ParticleKey&) const = default;
			void Publish() const
			{
				if (!alone) {
					PublishBounds(key);
					return;
				}
				const Engine::LiveReads::HookScope hook;
				ValueLane::PublishObject(key);
			}
		};

		// The Particles job: the keys its systems' updates named, published at its end.
		std::atomic<std::uint32_t> g_inParticlesJob{ 0 };
		struct ParticleTag;
		using ParticleLogs = org::async::ThreadLogs<ParticleTag, ParticleKey>;

		/**
		* @brief What a particle system's update wrote: the bounds of its reference's objects or, without one, its own and those of the nodes above it.
		* Under a root outside the world it is the particle manager's, which updates all that the root holds.
		*/
		void ParticleKeys(const RE::NiAVObject& a_system, std::vector<ParticleKey>& a_out)
		{
			const auto from = a_out.size();
			a_out.push_back({ &a_system });
			const RE::NiAVObject* top = nullptr;
			for (const RE::NiAVObject* at = &a_system; at; at = at->parent) {  // lifetime-ok: in a_system's update
				top = at;
				if (const void* owner = at->GetUserData()) {
					a_out.resize(from);
					a_out.push_back({ owner });
					return;
				}
				if (at != &a_system)
					a_out.push_back({ at, true });
			}
			if (top != SceneCapture::WorldRoot()) {
				a_out.resize(from);
				a_out.push_back({ top });
			}
		}

		void OnParticlesJob(const SWF_EventHeader* a_event, std::uintptr_t*, void*)
		{
			if (SceneWriter::IsPre(a_event)) {
				g_inParticlesJob.fetch_add(1, std::memory_order_acq_rel);
				return;
			}
			if (g_inParticlesJob.fetch_sub(1, std::memory_order_acq_rel) != 1)
				return;
			std::vector<ParticleKey> keys;
			// TakeAll allows one collector, and two jobs can't overlap: the engine starts an update's job lists only after its wait for the
			// last update's has seen every list end (the lane's join is that wait), and Particles is one job of one list.
			(void)ParticleLogs::TakeAll([&](const ParticleKey& a_key, std::span<const std::byte>) { keys.push_back(a_key); });
			std::ranges::sort(keys);
			keys.erase(std::ranges::unique(keys).begin(), keys.end());
			for (const auto& key : keys)
				key.Publish();
		}
	}

	void NoteParticleSystem(const RE::NiAVObject* a_system)
	{
		if (!a_system)
			return;
		thread_local std::vector<ParticleKey> t_keys;
		t_keys.clear();
		ParticleKeys(*a_system, t_keys);
		if (g_inParticlesJob.load(std::memory_order_acquire)) {
			for (const auto& key : t_keys)
				(void)ParticleLogs::Append(key);
			// The job may have taken its keys before these were in: then they are published here too. A read-modify-write, so that the job's
			// end either comes later and sees the keys, or is seen here.
			if (g_inParticlesJob.fetch_add(0, std::memory_order_acq_rel))
				return;
		}
		for (const auto& key : t_keys)
			key.Publish();
	}

	namespace
	{
		bool MainScene(const void* a_node)
		{
			const auto* state = globals::game::smState;
			return a_node && state && state->shadowSceneNode[0] == a_node;
		}

		/**
		* @brief SWF_HOOK_PROPERTIES_SET_FADE_NODE's POST: the fade node of every shader property under the object was set (an arrow that sticks
		* in an actor takes the actor's). The properties' fade nodes are taken now, on the writing thread.
		*/
		void OnPropertiesSetFadeNode(const SWF_EventHeader* a_event, std::uintptr_t*, void*)
		{
			auto* object = SceneWriter::Arg<RE::NiAVObject*>(a_event, 1);
			if (!object)
				return;
			const Engine::LiveReads::HookScope hook;
			Engine::ForEachLive(object, [](RE::NiAVObject& a_object, std::uint32_t) {
				const auto* geometry = a_object.AsGeometry();
				if (const auto* property = geometry ? geometry->GetGeometryRuntimeData().shaderProperty.get() : nullptr)
					ValueLane::PublishFlags(*property);
			});
		}

		/** @brief SWF_HOOK_PROCESS_QUEUED_LIGHTS' POST, once a drawn frame. */
		void OnProcessQueuedLights(const SWF_EventHeader*, std::uintptr_t*, void*) { LightLane::QueuesApplied(); }

		/** @brief SWF_HOOK_CELL_LIGHT_COLORS' POST, on the cell job's thread. */
		void OnCellLightColors(const SWF_EventHeader* a_event, std::uintptr_t*, void*) { LightLane::CellColours(SceneWriter::Arg<void*>(a_event, 0)); }

		/** @brief ShadowSceneNode::AddLight (NiLight, params) returned the light it queued. */
		void OnAddLight(const SWF_EventHeader* a_event, std::uintptr_t*, void*)
		{
			if (!MainScene(SceneWriter::Arg<void*>(a_event, 0)))
				return;
			LightLane::Track(reinterpret_cast<RE::BSLight*>(reinterpret_cast<const SWF_CallEvent*>(a_event)->result));
		}

		/** @brief ShadowSceneNode::AddLight (BSLight) queued an existing light. */
		void OnAddBSLight(const SWF_EventHeader* a_event, std::uintptr_t*, void*)
		{
			if (MainScene(SceneWriter::Arg<void*>(a_event, 0)))
				LightLane::Track(SceneWriter::Arg<RE::BSLight*>(a_event, 1));
		}

		/** @brief ShadowSceneNode::RemoveLight (BSLight): PRE notes whether the node takes removals now (allowLightRemoveQueues), POST forgets the light. */
		void OnRemoveLight(const SWF_EventHeader* a_event, std::uintptr_t* a_scratch, void*)
		{
			auto* node = SceneWriter::Arg<std::byte*>(a_event, 0);
			if (SceneWriter::IsPre(a_event)) {
				a_scratch[0] = MainScene(node) && *reinterpret_cast<const std::uint8_t*>(node + 0x300) != 0;
				return;
			}
			const auto* light = SceneWriter::Arg<const RE::NiPointer<RE::BSLight>*>(a_event, 1);
			if (a_scratch[0] && light && light->get())
				LightLane::Forget(light->get());
		}
	}

	void SubscribeWriters()
	{
		constexpr std::uint32_t kBoth = SWF_PHASE_PRE | SWF_PHASE_POST;
		SceneWriter::FollowCall(SWF_HOOK_PARTICLES_JOB, &OnParticlesJob, kBoth);
		SceneWriter::FollowCall(SWF_HOOK_ADD_LIGHT, &OnAddLight, SWF_PHASE_POST);
		SceneWriter::FollowCall(SWF_HOOK_ADD_BSLIGHT, &OnAddBSLight, SWF_PHASE_POST);
		SceneWriter::FollowCall(SWF_HOOK_REMOVE_LIGHT, &OnRemoveLight, kBoth);
		SceneWriter::FollowCall(SWF_HOOK_PROPERTIES_SET_FADE_NODE, &OnPropertiesSetFadeNode, SWF_PHASE_POST);
		SceneWriter::FollowCall(SWF_HOOK_PROCESS_QUEUED_LIGHTS, &OnProcessQueuedLights, SWF_PHASE_POST);
		SceneWriter::FollowCall(SWF_HOOK_CELL_LIGHT_COLORS, &OnCellLightColors, SWF_PHASE_POST);
	}

	void NoteLightWritten(const void* a_niLight)
	{
		if (!a_niLight)
			return;
		LightLane::Written(a_niLight);
	}

	void PublishShading(const RE::BSShaderProperty* a_property)
	{
		if (!a_property)
			return;
		const Engine::LiveReads::HookScope hook;
		ValueLane::PublishShading(*a_property);
	}

	std::optional<GateNode::Kind> GateKindOf(const RE::NiAVObject& a_node)
	{
		static const std::uintptr_t room = RE::VTABLE_BSMultiBoundRoom[0].address();
		static const std::uintptr_t shared = RE::VTABLE_BSPortalSharedNode[0].address();
		static const std::uintptr_t multiBound = RE::VTABLE_BSMultiBoundNode[0].address();
		return Engine::VtableIs(&a_node, shared)     ? std::optional(GateNode::Kind::Shared) :
		       Engine::VtableIs(&a_node, room)       ? std::optional(GateNode::Kind::Room) :
		       Engine::VtableIs(&a_node, multiBound) ? std::optional(GateNode::Kind::MultiBound) :
		                                               std::nullopt;
	}

	void PublishEmittance(const RE::NiColor* a_colour)
	{
		if (!a_colour)
			return;
		ColourWrite write{ a_colour, g_colourOrder.fetch_add(1, std::memory_order_seq_cst) + 1 };
		write.colour = { a_colour->red, a_colour->green, a_colour->blue };
		(void)ColourLogs::Append(write);
	}

	void NoteMaterialAlpha(const RE::BSShaderProperty& a_property)
	{
		const Engine::LiveReads::HookScope hook;
		ValueLane::PublishMaterialAlpha(a_property);
	}

	void PublishBounds(const void* a_key)
	{
		if (!a_key)
			return;
		const Engine::LiveReads::HookScope hook;
		ValueLane::PublishKey(a_key, false);
		LightLane::Refresh(a_key);
	}

	namespace
	{
		// The detach this thread is in takes a listed child from its parent.
		thread_local const RE::NiAVObject* t_listedLeaves = nullptr;
	}

	void NoteDetaching(const RE::NiAVObject* a_child, const RE::NiAVObject* a_parent, bool a_inWorld)
	{
		if (!a_child)
			return;
		const Engine::LiveReads::HookScope hook;
		// A child in a portal graph's always-render list stays in the world without a parent: the engine draws it from the list.
		const bool listed = AlwaysRender::Listed(a_child);
		t_listedLeaves = listed ? a_child : nullptr;
		// A child in a_parent's array that has another parent keeps that one. The particle manager's masters have none.
		if (const auto* parent = a_child->parent; !parent || parent == a_parent)  // lifetime-ok: in the detach's hook
			TreeLane::Leaving(*a_child, listed && a_inWorld);
	}

	void NoteAttached(const RE::NiAVObject* a_child, const RE::NiAVObject* a_parent, bool a_inWorld, std::uint64_t a_ticket,
		const std::shared_ptr<SceneCapture::Records>& a_captured, std::uint32_t a_slot)
	{
		if (!a_child)
			return;
		const Engine::LiveReads::HookScope hook;
		LightLane::Rekey(a_child);
		// BSParticleSystemManager's AttachChild sets no parent, so a master particle system it takes looks out of the world at its attach.
		// It is drawn as the world's, and its detach from the manager is seen in the world, so its attach is sent like one.
		static const REL::Relocation<const RE::NiRTTI*> managerRtti{ RE::BSParticleSystemManager::Ni_RTTI };
		if (!a_inWorld && a_parent && const_cast<RE::NiAVObject*>(a_parent)->GetRTTI() == managerRtti.get())
			a_inWorld = true;
		if (!a_inWorld)
			return;
		const std::shared_ptr<const SceneCapture::Records> records = a_captured ? a_captured : TreeLane::Capture(*a_child);
		auto values = ValueLane::ReadAttached(*a_child, a_ticket, records);
		if (const auto* parent = a_child->parent)  // lifetime-ok: in the attach's hook
			TreeLane::Attached(*a_child, *parent, a_slot, a_ticket, records, std::move(values));
		else
			TreeLane::Attached(*a_child, AlwaysRender::Listed(a_child) || GeometryRoots::Listed(a_child) ? TreeLane::Root::Listed : TreeLane::Root::Particles, a_ticket, records,
				std::move(values));
	}

	void NoteBound(const RE::NiAVObject& a_node)
	{
		const Engine::LiveReads::HookScope hook;
		ValueLane::PublishNode(a_node);
	}

	void NoteSlots(const RE::NiNode& a_node)
	{
		const Engine::LiveReads::HookScope hook;
		if (SceneCapture::InWorld(&a_node))
			TreeLane::Slots(a_node);
	}

	void NoteWorldRoot(const RE::NiAVObject& a_root, const std::shared_ptr<SceneCapture::Records>& a_captured)
	{
		TreeLane::Attached(a_root, TreeLane::Root::World, a_captured->sequence, a_captured, ValueLane::ReadAttached(a_root, a_captured->sequence, a_captured));
		// Never freed, and nothing attaches it.
		if (const auto* shared = static_cast<const RE::NiAVObject*>(Engine::EmptyFadeNode())) {
			const auto number = SceneCapture::NextSequence();
			const auto records = TreeLane::Capture(*shared);
			TreeLane::Attached(*shared, TreeLane::Root::Shared, number, records, ValueLane::ReadAttached(*shared, number, records));
		}
	}

	void NoteDetached(const RE::NiAVObject& a_child, const RE::NiAVObject& a_parent)
	{
		const Engine::LiveReads::HookScope hook;
		TreeLane::Left(a_child, a_parent);
		// The list alone draws it now. Its subtree came into the world with this when the parent was out of it, and an attach above on another thread
		// may have captured it under the parent since this detach began.
		if (std::exchange(t_listedLeaves, nullptr) == &a_child)
			NoteAlwaysRender(a_child, true);
	}

	void NoteAlwaysRender(const RE::NiAVObject& a_root, bool a_listed)
	{
		// A root with a parent joins and leaves the world by its child edits: a cell's category nodes, which the list also holds, or a
		// reference whose detach from its room is still queued (NoteDetaching keeps it in the world at that detach).
		if (a_root.parent)  // lifetime-ok: in the list writer's event, which holds the root
			return;
		const Engine::LiveReads::HookScope hook;
		if (!a_listed) {
			TreeLane::Leaving(a_root, false);
			return;
		}
		SceneCapture::HoldSequence("a listed root's capture", &a_root, [&] {
			const auto ticket = SceneCapture::NextSequence();
			const auto records = TreeLane::Capture(a_root);
			TreeLane::Attached(a_root, TreeLane::Root::Listed, ticket, records, ValueLane::ReadAttached(a_root, ticket, records));
		});
	}

	bool ReadLight(const RE::BSLight& a_light, LightRecord& a_out)
	{
		const auto step = Simulation::Publication::Newest();
		const auto* scene = step ? step->Table<SceneStep>() : nullptr;
		const auto* lights = scene ? scene->lights.get() : nullptr;
		const auto it = lights ? lights->find(&a_light) : SceneStep::Lights::const_iterator{};
		if (!lights || it == lights->end()) {
			// A light queued after the seal takes the newest values its events left (the tracked record), not the engine's.
			if (const auto* record = LightLane::Newest(&a_light); record && !record->mainOwned) {
				a_out = *record;
				return true;
			}
			g_stats.lightsMissing.fetch_add(1, std::memory_order_relaxed);
			return false;
		}
		if (it->second.mainOwned)
			return false;
		a_out = it->second;
		LightLane::Compare(a_light, a_out);
		return true;
	}

	std::string Stats()
	{
		const auto load = [](const std::atomic<std::uint64_t>& a_value) { return a_value.load(std::memory_order_relaxed); };
		const auto mean = [](std::uint64_t a_ns, std::uint64_t a_count) { return a_count ? a_ns / 1000.0 / a_count : 0.0; };
		const auto passes = load(g_stats.passes), cuts = load(g_stats.cuts);
		std::string out = fmt::format(
			"the lane: {} passes ({:.1f} us mean, {:.1f} us max); {} cuts, {:.1f} us mean until the table is there ({:.1f} us max); rows without another half: movers {}, "
			"written or settling {}, roots' dependents {}; {} lights with no record",
			passes, mean(load(g_stats.passNs), passes), load(g_stats.passMaxNs) / 1000.0, cuts, mean(load(g_stats.tableNs), cuts), load(g_stats.tableMaxNs) / 1000.0,
			load(g_stats.readMissing[0]), load(g_stats.readMissing[1]), load(g_stats.readMissing[2]), load(g_stats.lightsMissing));
		out += ValueLane::Stats();
		if (const auto checked = load(LightLane::g_counts.checked))
			out += fmt::format("; {} lights checked, {} changed with no hook", checked, load(LightLane::g_counts.unreported));
		if (const auto doubted = load(LightLane::g_counts.doubted))
			out += fmt::format("; {} reads of lights whose values changed with no hook", doubted);
		out += "; " + Engine::LiveReads::Line();
		if (g_treeCheck.every)
			out += fmt::format("; tree checks: {} ({} too early; {} objects, {:.1f} ms each), {} differences", load(g_treeCheck.checks), load(g_treeCheck.early), load(g_treeCheck.values),
				mean(load(g_treeCheck.ns), load(g_treeCheck.checks)) / 1000.0, load(g_treeCheck.differences));
		return out;
	}
}
