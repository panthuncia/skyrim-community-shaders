// The texture transforms' frame row set. The game half reads the installed entries at each ticket's frame start: the texcoord records
// written since, and all frame variables, because plugins store an effect's colour into its material where no hook sees it. A second pool
// is the render's copy of the animated rows, written only by the GPU.
// Each upload builds the rows of its own payload's list, never the newest one's: a repeated render keeps its ticket's payload while later
// tickets may install others, and its draws point into the copy by their payload's animated slots.

#include "Features/DrawcallLimitFix/Features/TextureTransforms/TextureTransformsPool.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "RenderGraph/Fatal.h"
#include "SceneRenderer/Gpu/Blend/Kernels.h"
#include "SceneRenderer/Gpu/FrameValues.h"
#include "SceneRenderer/Gpu/Pipelines/DrawPipelines.h"
#include "SceneRenderer/Gpu/TexcoordRecords.h"
#include "SceneRenderer/Gpu/WriterPublish.h"
#include "SceneRenderer/Runtime/KeptState.h"
#include "SceneRenderer/Shading/FrameGlobals.h"
#include "Simulation/Publication.h"
#include "Simulation/Step.h"
#include "Snapshot/FrameCamera.h"
#include "Snapshot/PresentationClock.h"
#include "Snapshot/Publication.h"
#include "Utils/SoleOwner.h"
#include "Utils/Switches.h"
#include "Utils/Zones.h"

#include <ankerl/unordered_dense.h>

#include <ORGModuleServices/Async/PublishedValue.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <functional>

namespace DCLF::Features::TextureTransforms
{
	namespace
	{
		// The render thread's. The game half reads it through gameList.
		std::shared_ptr<const TextureTransformList> installed;
		org::async::PublishedValue<const TextureTransformList> gameList;
		Api::FrameRowSetId pool;
		Api::FrameRowSetId copyPool;
		// The animated rows of the kicked frame's list, which TextureTransformsCS copies. The version can be larger.
		std::uint64_t copyRows = 0;
		// Render thread. The list is built after its set seals, so the set grows for it a revision later (ListFits).
		std::uint32_t TransformRows(const TextureTransformList* a_list)
		{
			return static_cast<std::uint32_t>((a_list ? a_list->entries.size() + a_list->animatedSlots.size() : 0u) + 1u);
		}
		std::uint32_t AnimatedRows(const TextureTransformList* a_list) { return static_cast<std::uint32_t>(a_list ? a_list->animatedSlots.size() : 0u); }
		/** @brief TextureTransformsCS and the draws trust the counts, so a list that does not fit patches nothing until the set grows. */
		bool ListFits(const TextureTransformList* a_list, std::uint64_t a_rows, std::uint64_t a_copyRows)
		{
			return TransformRows(a_list) <= a_rows && AnimatedRows(a_list) <= a_copyRows;
		}

		struct ValueKey
		{
			const RE::BSShaderMaterial* material = nullptr;
			const Api::MaterialFrameComponent* components = nullptr;
			bool workingColour = false;
			bool operator==(const ValueKey&) const = default;
		};
		struct ValueKeyHash
		{
			std::size_t operator()(const ValueKey& a_key) const
			{
				const std::size_t material = std::hash<const void*>{}(a_key.material);
				const std::size_t components = std::hash<const void*>{}(a_key.components);
				return material ^ (components * 31u) ^ (a_key.workingColour ? 0x9e3779b9u : 0u);
			}
		};
		/** @brief The game half's read of one list, by its entries. A render of another list joins the two by key (Join). */
		struct Values
		{
			std::shared_ptr<const TextureTransformList> list;
			std::vector<std::array<float, 4>> values;
			std::uint64_t read = 0;  // the frame start that filled it, since a Values is reused
			double time = 0.0;       // PresentationClock::LaneTime of the values' write, 0 unknown
		};
		ValueKey KeyOf(const TextureTransformList::Entry& a_entry) { return { a_entry.material, a_entry.components, a_entry.workingColour }; }

		org::async::PublishedValue<const Values> published;
		/** @brief The last three, newest last. The values step once a lane step, so a render lerps them to its presentation time, as the rows. */
		struct Reads
		{
			std::array<std::shared_ptr<const Values>, 3> reads;
		};
		org::async::PublishedValue<const Reads> publishedReads;
		// Game half: earlier reads, reused once nothing else holds them.
		std::array<std::shared_ptr<Values>, 6> spares;
		// A component that changed more than this in one step (a scroll's loop back, a switched value) draws the newest.
		constexpr float kTransformJump = 0.25f;
		std::uint64_t reads = 0;

		// The upload jobs run one at a time in frame order.
		KeptWholeArray<TextureTransformRow> transforms;

		constexpr std::uint32_t kNoValue = ~0u;
		struct Join
		{
			std::shared_ptr<const TextureTransformList> of, in;  // held, so a new list is never taken for a freed one
			std::vector<std::uint32_t> at;                       // by entry of of, or kNoValue
			std::uint32_t missing = 0;

			void Make(std::shared_ptr<const TextureTransformList> a_of, std::shared_ptr<const TextureTransformList> a_in)
			{
				of = std::move(a_of);
				in = std::move(a_in);
				missing = 0;
				const auto& entries = of->entries;
				const auto& read = in->entries;
				at.resize(entries.size());
				// The lists differ by a few entries, so an entry is mostly right after the last one's place.
				ankerl::unordered_dense::map<ValueKey, std::uint32_t, ValueKeyHash> index;
				std::size_t next = 0;
				for (std::size_t i = 0; i < entries.size(); ++i) {
					const auto key = KeyOf(entries[i]);
					if (next >= read.size() || KeyOf(read[next]) != key) {
						if (index.empty()) {
							index.reserve(read.size());
							for (std::size_t k = 0; k < read.size(); ++k)
								index.try_emplace(KeyOf(read[k]), static_cast<std::uint32_t>(k));
						}
						const auto it = index.find(key);
						if (it == index.end()) {
							at[i] = kNoValue;
							++missing;
							continue;
						}
						next = it->second;
					}
					at[i] = static_cast<std::uint32_t>(next++);
				}
			}
		};
		/** @brief A read's values in the order of a render's list. Upload jobs. */
		struct Lined
		{
			std::uint64_t read = 0;
			std::uint64_t used = 0;
			Join join;
			std::vector<std::array<float, 4>> values;
		};
		struct LinedView
		{
			const std::array<float, 4>* values = nullptr;
			const Join* join = nullptr;  // set when entries are missing from the read

			bool Has(std::size_t a_entry) const { return values && (!join || join->at[a_entry] != kNoValue); }
		};
		// A render takes at most three reads, so the least recently used place is never one it already took.
		std::array<Lined, 4> lined;
		std::uint64_t linedUses = 0;

		LinedView LineUp(const Values* a_read, const std::shared_ptr<const TextureTransformList>& a_list)
		{
			if (!a_read || !a_read->list)
				return {};
			if (a_read->list == a_list)
				return { a_read->values.data() };
			auto it = std::ranges::find_if(lined, [&](const Lined& a_lined) { return a_lined.read == a_read->read && a_lined.join.of == a_list; });
			if (it == lined.end()) {
				it = std::ranges::min_element(lined, {}, &Lined::used);
				if (it->join.of != a_list || it->join.in != a_read->list) {
					const auto same = std::ranges::find_if(lined, [&](const Lined& a_lined) { return a_lined.join.of == a_list && a_lined.join.in == a_read->list; });
					if (same != lined.end())
						it->join = same->join;
					else
						it->join.Make(a_list, a_read->list);
				}
				it->read = a_read->read;
				it->values.resize(a_list->entries.size());
				for (std::size_t i = 0; i < it->values.size(); ++i)
					it->values[i] = it->join.at[i] != kNoValue ? a_read->values[it->join.at[i]] : std::array<float, 4>{};
			}
			it->used = ++linedUses;
			return { it->values.data(), it->join.missing ? &it->join : nullptr };
		}

		/** @brief Upload jobs. */
		struct Built
		{
			std::shared_ptr<const TextureTransformList> list;
			std::vector<std::array<float, 4>> values;
			std::vector<std::uint32_t> wraps;            // four masks an entry: texcoord offsets repeat every whole unit
			std::vector<std::uint64_t> changed;          // a bit per entry
			std::vector<std::array<float, 4>> from, to;  // a pair with entries one read lacks
			std::uint32_t unread = 0;
		};
		Built built;

		/** @brief The kept values hold while all of it holds. Game half. */
		struct LastRead
		{
			std::shared_ptr<const TextureTransformList> list;  // held, so a new list is never taken for a freed one
			const void* space = nullptr;
			std::size_t buffer = ~std::size_t{ 0 };
			std::uint64_t step = 0;
			std::shared_ptr<const Values> values;
		};
		LastRead lastRead;
		TexcoordFollower<TextureTransformList, RE::BSShaderMaterial> follower;
		std::uint64_t checkEvery = 0;  // CS_DCLF_VALUE_CHECK, set at install: compares the kept texcoords at every so many reads

		void CheckKept(const Values& a_values, std::uint32_t a_buffer, std::uint64_t a_flips)
		{
			const auto& records = WriterPublish::FollowedTexcoords();
			const auto& entries = a_values.list->entries;
			std::uint64_t checked = 0, stale = 0;
			std::size_t firstStale = 0;
			for (std::size_t i = 0; i < entries.size(); ++i) {
				std::array<float, 4> found{};
				if (entries[i].components || !records.AtForCheck(entries[i].material, a_buffer, a_flips, found))
					continue;
				++checked;
				if (std::memcmp(found.data(), a_values.values[i].data(), sizeof(found)) != 0 && stale++ == 0)
					firstStale = i;
			}
			static std::uint64_t reports = 0;
			if (stale && reports++ < 60) {
				const auto& kept = a_values.values[firstStale];
				logger::error("[DCLF] value check: {} of {} kept texcoord values are not their records', first material {:p}: kept {} {} {} {}", stale, checked,
					static_cast<const void*>(entries[firstStale].material), kept[0], kept[1], kept[2], kept[3]);
			}
			static bool logged = false;
			if (checked && !std::exchange(logged, true))
				logger::info("[DCLF] value check: comparing the kept texcoord values, {} at the first check", checked);
		}

		/** @brief Game half. */
		void FrameStart(const Api::FrameRowSetFrameStart& a_start)
		{
			DCLF_ZONE("CS.DCLF.FV.FrameStart.TextureTransforms");
			const auto list = gameList.Load();
			if (!list)
				return;
			// Main::Update flips the TexcoordOffset buffer, and the controllers write the other one.
			const std::size_t buffer = a_start.globals ? a_start.globals->material.vanilla.textureTransformBuffer & 1u : 0u;
			const auto* space = Integrations::LinearLighting::LiveWorkingSpace();
			// The writers run in the simulation lane's step, so the last values are kept between two steps. A plugin can write a material at any
			// time, and in a paused game no step follows, so a written record is read at once.
			LastRead now{ list, space, buffer, Simulation::TextureFlips(), nullptr };
			if (now.list == lastRead.list && now.space == lastRead.space && now.buffer == lastRead.buffer && now.step == lastRead.step &&
				lastRead.values && !follower.Written(WriterPublish::FollowedTexcoords()))
				return;
			std::shared_ptr<Values> values;
			for (auto& spare : spares) {
				if (!spare)
					spare = std::make_shared<Values>();
				if (Util::SoleOwner(spare)) {
					values = spare;
					break;
				}
			}
			if (!values)
				values = std::make_shared<Values>();
			values->list = list;
			values->read = ++reads;
			const std::uint64_t flips = a_start.globals ? a_start.globals->material.vanilla.textureFlips : 0u;
			static const std::vector<std::array<float, 4>> none;
			const std::size_t read = follower.Read(*list, lastRead.list.get(), lastRead.values ? lastRead.values->values : none, values->values,
				WriterPublish::FollowedTexcoords(), static_cast<std::uint32_t>(buffer), flips);
			if (read == follower.kMissing)
				::RenderGraph::Fatal("Drawcall Limit Fix", fmt::format("no texcoord record for material {:p}, which the installed list names", static_cast<const void*>(follower.missing)));
			for (const std::uint32_t i : list->index.variables) {
				float variable[4];
				ReadVariable(list->entries[i], space, variable);
				values->values[i] = { variable[0], variable[1], variable[2], variable[3] };
			}
			if (checkEvery && values->read % checkEvery == 0)
				CheckKept(*values, static_cast<std::uint32_t>(buffer), flips);
			if (const auto& building = Snapshot::Building(); building && building->sim)
				values->time = Snapshot::PresentationClock::LaneTime(*building->sim);
			std::shared_ptr<const Values> made(std::move(values));
			lastRead = std::move(now);
			lastRead.values = made;
			if (const auto& building = Snapshot::Building(); building && building->motionInterp) {
				auto ring = std::make_shared<Reads>();
				// A read in the newest one's lane step replaces it: a pair needs two steps' values.
				if (const auto last = publishedReads.Load())
					ring->reads = last->reads[2] && last->reads[2]->time >= made->time ? last->reads : Reads{ { last->reads[1], last->reads[2], nullptr } }.reads;
				ring->reads[2] = made;
				publishedReads.Publish(std::shared_ptr<const Reads>(std::move(ring)));
			} else if (publishedReads.Load())
				// Without Motion Interpolation no reads are kept, so turning it back on starts from fresh pairs.
				publishedReads.Publish(nullptr);
			published.Publish(std::move(made));
		}

		struct KickInput
		{
			std::shared_ptr<const TextureTransformList> list;
			Snapshot::PresentationClock::Frame present;
			bool blend = false;
			bool fits = false;
		};

		/** @brief Render thread. */
		Api::FrameValueInput Kick(const Api::FrameRowSetKick&)
		{
			DCLF_ZONE("CS.DCLF.FV.Kick.TextureTransforms");
			auto input = std::make_shared<KickInput>();
			input->list = installed;
			// The frame's versions are adopted before Kick, so the upload sees the same ones.
			input->fits = ListFits(installed.get(), FrameValues::Get().RowSetRows(pool), FrameValues::Get().RowSetRows(copyPool));
			// The render's presentation clocks begin at the frame camera's take.
			if (Snapshot::PresentationClock::Available()) {
				(void)Snapshot::FrameCamera::View();
				input->present = Snapshot::PresentationClock::Current();
				input->blend = input->present.active;
			}
			return { std::shared_ptr<const void>(std::move(input)) };
		}

		// Nothing is sampled or sent. TextureTransformsCS writes every row the render's draws point at before any of them reads it.
		Api::FrameValueInput KickCopy(const Api::FrameRowSetKick&)
		{
			copyRows = ListFits(installed.get(), FrameValues::Get().RowSetRows(pool), FrameValues::Get().RowSetRows(copyPool)) ? AnimatedRows(installed.get()) : 0u;
			return { installed };
		}

		/** @brief from is null when the render draws the newest. */
		struct Pair
		{
			const Values* from = nullptr;
			const Values* to = nullptr;
			float alpha = 1.0f;
		};

		// The pair whose start is at or before the presentation time. A read of another list is lined up with the render's (LineUp).
		Pair PairAround(const Reads* a_ring, const std::shared_ptr<const Values>& a_values, const KickInput* a_input)
		{
			using Clock = Snapshot::PresentationClock::Clock;
			if (!a_ring || !a_values || a_values->time <= 0.0 || a_ring->reads[2] != a_values)
				return {};
			const auto& r = a_ring->reads;
			const auto usable = [&](const std::shared_ptr<const Values>& a_read, const Values& a_next) {
				return a_read && a_read->list && a_read->time > 0.0 && a_read->time < a_next.time;
			};
			if (!usable(r[1], *a_values))
				return {};
			std::array<const Values*, 3> samples{};
			std::array<double, 3> times{};
			std::size_t n = 0;
			if (usable(r[0], *r[1]))
				samples[n++] = r[0].get();
			samples[n++] = r[1].get();
			samples[n++] = a_values.get();
			for (std::size_t k = 0; k < n; ++k)
				times[k] = samples[k]->time;
			const double present = a_input->present.present[static_cast<std::size_t>(Clock::Lane)];
			const std::size_t first = Snapshot::PairStart(times.data(), n, present);
			return { samples[first], samples[first + 1], Snapshot::PairAlpha(present, times[first], times[first + 1]) };
		}

		void Relist(const std::shared_ptr<const TextureTransformList>& a_list, const std::vector<TextureTransformRow>& a_rows)
		{
			const std::size_t count = a_list ? a_list->entries.size() : 0;
			built.list = a_list;
			built.values.resize(count);
			built.wraps.assign(count * 4, 0u);
			built.changed.resize((count + 63) / 64);
			for (std::size_t i = 0; i < count; ++i) {
				std::memcpy(built.values[i].data(), a_rows[i + 1].values, sizeof(a_rows[i + 1].values));
				if (!a_list->entries[i].components)
					built.wraps[i * 4] = built.wraps[i * 4 + 1] = ~0u;
			}
		}

		/** @brief Writes and marks the rows whose values changed. Their places and masks move only with the list, or with what no read has. */
		void PutRows(const TextureTransformList& a_list, const LinedView& a_newest, bool a_relisted, std::uint32_t a_unread, std::vector<TextureTransformRow>& a_rows,
			std::uint64_t& a_changed)
		{
			for (std::size_t w = 0; w < built.changed.size(); ++w)
				for (std::uint64_t left = built.changed[w]; left; left &= left - 1) {
					const std::size_t i = w * 64 + static_cast<std::size_t>(std::countr_zero(left));
					std::memcpy(a_rows[i + 1].values, built.values[i].data(), sizeof(a_rows[i + 1].values));
					transforms.Mark(i + 1);
					++a_changed;
				}
			if (a_relisted || a_unread || built.unread)
				for (std::size_t i = 0; i < a_list.entries.size(); ++i) {
					const auto& entry = a_list.entries[i];
					auto& row = a_rows[i + 1];
					const std::uint32_t mask = a_newest.Has(i) ? entry.mask : 0u;
					if (row.rowOffset == entry.rowOffset && row.mask == mask)
						continue;
					row.rowOffset = entry.rowOffset;
					row.mask = mask;
					transforms.Mark(i + 1);
					a_changed += built.changed[i / 64] >> (i % 64) & 1 ? 0u : 1u;
				}
			built.unread = a_unread;
		}

		/** @brief Reads no engine memory. */
		void Sample(Api::FrameRowSetProducer& a_producer)
		{
			DCLF_ZONE("CS.DCLF.FrameValues.TextureTransforms");
			a_producer.BeginBuild(transforms);
			auto& out = transforms.Mutable();
			const auto* input = a_producer.Input<KickInput>();
			const auto list = input && input->fits ? input->list : nullptr;
			const bool relisted = built.list != list;
			const std::size_t count = list ? list->entries.size() : 0;
			const std::size_t animated = list ? list->animatedSlots.size() : 0;
			if (out.size() < count + animated + 1) {
				const std::size_t first = out.size();
				out.resize(count + animated + 1, TextureTransformRow{});
				transforms.MarkRange(first, count + animated + 1 - first);
			}
			if (out[0].rowOffset != count || out[0].mask != animated) {
				out[0] = TextureTransformRow{};
				out[0].rowOffset = static_cast<std::uint32_t>(count);
				out[0].mask = static_cast<std::uint32_t>(animated);
				transforms.Mark(0);
			}
			for (std::size_t k = 0; k < animated && relisted; ++k) {
				const std::uint32_t slot = list->animatedSlots[k];
				TextureTransformRow next{};
				next.rowOffset = slot == ~0u ? ~0u : slot * kMaterialRowBytes;
				if (std::memcmp(&next, &out[count + 1 + k], sizeof(next)) != 0) {
					out[count + 1 + k] = next;
					transforms.Mark(count + 1 + k);
				}
			}
			// The newest read is the ring's, so the pair and the newest are of one publish.
			const auto ring = input && input->blend ? publishedReads.Load() : nullptr;
			const auto values = ring && ring->reads[2] ? ring->reads[2] : published.Load();
			const auto pair = PairAround(ring.get(), values, input);
			if (relisted)
				Relist(list, out);
			std::uint64_t changed = 0, lerped = 0;
			std::uint32_t unread = 0;
			if (count) {
				const auto newest = LineUp(values.get(), list);
				const auto first = LineUp(pair.from, list), second = LineUp(pair.to, list);
				const std::array<float, 4>*a = pair.from ? first.values : newest.values, *b = pair.from ? second.values : newest.values;
				lerped = pair.from ? count : 0;
				if (!newest.values || newest.join || first.join || second.join) {
					// An entry missing from one of the pair draws the newest. One that no frame start read yet keeps its values and patches nothing.
					built.from.resize(count);
					built.to.resize(count);
					for (std::size_t i = 0; i < count; ++i) {
						const bool found = newest.Has(i), paired = found && pair.from && first.Has(i) && second.Has(i);
						built.from[i] = paired ? a[i] : found ? newest.values[i] :
						                                        built.values[i];
						built.to[i] = paired ? b[i] : built.from[i];
						unread += !found;
						lerped -= pair.from && !paired;
					}
					a = built.from.data();
					b = built.to.data();
				}
				// A scroll's loop back by whole units is no jump: it lerps by the step left over.
				lerped -= ::SceneRenderer::Blend::Active().transforms({ .a = a->data(), .b = b->data(), .wraps = built.wraps.data(), .alpha = pair.alpha, .jump = kTransformJump, .entries = static_cast<std::uint32_t>(count), .values = built.values.front().data(), .changed = built.changed.data() });
				PutRows(*list, newest, relisted, unread, out, changed);
			}
			CountPoolLine(count, changed, unread);
			Snapshot::PresentationClock::NoteHeld(Snapshot::PresentationClock::Held::TextureTransforms, lerped);
		}

		void Send(Api::FrameRowSetProducer& a_producer)
		{
			a_producer.Send(transforms);
		}
	}

	void RegisterPool(Api::InstallContext& a_context)
	{
		checkEvery = Switches::Number("CS_DCLF_VALUE_CHECK");
		pool = a_context.RegisterFrameRowSet({ .name = "texture-transforms",
			.stride = sizeof(TextureTransformRow),
			.perRender = true,
			.frameStart = &FrameStart,
			.kick = &Kick,
			.sample = &Sample,
			.send = &Send,
			.require = [](const Api::FrameRowSetRequirements& a_requirements) -> std::uint64_t { return a_requirements.posted; },
			.postRows = [] { return TransformRows(installed.get()); } });
		copyPool = a_context.RegisterFrameRowSet({ .name = "animated-material-rows",
			.stride = kMaterialRowBytes,
			.perRender = true,
			.gpuWritten = true,
			.kick = &KickCopy,
			.require = [](const Api::FrameRowSetRequirements& a_requirements) -> std::uint64_t { return a_requirements.posted; },
			.postRows = [] { return AnimatedRows(installed.get()); } });
	}

	// Before Kick. Render thread.
	void InstallList(std::shared_ptr<const void> a_list)
	{
		auto list = std::static_pointer_cast<const TextureTransformList>(std::move(a_list));
		gameList.Publish(list);
		installed = std::move(list);
	}

	std::uint32_t RowsIndex()
	{
		return Extensions::FrameRowSetIndex(pool);
	}

	Api::FrameRows AnimatedRowsAddress()
	{
		// Without a producer the frame has neither backing, so the pass stores nothing and the draws read the installed rows.
		if (!RowsIndex())
			return {};
		const auto& values = FrameValues::Get();
		// None when the list does not fit. Rows past them hold no copy.
		const std::uint64_t rows = std::min(copyRows, values.RowSetRows(copyPool));
		return { values.RowSetAddress(copyPool), values.RowSetRef(copyPool), static_cast<std::uint32_t>(rows) };
	}

	Api::FrameRowSetId CopyPool()
	{
		return copyPool;
	}
}
