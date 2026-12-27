// The main thread's reads, and the batches they go to the scene lane in (HiddenSweep.h).

#include "SceneRenderer/EngineAccess/Capture/HiddenSweep.h"

#include "EnginePorts/MainTick.h"
#include "SceneRenderer/EngineAccess/Capture/GeometryRoots.h"
#include "SceneRenderer/EngineAccess/Capture/HiddenSweepRules.h"
#include "SceneRenderer/EngineAccess/Capture/SceneCapture.h"
#include "SceneRenderer/EngineAccess/LiveReads.h"
#include "SceneRenderer/EngineAccess/Walkers.h"
#include "SceneRenderer/Gpu/SceneLightLane.h"
#include "SceneRenderer/Scene/FrameView/FrameView.h"
#include "SceneRenderer/Shading/FrameGlobals.h"
#include "Testing/Testing.h"
#include "Utils/Switches.h"
#include "Utils/Zones.h"

#include <Render/Runtime/PushStack.h>
#include <ankerl/unordered_dense.h>

#include <atomic>
#include <chrono>

namespace SceneRenderer::HiddenSweep
{
	namespace
	{
		using Clock = std::chrono::steady_clock;

		/** @brief The live scene graph, for the cursor. Main thread, where nothing else changes it. */
		struct LiveTree
		{
			using Object = RE::NiAVObject;
			static std::uint32_t Slots(RE::NiAVObject& a_object)
			{
				const auto* node = a_object.AsNode();
				return node ? static_cast<std::uint32_t>(Engine::Children(*node).size()) : 0u;
			}
			static RE::NiAVObject* Child(RE::NiAVObject& a_object, std::uint32_t a_slot)
			{
				return Engine::Children(*a_object.AsNode())[a_slot].get();
			}
		};
		using Cursor = TreeCursor<LiveTree, Engine::kMaxParentDepth>;

		std::atomic<bool> g_on{ false };
		std::atomic<std::uint32_t> g_site{ ~0u };
		std::atomic<bool> g_many{ false };  // the last batch judged had many wrong bits

		// Leaked with the process: the scene lane may still hold one at its end.
		using Batches = org::runtime::IntrusiveStack<Batch, &Batch::next, org::runtime::QueueTeardown::Leak>;
		constexpr std::size_t kBatches = 8;
		std::array<Batch, kBatches> g_batches;
		Batches g_read;      // to the lane
		Batches g_returned;  // to the main thread

		// The lane's: taken and not judged yet, oldest first.
		Batch* g_waiting = nullptr;

		// ---- Counts: one thread adds, any thread reads ----

		void Add(std::atomic<std::uint64_t>& a_sum, std::uint64_t a_value) { a_sum.fetch_add(a_value, std::memory_order_relaxed); }
		void Max(std::atomic<std::uint64_t>& a_most, std::uint64_t a_value)
		{
			if (a_value > a_most.load(std::memory_order_relaxed))
				a_most.store(a_value, std::memory_order_relaxed);
		}
		std::uint64_t Nanoseconds(Clock::duration a_time) { return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(a_time).count()); }

		struct RoundCounts
		{
			std::atomic<std::uint64_t> ended{ 0 }, ns{ 0 }, longestNs{ 0 };

			RoundStats Read() const
			{
				return { ended.load(std::memory_order_relaxed), static_cast<double>(ns.load(std::memory_order_relaxed)) / 1e6, static_cast<double>(longestNs.load(std::memory_order_relaxed)) / 1e6 };
			}
		};
		struct Counts
		{
			std::atomic<std::uint64_t> updates{ 0 }, slots{ 0 }, objects{ 0 }, ns{ 0 }, longestNs{ 0 }, longestGapNs{ 0 }, noBatch{ 0 };
			std::atomic<std::uint64_t> mismatches{ 0 }, unknown{ 0 }, outranked{ 0 };
			std::array<std::atomic<std::uint32_t>, 256> byMicrosecond{};  // updates by their time, the last for all longer ones
			RoundCounts player, actors, world;
		} g_counts;

		double Median()
		{
			std::uint64_t all = 0, below = 0;
			for (const auto& count : g_counts.byMicrosecond)
				all += count.load(std::memory_order_relaxed);
			for (std::size_t i = 0; i < g_counts.byMicrosecond.size(); ++i)
				if ((below += g_counts.byMicrosecond[i].load(std::memory_order_relaxed)) * 2 > all)
					return static_cast<double>(i) + 0.5;
			return 0.0;
		}

		// ---- The main thread's ----

		/** @brief One round over a list of trees: which one it is at, and when it began. */
		struct Round
		{
			Cursor cursor;
			std::uint32_t at = 0;
			Clock::time_point began{};

			void End(RoundCounts& a_counts, Clock::time_point a_now)
			{
				at = 0;
				if (began != Clock::time_point{}) {
					const auto ns = Nanoseconds(a_now - began);
					Add(a_counts.ended, 1);
					Add(a_counts.ns, ns);
					Max(a_counts.longestNs, ns);
				}
				began = a_now;
			}
			/** @brief A pause in the reads is not part of a round. */
			void Pause() { began = {}; }
		};
		Round g_player, g_actors, g_world;
		Batch* g_free = nullptr;
		Clock::time_point g_last{};

		Batch* FreeBatch()
		{
			if (!g_free)
				g_free = g_returned.TakeAll();
			auto* batch = g_free;
			if (batch)
				g_free = std::exchange(batch->next, nullptr);
			return batch;
		}

		/** @brief One update's reads into a_batch. */
		class Reader
		{
		public:
			explicit Reader(Batch& a_batch) :
				batch(a_batch) {}

			void Read(RE::NiAVObject& a_object, bool a_firstPerson)
			{
				const bool hidden = a_object.GetFlags().any(RE::NiAVObject::Flag::kHidden);
				batch.samples[batch.count++] = Sample(&a_object, hidden);
				// Three lists on this side keep bits of their own, beside the mirror's.
				if (a_firstPerson)
					FrameGlobals::NoteFirstPersonBit(a_object, hidden);
				if (const auto* geometry = a_object.AsGeometry())
					GeometryRoots::Recheck(*geometry, Site());
				else if (!a_object.AsNode())
					ScenePublish::LightLane::Recheck(a_object, hidden);
			}

		private:
			Batch& batch;
		};

		/** @brief The player's third-person and first-person trees. Returns the slots read. */
		std::uint32_t ReadPlayer(RE::PlayerCharacter& a_player, Reader& a_reader, std::uint32_t a_most, Clock::time_point a_now)
		{
			std::uint32_t used = 0;
			while (used < a_most) {
				const bool first = g_player.at != 0;
				auto* root = a_player.Get3D1(first);
				const auto step = g_player.cursor.Walk(root, a_most - used, [&](RE::NiAVObject& a_object) {
					// The first-person root's bit says whether the view is on. The frame's capture carries it.
					if (!first || &a_object != root)
						a_reader.Read(a_object, first);
				});
				used += step.slots;
				if (!step.ended)
					break;
				if (first) {
					g_player.End(g_counts.player, a_now);
					break;
				}
				g_player.at = 1;
			}
			return used;
		}

		/** @brief The other actors near the player. An actor without 3D counts as a slot. */
		std::uint32_t ReadActors(Reader& a_reader, std::uint32_t a_most, Clock::time_point a_now)
		{
			const auto* lists = RE::ProcessLists::GetSingleton();  // engine-read: the sweep, on the main thread
			if (!lists)
				return 0;
			const auto& handles = lists->highActorHandles;
			std::uint32_t used = 0;
			while (used < a_most) {
				if (g_actors.at >= handles.size()) {
					g_actors.End(g_counts.actors, a_now);
					break;
				}
				const auto actor = handles[g_actors.at].get();
				const auto step = g_actors.cursor.Walk(actor ? actor->Get3D() : nullptr, a_most - used, [&](RE::NiAVObject& a_object) { a_reader.Read(a_object, false); });
				used += std::max(step.slots, 1u);
				if (step.ended)
					++g_actors.at;
			}
			return used;
		}

		RE::BSPortalGraph* PortalGraph(const RE::TES& a_tes)
		{
			if (auto* cell = a_tes.interiorCell) {
				const auto* loaded = cell->IsAttached() ? cell->GetRuntimeData().loadedData : nullptr;
				return loaded ? loaded->portalGraph.get() : nullptr;
			}
			const auto* world = a_tes.GetRuntimeData2().worldSpace;
			return world ? world->portalGraph.get() : nullptr;
		}

		/**
		* @brief The attached cells, all under TES::objRoot, then the parentless roots that the portal graph draws. The sky and the LOD hang elsewhere:
		* the sky's bits are captured each frame, and the LOD's gates write theirs.
		*/
		std::uint32_t ReadWorld(const RE::TES& a_tes, Reader& a_reader, std::uint32_t a_most, Clock::time_point a_now)
		{
			const auto* graph = PortalGraph(a_tes);
			const std::uint32_t roots = 1 + (graph ? static_cast<std::uint32_t>(graph->alwaysRenderChildren.size()) : 0u);
			std::uint32_t used = 0;
			while (used < a_most) {
				if (g_world.at >= roots) {
					g_world.End(g_counts.world, a_now);
					break;
				}
				auto* root = g_world.at ? graph->alwaysRenderChildren[g_world.at - 1].get() : a_tes.objRoot;
				if (g_world.at && root && root->parent)  // lifetime-ok: the graph's list holds it, on the main thread
					root = nullptr;                      // it is under objRoot
				const auto step = g_world.cursor.Walk(root, a_most - used, [&](RE::NiAVObject& a_object) { a_reader.Read(a_object, false); });
				used += std::max(step.slots, 1u);
				if (step.ended)
					++g_world.at;
			}
			return used;
		}

		/**
		* @brief The main tick's idle point: no engine job runs beside this thread, so nothing of the engine's edits the graph during the reads.
		* A paused update comes here too. Every root is looked up again each time.
		*/
		void Sweep()
		{
			auto* player = RE::PlayerCharacter::GetSingleton();  // engine-read: the sweep, on the main thread
			const auto* tes = RE::TES::GetSingleton();           // engine-read: the sweep, on the main thread
			// A load replaces the world and captures all of it.
			if (!g_on.load(std::memory_order_relaxed) || !player || !tes || !player->GetParentCell() || Scene::FrameView::LoadingMenuOpen()) {
				g_last = {};
				for (auto* round : { &g_player, &g_actors, &g_world })
					round->Pause();
				return;
			}
			DCLF_ZONE("CS.DCLF.HiddenSweep");
			const auto now = Clock::now();
			auto* batch = FreeBatch();
			if (!batch) {
				Add(g_counts.noBatch, 1);
				return;
			}
			if (g_last != Clock::time_point{})
				Max(g_counts.longestGapNs, Nanoseconds(now - g_last));
			g_last = now;
			const Engine::LiveReads::HookScope reads;
			batch->count = 0;
			// Before the reads: a store that is numbered after this may have come after them, and wins.
			batch->sequence = SceneCapture::NextSequence();
			Reader reader(*batch);
			std::uint32_t slots = ReadPlayer(*player, reader, kPlayerSlots, now);
			slots += ReadActors(reader, kActorSlots, now);
			slots += ReadWorld(*tes, reader, (g_many.load(std::memory_order_relaxed) ? kManySlots : kSlots) - slots, now);
			Add(g_counts.updates, 1);
			Add(g_counts.slots, slots);
			Add(g_counts.objects, batch->count);
			g_read.Push(batch);
			const auto ns = Nanoseconds(Clock::now() - now);
			Add(g_counts.ns, ns);
			Max(g_counts.longestNs, ns);
			g_counts.byMicrosecond[std::min<std::uint64_t>(ns / 1000, g_counts.byMicrosecond.size() - 1)].fetch_add(1, std::memory_order_relaxed);
		}
	}

	void Install(std::uint32_t a_site)
	{
		for (auto& batch : g_batches)
			g_returned.Push(&batch);
		g_site.store(a_site, std::memory_order_release);
		if (!::RenderGraph::Engine::MainTick::AddIdle("DCLF's hidden bit reads", &Sweep))
			return;
		Enable(!Switches::Off("CS_DCLF_HIDDEN_SWEEP"));
		::Testing::RegisterExitReport([] {
			const auto now = Totals();
			logger::info("{}", Describe(now, {}));
			const auto updates = static_cast<double>(std::max<std::uint64_t>(now.updates, 1));
			::Testing::SetReport("hidden_sweep", { { "updates", now.updates }, { "slots", static_cast<double>(now.slots) / updates }, { "us", now.microseconds / updates },
													 { "median_us", now.medianMicroseconds }, { "longest_us", now.longestMicroseconds }, { "mismatches", now.mismatches }, { "outranked", now.outranked },
													 { "no_batch", now.noBatch }, { "longest_gap_ms", now.longestGapMilliseconds } });
		});
	}

	void Enable(bool a_on)
	{
		g_on.store(a_on, std::memory_order_relaxed);
		logger::info("[DCLF] hidden sweep: {}", a_on ? "the main thread reads some hidden bits every update, for stores that no hook sees" : "off; a hidden bit that a mod stores itself is not seen");
	}

	std::uint32_t Site() { return g_site.load(std::memory_order_acquire); }

	Batch* Take(std::uint64_t a_floor)
	{
		// Behind what already waits, which is older.
		auto** end = &g_waiting;
		while (*end)
			end = &(*end)->next;
		*end = g_read.TakeInOrder();
		if (!g_waiting || g_waiting->sequence >= a_floor)
			return nullptr;
		auto* batch = g_waiting;
		g_waiting = std::exchange(batch->next, nullptr);
		return batch;
	}

	void Return(Batch* a_batch) { g_returned.Push(a_batch); }

	void NoteMismatch(const Mismatch& a_mismatch)
	{
		// An object that a mod writes again and again gets a second line and no more. The addresses are compared only: a new object at an old one's
		// address goes on with its count, which costs a line.
		constexpr std::uint32_t kLines = 64, kOften = 16;
		constexpr std::size_t kObjects = 1024;
		static ankerl::unordered_dense::map<const void*, std::uint32_t> times;
		static std::uint32_t lines = 0;
		Add(g_counts.mismatches, 1);
		if (lines >= kLines)
			return;
		auto it = times.find(a_mismatch.key);
		if (it == times.end()) {
			if (times.size() >= kObjects)
				return;
			it = times.emplace(a_mismatch.key, 0u).first;
		}
		const auto count = ++it->second;
		if (count != 1 && count != kOften)
			return;
		++lines;
		logger::info("[DCLF] hidden sweep: '{}' of reference {:08X} was {} by a store that no hook saw{}{}", a_mismatch.name, a_mismatch.form, a_mismatch.hidden ? "hidden" : "shown",
			count == kOften ? fmt::format(", {} times by now: something writes it all the time", kOften) : "", lines == kLines ? "; no more of these lines" : "");
	}

	void NoteJudged(std::uint32_t a_unknown, std::uint32_t a_outranked)
	{
		Add(g_counts.unknown, a_unknown);
		Add(g_counts.outranked, a_outranked);
	}

	void NoteShare(std::uint32_t a_differ, std::uint32_t a_count) { g_many.store(ManyDiffer(a_differ, a_count), std::memory_order_relaxed); }

	Stats Totals()
	{
		const auto get = [](const std::atomic<std::uint64_t>& a_count) { return a_count.load(std::memory_order_relaxed); };
		const auto& c = g_counts;
		return {
			.updates = get(c.updates),
			.slots = get(c.slots),
			.objects = get(c.objects),
			.microseconds = static_cast<double>(get(c.ns)) / 1e3,
			.medianMicroseconds = Median(),
			.longestMicroseconds = static_cast<double>(get(c.longestNs)) / 1e3,
			.longestGapMilliseconds = static_cast<double>(get(c.longestGapNs)) / 1e6,
			.noBatch = get(c.noBatch),
			.mismatches = get(c.mismatches),
			.unknown = get(c.unknown),
			.outranked = get(c.outranked),
			.player = c.player.Read(),
			.actors = c.actors.Read(),
			.world = c.world.Read(),
		};
	}

	std::string Describe(const Stats& a_now, const Stats& a_before)
	{
		const auto updates = static_cast<double>(std::max<std::uint64_t>(a_now.updates - a_before.updates, 1));
		const auto round = [](const RoundStats& a_round, const RoundStats& a_last) {
			const auto ended = a_round.ended - a_last.ended;
			return ended ? fmt::format("{:.0f} ms", (a_round.milliseconds - a_last.milliseconds) / static_cast<double>(ended)) : std::string("none ended");
		};
		return fmt::format(
			"[DCLF] hidden sweep: {:.0f} objects in {:.0f} slots and {:.1f} us an update (median {:.1f} us, longest {:.1f} us, both since the start); a round of the player {}, of the actors {}, of the world {} (longest {:.0f} ms); "
			"{} bits differed, {} reads of objects with no record, {} older than the record's; {} updates without a free batch, {:.0f} ms the longest without a read",
			static_cast<double>(a_now.objects - a_before.objects) / updates, static_cast<double>(a_now.slots - a_before.slots) / updates, (a_now.microseconds - a_before.microseconds) / updates,
			a_now.medianMicroseconds, a_now.longestMicroseconds, round(a_now.player, a_before.player), round(a_now.actors, a_before.actors), round(a_now.world, a_before.world), a_now.world.longestMilliseconds,
			a_now.mismatches - a_before.mismatches, a_now.unknown - a_before.unknown, a_now.outranked - a_before.outranked, a_now.noBatch - a_before.noBatch, a_now.longestGapMilliseconds);
	}
}
