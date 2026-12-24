// Checks the local shadow lights' events against the casters the CPU pipeline culls (ShadowEventCheck.h).
//
// A commit makes a record per view: the casters its culls kept, and the rows they are drawn with. For each view it holds the record of
// the render in which the events last had the map drawn, with a point light's held radius. When the events keep the map, the new record
// must be the same as that one. When they do not, the two may still be the same, and the map is then drawn for nothing.
//
// The view's last cull lists the casters, and the frame values' upload hands over the rows. Whichever comes second compares. The render
// thread waits for neither: a record that is not complete when another is compared with it counts as not compared.

// Main/Resources.h goes first because volk must come before every Vulkan header.
#include "SceneRenderer/Render/Main/Resources.h"
#include "SceneRenderer/Render/Internal.h"
#include "SceneRenderer/Render/Direct/ShadowEventCheck.h"
#include "SceneRenderer/Gpu/DrawnChanges.h"
#include "SceneRenderer/Gpu/ShadowEvents.h"
#include "Utils/Zones.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <map>
#include <string>
#include <tuple>
#include <utility>

namespace SceneRenderer::Direct::detail
{
	namespace
	{
		using ShadowEvents::Reason;

		/** @brief How a caster differs between two records. */
		enum class Difference : std::uint8_t
		{
			Appeared,
			Gone,
			Faded,  // gone, and its root fades
			Edge,   // came or went where only the flickering radius decides: a map with the held radius has it
			Draw,   // its sequences
			Level,  // its LOD ranges
			Pipeline,
			IndexPool,  // its indices' place in the pool
			Place,      // its world or bound
			Pose,       // its bones
			Material,   // an alpha-tested caster's texture or texcoords
			kCount
		};
		constexpr std::array<const char*, static_cast<std::size_t>(Difference::kCount)> kDifferences{ "appeared", "gone", "gone in a fade", "radius edge", "draw", "level",
			"pipeline", "index pool", "place", "pose", "material" };

		enum class Kind : std::uint8_t
		{
			Face,
			Wind,
			LodSkin,
			Skin,
			AlphaTested,
			Plain,
			kCount
		};
		constexpr std::array<const char*, static_cast<std::size_t>(Kind::kCount)> kKinds{ "face", "wind", "LOD skin", "skin", "alpha-tested", "plain" };

		struct Caster
		{
			std::uint32_t object = 0, root = 0;  // the root's slot + 1
			std::uint32_t boneFirst = 0, boneRows = 0;
			Kind kind = Kind::Plain;
			// Hashes, but for the pipeline.
			std::uint64_t draw = 0, level = 0, pool = 0, material = 0, place = 0, pose = 0;
			std::uint32_t pipeline = ~0u;
			std::array<float, 4> bound{};

			auto Order() const { return std::tie(object, draw); }
		};

		/** @brief What a view was drawn from. Not written any more once it is ready. */
		struct Record
		{
			std::array<float, 4> sphere{};  // a point light's, else radius 0
			std::vector<Caster> casters;    // sorted
			std::atomic<bool> ready{ false };
			std::atomic<bool> stale{ false };  // a later record differed while the events kept the map
		};

		/** @brief Since the last report. Any thread adds. */
		struct Counts
		{
			std::atomic<std::uint64_t> kept{ 0 }, stale{ 0 }, onsets{ 0 }, edges{ 0 }, drawn{ 0 }, notCompared{ 0 };
			std::array<std::array<std::atomic<std::uint64_t>, static_cast<std::size_t>(Kind::kCount)>, static_cast<std::size_t>(Difference::kCount)> differences{};
			std::array<std::atomic<std::uint64_t>, static_cast<std::size_t>(Reason::kCount)> needless{};
		};
		Counts counts;

		struct LightView
		{
			std::shared_ptr<Record> drawn;
			std::uint64_t commit = 0;
		};
		/** @brief Render thread. */
		struct LightViews
		{
			std::map<std::tuple<const void*, std::uint32_t>, LightView> views;  // by light, a key only, and descriptor
			std::uint64_t commit = 0;
		};
		LightViews& Held()
		{
			static LightViews state;
			return state;
		}

		std::uint64_t HashOf(const void* a_data, std::size_t a_bytes) { return ankerl::unordered_dense::detail::wyhash::hash(a_data, a_bytes); }
		void Mix(std::uint64_t& a_hash, std::uint64_t a_value) { a_hash = ankerl::unordered_dense::detail::wyhash::mix(a_hash ^ a_value, 0x9E3779B97F4A7C15ull); }

		/** @brief Whether only the light's radius, which differs between the records, may decide that a_caster is in one of them alone. */
		bool AtEdge(const Record& a_first, const Record& a_second, const Caster& a_caster)
		{
			const auto [least, most] = std::minmax(a_first.sphere[3], a_second.sphere[3]);
			if (least == most)
				return false;
			constexpr float kMargin = 2.0f;
			const float dx = a_caster.bound[0] - a_second.sphere[0], dy = a_caster.bound[1] - a_second.sphere[1], dz = a_caster.bound[2] - a_second.sphere[2];
			const float reach = std::sqrt(dx * dx + dy * dy + dz * dz) - a_caster.bound[3];
			return reach >= least - kMargin && reach <= most + kMargin;
		}

		/** @brief Visits the casters that differ, as (difference, caster). */
		template <class F>
		void Compare(const Record& a_was, const Record& a_now, const CullFrame& a_frame, F&& a_visit)
		{
			const auto left = [&](const Caster& a_caster) {
				const bool fades = a_caster.root && a_caster.root <= a_frame.rootWords.size() && (a_frame.rootWords[a_caster.root - 1] & kRootFading);
				a_visit(AtEdge(a_was, a_now, a_caster) ? Difference::Edge : fades ? Difference::Faded :
																					Difference::Gone,
					a_caster);
			};
			auto was = a_was.casters.begin();
			const auto end = a_was.casters.end();
			for (const auto& now : a_now.casters) {
				for (; was != end && was->object < now.object; ++was)
					left(*was);
				if (was == end || was->object != now.object) {
					a_visit(AtEdge(a_was, a_now, now) ? Difference::Edge : Difference::Appeared, now);
					continue;
				}
				const auto& before = *was++;
				if (before.draw != now.draw)
					a_visit(Difference::Draw, now);
				else if (before.level != now.level)
					a_visit(Difference::Level, now);
				if (before.pipeline != now.pipeline)
					a_visit(Difference::Pipeline, now);
				if (before.pool != now.pool)
					a_visit(Difference::IndexPool, now);
				if (before.place != now.place)
					a_visit(Difference::Place, now);
				if (before.pose != now.pose)
					a_visit(Difference::Pose, now);
				if (before.material != now.material)
					a_visit(Difference::Material, now);
			}
			for (; was != end; ++was)
				left(*was);
		}

		void Report()
		{
			const auto take = [](std::atomic<std::uint64_t>& a_value) { return a_value.exchange(0, std::memory_order_relaxed); };
			std::string differences, needless;
			for (std::size_t d = 0; d < kDifferences.size(); ++d)
				for (std::size_t k = 0; k < kKinds.size(); ++k)
					if (const auto count = take(counts.differences[d][k]))
						differences += fmt::format("{}{} {} {}", differences.empty() ? "" : ", ", kKinds[k], kDifferences[d], count);
			for (std::size_t r = 0; r < counts.needless.size(); ++r)
				if (const auto count = take(counts.needless[r]))
					needless += fmt::format("{}{} {}", needless.empty() ? "" : ", ", ShadowEvents::NameOf(static_cast<Reason>(r)), count);
			logger::info("[DCLF] shadow event check: {} views kept, of which {} would show old casters, starting {} times ({}); {} differ only at the held radius' edge; {} views drawn by an event, the same as before: {}; {} not compared",
				take(counts.kept), take(counts.stale), take(counts.onsets), differences.empty() ? "none" : differences, take(counts.edges), take(counts.drawn),
				needless.empty() ? "none" : needless, take(counts.notCompared));
		}
	}

	struct ShadowEventTest
	{
		std::shared_ptr<Record> was;  // null when there is none
		std::shared_ptr<Record> now;
		Reason reason = Reason::Kept;
		const void* light = nullptr;
		std::shared_ptr<const CullFrame> frame;
		bool listed = false;  // written by the last cull: every batch had arrived
		// Written by the upload. Null after a failed one.
		org::async::KeptElements<BindlessPlacement> placements;
		org::async::KeptElements<FrameValues::PaletteRow> palettes;
		std::atomic<std::uint32_t> pending{ 2 };

		void Arrive()
		{
			if (pending.fetch_sub(1, std::memory_order_acq_rel) != 1)
				return;
			DCLF_ZONE("CS.DCLF.Cpu.ShadowEventCheck");
			if (TakeRows())
				now->ready.store(true, std::memory_order_release);
			Judge();
			// The next upload would copy whole arrays that are still held.
			placements = nullptr;
			palettes = nullptr;
			frame = nullptr;
		}

		bool TakeRows()
		{
			if (!listed || !placements || !palettes)
				return false;
			for (auto& caster : now->casters) {
				if (caster.object >= placements->size() || std::size_t(caster.boneFirst) + caster.boneRows > palettes->size())
					return false;
				const auto& row = (*placements)[caster.object];
				caster.place = HashOf(row.world, sizeof(row.world));
				Mix(caster.place, HashOf(row.bound, sizeof(row.bound)));
				std::copy_n(row.bound, 4, caster.bound.begin());
				for (std::uint32_t b = 0; b < caster.boneRows; ++b)
					Mix(caster.pose, HashOf(&(*palettes)[caster.boneFirst + b], sizeof(FrameValues::PaletteRow)));
			}
			return true;
		}

		void Judge()
		{
			const bool kept = reason == Reason::Kept;
			// A reason of the view itself says nothing about its casters, and wind and faces move without a changed row.
			if (!kept && (reason < Reason::Light || reason == Reason::Wind || reason == Reason::Face))
				return;
			if (!was || !was->ready.load(std::memory_order_acquire) || !now->ready.load(std::memory_order_relaxed)) {
				counts.notCompared.fetch_add(1, std::memory_order_relaxed);
				return;
			}
			std::uint32_t edges = 0, others = 0;
			// The first render of a stale map names what differs. The later ones have the same casters.
			const bool known = was->stale.load(std::memory_order_relaxed);
			static std::atomic<std::uint32_t> logged{ 0 };
			Compare(*was, *now, *frame, [&](Difference a_difference, const Caster& a_caster) {
				if (a_difference == Difference::Edge) {
					++edges;
					return;
				}
				++others;
				if (!kept || known)
					return;
				counts.differences[static_cast<std::size_t>(a_difference)][static_cast<std::size_t>(a_caster.kind)].fetch_add(1, std::memory_order_relaxed);
				if (logged.fetch_add(1, std::memory_order_relaxed) < 32)
					logger::warn("[DCLF] shadow event check: no event for object {} ({}, root {}) at ({:.0f} {:.0f} {:.0f}) radius {:.0f}: {}, light {} at ({:.0f} {:.0f} {:.0f}) radius {:.0f}", a_caster.object,
						kKinds[static_cast<std::size_t>(a_caster.kind)], static_cast<std::int64_t>(a_caster.root) - 1, a_caster.bound[0], a_caster.bound[1], a_caster.bound[2], a_caster.bound[3],
						kDifferences[static_cast<std::size_t>(a_difference)], light, now->sphere[0], now->sphere[1], now->sphere[2], now->sphere[3]);
			});
			if (!kept) {
				counts.drawn.fetch_add(1, std::memory_order_relaxed);
				if (!others)
					counts.needless[static_cast<std::size_t>(reason)].fetch_add(1, std::memory_order_relaxed);
				return;
			}
			counts.kept.fetch_add(1, std::memory_order_relaxed);
			counts.edges.fetch_add(edges && !others ? 1 : 0, std::memory_order_relaxed);
			if (others) {
				counts.stale.fetch_add(1, std::memory_order_relaxed);
				if (!was->stale.exchange(true, std::memory_order_relaxed))
					counts.onsets.fetch_add(1, std::memory_order_relaxed);
			}
		}
	};

	namespace
	{
		/** @brief The view's last cull: its casters as the site will draw them, but for their rows. */
		void ListCasters(ShadowEventTest& a_test, const SiteRun& a_run, SiteView& a_site, std::span<const std::uint32_t> a_pipelines,
			const KeptView<Draws::ShadowMaterialRow>& a_materials)
		{
			DCLF_ZONE("CS.DCLF.Cpu.ShadowEventCasters");
			const auto& frame = a_run.cullFrame;
			if (!frame || !frame->tables || !DrainedAll(a_site))
				return;
			a_test.frame = frame;
			const auto& tables = *frame->tables;
			const auto& set = *a_run.slot->set;
			const auto& firsts = a_run.slot->poolFirsts;
			auto& casters = a_test.now->casters;
			for (const auto* culled : a_site.arrived) {
				if (!culled)
					return;
				const auto& batch = *culled->batch;
				for (std::uint32_t i = 0; i < culled->count; ++i) {
					const std::uint32_t lane = culled->lanes[i];
					Caster caster{ .object = culled->objectWords[i] & kObjectIndexMask };
					if (caster.object >= tables.objects.size())
						return;
					caster.root = batch.fadeRoot ? batch.fadeRoot[lane] : 0u;
					const std::uint32_t bucket = batch.pipelineBucket[lane];
					caster.pipeline = bucket < a_pipelines.size() ? a_pipelines[bucket] : ~0u;
					caster.level = culled->drawMasks ? culled->drawMasks[i] : ~0ull;
					const std::uint32_t sequences = batch.sequenceCount ? batch.sequenceCount[lane] : 1u;
					bool tested = false;
					for (std::uint32_t s = 0; s < sequences; ++s) {
						const auto* sequence = set.Sequence(batch.sequence[lane] + s);
						const auto* args = set.Args(batch.sequence[lane] + s);
						if (!sequence || !args)
							return;
						// A row's place says nothing: its contents are compared.
						auto draw = *sequence;
						draw.materialRowAddress = 0;
						Mix(caster.draw, HashOf(&draw, sizeof(draw)));
						Mix(caster.draw, HashOf(args, sizeof(*args)));
						if (args->geometrySlot < firsts.size())
							Mix(caster.pool, firsts[args->geometrySlot]);
						if (args->geometrySlot < set.indexContents.size())
							Mix(caster.draw, set.indexContents[args->geometrySlot]);
						// Row 0 is the plain row, of every caster without alpha testing.
						if (const std::uint64_t row = sequence->materialRowAddress / sizeof(Draws::ShadowMaterialRow)) {
							tested = true;
							if (const auto* material = a_materials.At(static_cast<std::size_t>(row))) {
								Mix(caster.material, HashOf(material->texcoord.data(), sizeof(material->texcoord)));
								Mix(caster.material, material->diffuse);
							}
						}
					}
					if (caster.object < tables.boneRows.size() && tables.boneRows[caster.object]) {
						caster.boneRows = tables.boneRows[caster.object];
						caster.boneFirst = PaletteRowsOf(tables.boneOffset[caster.object], caster.boneRows).current;
					}
					const bool face = caster.object < tables.streamRow.size() && tables.streamRow[caster.object] != kNoStreamRow;
					const bool wind = (tables.objects[caster.object].flags & kFeatureObjectFlags & ~(kObjectFadeTest | kObjectHeightTest)) != 0;
					caster.kind = face                                             ? Kind::Face :
					              wind                                             ? Kind::Wind :
					              batch.ranges && (batch.ranges[lane] & kRangeLod) ? Kind::LodSkin :
					              caster.boneRows                                  ? Kind::Skin :
					              tested                                           ? Kind::AlphaTested :
					                                                                 Kind::Plain;
					casters.push_back(caster);
				}
			}
			std::ranges::sort(casters, {}, &Caster::Order);
			a_test.listed = true;
		}
	}

	ShadowEventCheck::ShadowEventCheck() { ++Held().commit; }

	void ShadowEventCheck::Add(SiteRun& a_run, SiteView& a_site, const Draws::PendingView& a_view, std::span<const std::uint32_t> a_pipelines,
		const KeptView<Draws::ShadowMaterialRow>& a_materials)
	{
		if ((a_site.type != ViewType::Point && a_site.type != ViewType::Spot) || a_view.focus || a_view.casterClass)
			return;
		const auto* source = ShadowViews::Rendered().At(a_view.viewId);
		const auto* verdict = source && source->light ? ShadowEvents::VerdictOf(source->light) : nullptr;
		if (!verdict)
			return;
		auto& state = Held();
		auto& view = state.views[{ source->light, source->descriptor }];
		view.commit = state.commit;
		auto test = std::make_shared<ShadowEventTest>();
		test->light = source->light;
		test->reason = verdict->held;
		test->was = view.drawn;
		test->now = std::make_shared<Record>();
		if (a_view.parabolic)
			test->now->sphere = a_view.parabolicSphere;
		if (test->reason != Reason::Kept)
			view.drawn = test->now;
		tests.push_back(test);
		// The cull that opens the latch holds the slot, and so all that the list is read from.
		a_site.drawable->Then([test, run = &a_run, site = &a_site, a_pipelines, a_materials] {
			ListCasters(*test, *run, *site, a_pipelines, a_materials);
			test->Arrive();
		});
	}

	void ShadowEventCheck::Finish()
	{
		if (!tests.empty())
			FrameValues::Get().AfterValues([tests = std::move(tests)](const DrawnChanges& a_changes) {
				for (const auto& test : tests) {
					test->placements = a_changes.Placements();
					test->palettes = a_changes.Palettes();
					test->Arrive();
				}
			});
		auto& state = Held();
		if (state.commit % 600 == 0) {
			std::erase_if(state.views, [&](const auto& a_entry) { return a_entry.second.commit + 600 < state.commit; });
			Report();
		}
	}
}
