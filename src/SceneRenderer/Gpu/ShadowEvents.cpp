// Which local shadow lights' maps may have changed (ShadowEvents.h).

#include "SceneRenderer/Gpu/ShadowEvents.h"

#include "RenderGraph/Async/LatestSlot.h"
#include "SceneRenderer/Render/Direct/Cull.h"
#include "SceneRenderer/Scene/Model/Records.h"
#include "SceneRenderer/Shading/LightingConstants.h"
#include "Snapshot/PresentationClock.h"
#include "Utils/Switches.h"
#include "Utils/Zones.h"

#include <ankerl/unordered_dense.h>
#include <xmmintrin.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstring>
#include <string>

namespace SceneRenderer::ShadowEvents
{
	namespace
	{
		using Clock = std::chrono::steady_clock;

		constexpr std::array<const char*, static_cast<std::size_t>(Reason::kCount)> kNames{ "not ready", "new", "load", "slice", "camera", "radius", "gates", "light",
			"player", "skin", "moved", "billboard", "wind", "face", "fade", "set", "material", "kept" };

		// A light's bit in a mask of lights. The game half chooses far fewer.
		constexpr std::size_t kMaxLights = 64;
		// Added to a bound's radius for rounding on world positions, as the culls add theirs.
		constexpr float kMargin = 2.0f;
		// A held radius is this much larger than the light's when it is set, and is set again when the light's is below this share of it.
		constexpr float kHeldGrow = 1.05f, kHeldShare = 0.8f;

		/** @brief Four volumes side by side. An unused lane holds nothing. */
		struct Pack
		{
			alignas(16) float x[4]{}, y[4]{}, z[4]{};
			alignas(16) float r[4]{ -FLT_MAX, -FLT_MAX, -FLT_MAX, -FLT_MAX };
			// A plane a light does not have keeps everything: no normal, and d far below any radius.
			struct Plane
			{
				alignas(16) float nx[4]{}, ny[4]{}, nz[4]{};
				alignas(16) float d[4]{ -FLT_MAX, -FLT_MAX, -FLT_MAX, -FLT_MAX };
			};
			std::array<Plane, 6> planes{};
			std::uint32_t planeMask = 0;
		};

		/** @brief What a light's map must be newer than. */
		struct LightState
		{
			const void* light = nullptr;
			std::uint64_t sample = 0;       // the last sampling job that changed it
			std::array<double, 2> times{};  // by presentation clock, the sample time of the last change that blends on it
			std::uint64_t set = 0;          // the last caster set that changed it
			std::uint64_t fade = 0;         // the last upload whose fade stage changed it
			Reason last = Reason::Light;    // the sampling job's first reason
			std::uint32_t always = 0;       // bit per Reason: it holds such a caster now
			bool fading = false;
			float radius = 0.0f;  // its volume's
		};
		/** @brief The lights as a job left them. */
		struct Published
		{
			std::uint64_t sample = 0, upload = 0, set = 0;
			std::vector<LightState> lights;
		};

		struct Seen
		{
			std::array<float, 4> bound{};
			std::array<float, 12> world{};
			bool known = false;
		};

		void JoinNews(const CasterNews& a_older, CasterNews& a_newer)
		{
			a_newer.changed.insert(a_newer.changed.begin(), a_older.changed.begin(), a_older.changed.end());
			a_newer.all = a_newer.all || a_older.all;
		}

		::RenderGraph::Frame::LatestSlot<CasterNews, ::RenderGraph::Frame::Joined<&JoinNews>> newsSlot;
		::RenderGraph::Frame::LatestSlot<std::vector<Volume>, ::RenderGraph::Frame::WholeValue> volumeSlot;
		::RenderGraph::Frame::LatestSlot<Published, ::RenderGraph::Frame::WholeValue> publishedSlot;

		// The jobs' own cost, for the report.
		struct Cost
		{
			std::atomic<std::uint64_t> jobs{ 0 }, sampled{ 0 }, tested{ 0 }, lights{ 0 }, ns{ 0 }, maxNs{ 0 };
			std::atomic<std::uint64_t> stages{ 0 }, roots{ 0 }, stageNs{ 0 };
		};
		Cost cost;

		std::uint64_t NsSince(Clock::time_point a_start)
		{
			return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - a_start).count());
		}

		/** @brief The state of the frame values' jobs. Only the one whose turn it is touches it. */
		struct Chain
		{
			std::vector<Volume> volumes;
			std::vector<Pack> packs;
			std::vector<LightState> lights;  // as volumes
			std::vector<Seen> seen;          // by object slot
			std::shared_ptr<const CasterTable> table = std::make_shared<CasterTable>();
			std::uint64_t set = 0, sample = 0, upload = 0;
			ankerl::unordered_dense::set<std::uint32_t> players;  // the slots of the player's body
			std::uint64_t windMask = 0, faceMask = 0;             // lights with such a caster
			std::vector<std::uint32_t> words;                     // by root slot, as the last fade stage left them

			std::uint8_t FlagsOf(std::uint32_t a_slot) const { return a_slot < table->objects.size() ? table->objects[a_slot] : std::uint8_t{ 0 }; }

			/** @brief The lights whose volume meets a bound. */
			std::uint64_t Meets(const std::array<float, 4>& a_bound) const
			{
				if (a_bound[3] < 0.0f)
					return 0;  // a hidden row, which every cull drops
				const __m128 x = _mm_set1_ps(a_bound[0]), y = _mm_set1_ps(a_bound[1]), z = _mm_set1_ps(a_bound[2]);
				const __m128 radius = _mm_set1_ps(a_bound[3] + kMargin);
				const __m128 out = _mm_sub_ps(_mm_setzero_ps(), radius);
				std::uint64_t mask = 0;
				for (std::size_t p = 0; p < packs.size(); ++p) {
					const auto& pack = packs[p];
					const __m128 dx = _mm_sub_ps(x, _mm_load_ps(pack.x)), dy = _mm_sub_ps(y, _mm_load_ps(pack.y)), dz = _mm_sub_ps(z, _mm_load_ps(pack.z));
					const __m128 reach = _mm_add_ps(_mm_load_ps(pack.r), radius);
					const __m128 distance = _mm_add_ps(_mm_add_ps(_mm_mul_ps(dx, dx), _mm_mul_ps(dy, dy)), _mm_mul_ps(dz, dz));
					// The second test drops the unused lanes, whose reach is negative.
					__m128 in = _mm_and_ps(_mm_cmple_ps(distance, _mm_mul_ps(reach, reach)), _mm_cmpge_ps(reach, _mm_setzero_ps()));
					for (std::uint32_t k = 0; k < pack.planes.size() && _mm_movemask_ps(in); ++k) {
						if (!((pack.planeMask >> k) & 1u))
							continue;
						const auto& plane = pack.planes[k];
						const __m128 along = _mm_add_ps(_mm_add_ps(_mm_mul_ps(x, _mm_load_ps(plane.nx)), _mm_mul_ps(y, _mm_load_ps(plane.ny))), _mm_mul_ps(z, _mm_load_ps(plane.nz)));
						in = _mm_and_ps(in, _mm_cmpgt_ps(_mm_sub_ps(along, _mm_load_ps(plane.d)), out));
					}
					mask |= static_cast<std::uint64_t>(_mm_movemask_ps(in)) << (p * 4);
				}
				return mask;
			}

			template <class F>
			void ForEachLight(std::uint64_t a_mask, F&& a_visit)
			{
				for (; a_mask; a_mask &= a_mask - 1)
					a_visit(lights[static_cast<std::size_t>(std::countr_zero(a_mask))]);
			}

			void Mark(std::uint64_t a_mask, std::uint64_t a_sample, Reason a_reason, std::uint8_t a_clocks, const std::array<double, 2>& a_times)
			{
				ForEachLight(a_mask, [&](LightState& a_light) {
					a_light.last = a_light.sample == a_sample ? std::min(a_light.last, a_reason) : a_reason;
					a_light.sample = a_sample;
					for (std::size_t c = 0; c < a_times.size(); ++c)
						if (a_clocks & (1u << c))
							a_light.times[c] = a_times[c];
				});
			}

			bool TakeVolumes(std::uint64_t a_sample)
			{
				const auto taken = volumeSlot.Take();
				if (!taken)
					return false;
				auto next = std::move(*taken);
				if (next.size() > kMaxLights)
					next.resize(kMaxLights);  // Judge finds no state for the others, and draws them
				if (next == volumes)
					return false;
				std::vector<LightState> states(next.size());
				for (std::size_t i = 0; i < next.size(); ++i) {
					const auto was = std::ranges::find(volumes, next[i].light, &Volume::light);
					if (was != volumes.end())
						states[i] = lights[static_cast<std::size_t>(was - volumes.begin())];
					if (was != volumes.end() && *was == next[i])
						continue;
					// What moved in it was tested against another volume, or against none.
					states[i].light = next[i].light;
					states[i].sample = a_sample;
					states[i].set = set;
					states[i].fade = upload;
					states[i].last = Reason::Light;
					states[i].radius = next[i].sphere[3];
				}
				volumes = std::move(next);
				lights = std::move(states);
				packs.assign((volumes.size() + 3) / 4, Pack{});
				for (std::size_t i = 0; i < volumes.size(); ++i) {
					auto& pack = packs[i / 4];
					const auto& volume = volumes[i];
					const std::size_t lane = i % 4;
					pack.x[lane] = volume.sphere[0];
					pack.y[lane] = volume.sphere[1];
					pack.z[lane] = volume.sphere[2];
					pack.r[lane] = volume.sphere[3];
					pack.planeMask |= volume.planeMask;
					for (std::size_t k = 0; k < volume.planes.size(); ++k)
						if ((volume.planeMask >> k) & 1u) {
							pack.planes[k].nx[lane] = volume.planes[k][0];
							pack.planes[k].ny[lane] = volume.planes[k][1];
							pack.planes[k].nz[lane] = volume.planes[k][2];
							pack.planes[k].d[lane] = volume.planes[k][3];
						}
				}
				return true;
			}

			void Publish() const
			{
				auto next = std::make_unique<Published>();
				next->sample = sample;
				next->upload = upload;
				next->set = set;
				next->lights = lights;
				publishedSlot.Post(std::move(next));
			}
		};
		Chain& Jobs()
		{
			static Chain chain;
			return chain;
		}

		std::array<float, 4> BoundOf(const BindlessPlacement& a_row)
		{
			return { a_row.bound[0], a_row.bound[1], a_row.bound[2], a_row.bound[3] };
		}

		// ---- Render thread ----

		/** @brief The map a light would have, had it been kept whenever it could be. */
		struct Map
		{
			bool valid = false;
			bool drawing = false;  // the last render drew it, and its epoch's fate is not known yet
			std::uint64_t sample = 0, upload = 0, set = 0;
			std::array<double, 2> present{};
			bool blended = false;  // drawn at present, else with the newest samples
			std::uint32_t target = 0, slice = 0;
			std::uint64_t camera = 0, range = 0, gates = 0;
		};
		struct Light
		{
			std::array<Map, 2> maps{};  // with its own radius, and with the held one
			Verdict verdict{};
			std::uint64_t render = 0;
			// Since the last report.
			std::array<std::array<std::uint32_t, static_cast<std::size_t>(Reason::kCount)>, 2> reasons{};
			std::uint32_t renders = 0;
			std::array<float, 3> at{};
			float least = FLT_MAX, most = 0.0f;
			bool point = false;
		};
		struct Render
		{
			std::uint64_t number = 0, sample = 0, upload = 0, set = 0;
			Published published;
			ankerl::unordered_dense::map<const void*, Light> lights;
			ankerl::unordered_dense::map<std::uint64_t, const void*> slices;  // who drew there last
		};
		Render& Renders()
		{
			static Render render;
			return render;
		}

		/** @brief The events' reason to draw a map again, or Kept. */
		Reason ChangedSince(const Map& a_map, const LightState& a_light)
		{
			if (a_light.always)
				return static_cast<Reason>(std::countr_zero(a_light.always));
			if (a_light.sample > a_map.sample)
				return a_light.last;
			// The change is in the map's samples. The map shows it whole only when it was drawn at or past the sample's time.
			if (a_map.blended)
				for (std::size_t c = 0; c < a_light.times.size(); ++c)
					if (a_map.present[c] < a_light.times[c])
						return a_light.last;
			if (a_light.set > a_map.set)
				return Reason::Set;
			if (a_light.fading || a_light.fade > a_map.upload)
				return Reason::Fade;
			return Reason::Kept;
		}

		void Report(Render& a_render)
		{
			const auto take = [](std::atomic<std::uint64_t>& a_value) { return a_value.exchange(0, std::memory_order_relaxed); };
			const double jobs = static_cast<double>(std::max<std::uint64_t>(1, cost.jobs.load(std::memory_order_relaxed)));
			const double stages = static_cast<double>(std::max<std::uint64_t>(1, cost.stages.load(std::memory_order_relaxed)));
			const auto jobCount = take(cost.jobs), stageCount = take(cost.stages);
			logger::info("[DCLF] shadow events: {} sampling jobs, each {:.0f} objects sampled, {:.0f} bounds tested, {:.1f} lights, {:.1f} us (longest {:.1f}); {} fade stages, each {:.1f} roots tested, {:.1f} us",
				jobCount, take(cost.sampled) / jobs, take(cost.tested) / jobs, take(cost.lights) / jobs, take(cost.ns) / jobs / 1000.0, take(cost.maxNs) / 1000.0, stageCount,
				take(cost.roots) / stages, take(cost.stageNs) / stages / 1000.0);
			for (auto it = a_render.lights.begin(); it != a_render.lights.end();) {
				auto& light = it->second;
				if (!light.renders) {
					it = a_render.lights.erase(it);
					continue;
				}
				std::array<std::string, 2> texts;
				std::array<double, 2> kept{};
				for (std::size_t v = 0; v < texts.size(); ++v) {
					const auto& reasons = light.reasons[v];
					kept[v] = 100.0 * reasons[static_cast<std::size_t>(Reason::Kept)] / light.renders;
					for (std::size_t r = 0; r + 1 < reasons.size(); ++r)
						if (reasons[r])
							texts[v] += fmt::format("{}{} {:.1f}%", texts[v].empty() ? "" : ", ", kNames[r], 100.0 * reasons[r] / light.renders);
				}
				logger::info("[DCLF] shadow events: {} at ({:.0f} {:.0f} {:.0f}), radius {:.0f}-{:.0f}, {} renders: kept {:.1f}% ({}); with a held radius {:.1f}% ({})", light.point ? "point" : "spot",
					light.at[0], light.at[1], light.at[2], light.least, light.most, light.renders, kept[0], texts[0], kept[1], texts[1]);
				light.reasons = {};
				light.renders = 0;
				light.least = FLT_MAX;
				light.most = 0.0f;
				++it;
			}
		}
	}

	bool On()
	{
		static const bool on = ::Switches::Number("CS_DCLF_SHADOW_EVENTS") != 0;
		return on;
	}

	bool Checked()
	{
		static const bool checked = ::Switches::Number("CS_DCLF_SHADOW_EVENTS") >= 2;
		return checked;
	}

	const char* NameOf(Reason a_reason) { return kNames[static_cast<std::size_t>(a_reason)]; }

	void PostCasters(std::unique_ptr<CasterNews> a_news) { newsSlot.Post(std::move(a_news)); }

	void PostVolumes(std::vector<Volume> a_volumes)
	{
		// Game half only.
		static ankerl::unordered_dense::map<const void*, float> held;
		ankerl::unordered_dense::map<const void*, float> next;
		for (auto& volume : a_volumes) {
			if (volume.planeMask)
				continue;
			const float radius = volume.sphere[3];
			const auto was = held.find(volume.light);
			float hold = was != held.end() ? was->second : 0.0f;
			if (radius > hold || radius < kHeldShare * hold)
				hold = radius * kHeldGrow;
			next[volume.light] = volume.sphere[3] = hold;
		}
		held = std::move(next);
		volumeSlot.Post(std::make_unique<std::vector<Volume>>(std::move(a_volumes)));
	}

	void OnSampled(std::uint64_t a_sample, const std::array<double, 2>& a_times, std::span<const BindlessPlacement> a_rows, std::span<const Sampled> a_sampled,
		std::span<const std::uint32_t> a_turned, std::chrono::steady_clock::time_point a_start)
	{
		DCLF_ZONE("CS.DCLF.ShadowEvents.Sampled");
		auto& c = Jobs();
		std::uint64_t tested = 0;
		const auto meets = [&](const std::array<float, 4>& a_bound) {
			++tested;
			return c.Meets(a_bound);
		};
		if (c.seen.size() < a_rows.size())
			c.seen.resize(a_rows.size());
		bool standing = c.TakeVolumes(a_sample);
		// The set's changes first: the bounds of what left are the ones seen before this job.
		if (const auto news = newsSlot.Take()) {
			c.table = news->table;
			c.set = news->serial;
			standing = true;
			const auto mark = [&](std::uint64_t a_mask, Reason a_reason) {
				c.Mark(a_mask, a_sample, a_reason, 0, a_times);
				c.ForEachLight(a_mask, [&](LightState& a_light) { a_light.set = c.set; });
			};
			if (news->all)
				mark(c.lights.size() < kMaxLights ? (std::uint64_t{ 1 } << c.lights.size()) - 1 : ~std::uint64_t{ 0 }, Reason::Set);
			for (const auto& [slot, reason] : news->changed) {
				if (slot >= c.seen.size())
					continue;  // no row yet: its first sample marks the lights
				std::uint64_t mask = c.seen[slot].known ? meets(c.seen[slot].bound) : 0;
				if (slot < a_rows.size())
					mask |= meets(BoundOf(a_rows[slot]));
				mark(mask, reason);
			}
		}
		for (const auto& item : a_sampled) {
			if (item.slot >= a_rows.size())
				continue;
			const auto& row = a_rows[item.slot];
			auto& seen = c.seen[item.slot];
			const bool placed = !seen.known || std::memcmp(seen.bound.data(), row.bound, sizeof(row.bound)) != 0 || std::memcmp(seen.world.data(), row.world, sizeof(row.world)) != 0;
			const auto flags = c.FlagsOf(item.slot);
			// Only a row or a block that was written tells whose it is.
			if (item.player)
				c.players.insert(item.slot);
			else if ((placed || item.posed) && !c.players.empty())
				c.players.erase(item.slot);
			if ((flags & kCasts) && (placed || item.posed)) {
				std::uint64_t mask = meets(BoundOf(row));
				if (seen.known && placed)
					mask |= meets(seen.bound);
				c.Mark(mask, a_sample, !seen.known ? Reason::Set : item.posed ? Reason::Skin :
																				Reason::Moved,
					item.clocks, a_times);
				standing = standing || (flags & (kWind | kFace)) != 0;
			}
			if (placed) {
				std::memcpy(seen.bound.data(), row.bound, sizeof(row.bound));
				std::memcpy(seen.world.data(), row.world, sizeof(row.world));
				seen.known = true;
			}
		}
		// The casters that need no event to change.
		if (standing) {
			c.windMask = c.faceMask = 0;
			for (const std::uint32_t slot : c.table->standing)
				if (slot < a_rows.size()) {
					const std::uint64_t mask = meets(BoundOf(a_rows[slot]));
					const auto flags = c.FlagsOf(slot);
					c.windMask |= (flags & kWind) ? mask : 0;
					c.faceMask |= (flags & kFace) ? mask : 0;
				}
		}
		std::uint64_t playerMask = 0, turnedMask = 0;
		for (const std::uint32_t slot : c.players)
			if (slot < a_rows.size() && (c.FlagsOf(slot) & kCasts))
				playerMask |= meets(BoundOf(a_rows[slot]));
		for (const std::uint32_t slot : a_turned)
			if (slot < a_rows.size() && (c.FlagsOf(slot) & kCasts))
				turnedMask |= meets(BoundOf(a_rows[slot]));
		for (std::size_t i = 0; i < c.lights.size(); ++i) {
			const auto bit = [&](std::uint64_t a_mask, Reason a_reason) { return ((a_mask >> i) & 1u) ? 1u << static_cast<std::uint32_t>(a_reason) : 0u; };
			auto& light = c.lights[i];
			const auto before = std::exchange(light.always, bit(playerMask, Reason::Player) | bit(turnedMask, Reason::Turned) | bit(c.windMask, Reason::Wind) | bit(c.faceMask, Reason::Face));
			// Such a caster left the volume or stands still now: the map drawn last still shows it moving.
			if (before & ~light.always)
				c.Mark(std::uint64_t{ 1 } << i, a_sample, static_cast<Reason>(std::countr_zero(before & ~light.always)), 3, a_times);
		}
		c.sample = a_sample;
		c.Publish();
		const auto ns = NsSince(a_start);
		cost.jobs.fetch_add(1, std::memory_order_relaxed);
		cost.sampled.fetch_add(a_sampled.size(), std::memory_order_relaxed);
		cost.tested.fetch_add(tested, std::memory_order_relaxed);
		cost.lights.fetch_add(c.lights.size(), std::memory_order_relaxed);
		cost.ns.fetch_add(ns, std::memory_order_relaxed);
		if (ns > cost.maxNs.load(std::memory_order_relaxed))
			cost.maxNs.store(ns, std::memory_order_relaxed);
	}

	std::span<const std::uint8_t> CasterRoots() { return Jobs().table->roots; }

	void OnRoots(std::uint64_t a_upload, std::span<const std::uint32_t> a_words, std::span<const std::uint8_t> a_open, std::span<const FadeRootBound> a_bounds)
	{
		DCLF_ZONE("CS.DCLF.ShadowEvents.Roots");
		const auto start = Clock::now();
		auto& c = Jobs();
		if (c.words.size() < a_words.size())
			c.words.resize(a_words.size(), 0);
		std::uint64_t changed = 0, open = 0, tested = 0;
		const auto& roots = c.table->roots;
		for (std::size_t r = 0; r < a_words.size(); ++r) {
			if (r >= roots.size() || !roots[r]) {
				c.words[r] = 0;
				continue;
			}
			// What the shadow culls and draws read of the word.
			const std::uint32_t word = a_words[r] & (Direct::kRootListed | Direct::kRootFading | ((roots[r] & kLodSkin) ? 3u << Direct::kRootLodShift : 0u));
			const std::uint32_t before = std::exchange(c.words[r], word);
			// A root that was listed or left comes with its members' set.
			const bool differs = before && word && before != word;
			if (!(differs || a_open[r]) || r >= a_bounds.size())
				continue;
			const auto& bound = a_bounds[r];
			++tested;
			const std::uint64_t mask = c.Meets({ bound.centre[0], bound.centre[1], bound.centre[2], bound.radius });
			changed |= differs ? mask : 0;
			open |= a_open[r] ? mask : 0;
		}
		for (std::size_t i = 0; i < c.lights.size(); ++i) {
			auto& light = c.lights[i];
			if ((changed >> i) & 1u)
				light.fade = a_upload;
			light.fading = ((open >> i) & 1u) != 0;
		}
		c.upload = a_upload;
		c.Publish();
		cost.stages.fetch_add(1, std::memory_order_relaxed);
		cost.roots.fetch_add(tested, std::memory_order_relaxed);
		cost.stageNs.fetch_add(NsSince(start), std::memory_order_relaxed);
	}

	void BeginRender(std::uint64_t a_sample, std::uint64_t a_upload, std::uint64_t a_set)
	{
		auto& render = Renders();
		++render.number;
		render.sample = a_sample;
		render.upload = a_upload;
		render.set = a_set;
	}

	void Judge(std::span<const LightNow> a_lights, std::span<const void* const> a_drawnLast, bool a_jumped)
	{
		DCLF_ZONE("CS.DCLF.ShadowEvents.Judge");
		auto& render = Renders();
		(void)publishedSlot.TakeInto(render.published);
		const auto& published = render.published;
		const auto& present = Snapshot::PresentationClock::Current();
		// The events up to this render's samples and set, and the fade stage of the render before.
		const bool ready = render.set && published.sample >= render.sample && published.set >= render.set && published.upload && published.upload + 1 >= render.upload;
		for (auto& [key, light] : render.lights)
			for (auto& map : light.maps)
				if (std::exchange(map.drawing, false))
					map.valid = std::ranges::find(a_drawnLast, key) != a_drawnLast.end();
		for (const auto& now : a_lights) {
			auto& light = render.lights[now.light];
			light.at = now.at;
			light.point = now.point;
			light.least = std::min(light.least, now.radius);
			light.most = std::max(light.most, now.radius);
			const auto state = std::ranges::find(published.lights, now.light, &LightState::light);
			const std::uint64_t place = (std::uint64_t(now.target) << 32) | now.slice;
			const auto owner = render.slices.find(place);
			const bool owned = owner != render.slices.end() && owner->second == now.light;
			std::array<Reason, 2> verdict{};
			for (std::size_t v = 0; v < verdict.size(); ++v) {
				auto& map = light.maps[v];
				const auto judge = [&] {
					if (a_jumped)
						return Reason::Load;
					if (!map.valid)
						return Reason::New;
					if (!owned || map.target != now.target || map.slice != now.slice)
						return Reason::Slice;
					if (map.camera != now.camera)
						return Reason::Camera;
					const bool held = v == 1 && now.point;
					if (!held && map.range != now.range)
						return Reason::Radius;
					if (map.gates != now.gates)
						return Reason::Gates;
					if (!ready || state == published.lights.end())
						return Reason::NotReady;
					// The held radius is the volume's. A new one is an event, which the job that took the volume tells one render late.
					if (held && (now.radius > state->radius || now.radius < kHeldShare * state->radius))
						return Reason::Radius;
					return ChangedSince(map, *state);
				};
				verdict[v] = judge();
				++light.reasons[v][static_cast<std::size_t>(verdict[v])];
				if (verdict[v] == Reason::Kept)
					continue;
				map = { .valid = true,
					.drawing = true,
					.sample = render.sample,
					.upload = render.upload,
					.set = render.set,
					.present = present.present,
					.blended = present.active,
					.target = now.target,
					.slice = now.slice,
					.camera = now.camera,
					.range = now.range,
					.gates = now.gates };
			}
			render.slices[place] = now.light;
			++light.renders;
			light.verdict = { verdict[0], verdict[1] };
			light.render = render.number;
		}
		if (render.number % 600 == 0)
			Report(render);
	}

	const Verdict* VerdictOf(const void* a_light)
	{
		const auto& render = Renders();
		const auto it = render.lights.find(a_light);
		return it != render.lights.end() && it->second.render == render.number ? &it->second.verdict : nullptr;
	}
}
