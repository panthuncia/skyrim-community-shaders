// The local shadow lights' casters across view batch sets (ShadowCasters.h).

#include "SceneRenderer/Render/Snapshot/ShadowCasters.h"
#include "SceneRenderer/Render/Snapshot/ViewBatchesInternal.h"
#include "Utils/Zones.h"

#include <algorithm>
#include <cstring>
#include <utility>
#include <vector>

namespace SceneRenderer::Draws::detail
{
	namespace
	{
		using ShadowEvents::Reason;

		constexpr std::uint32_t kLocalCaster = kViewSpotCaster | kViewPointCaster;
		// What the shadow culls and draws read of an object's flags.
		constexpr std::uint32_t kReadFlags = kFeatureObjectFlags | kObjectPaletteBlock | kObjectVolumetricOnly | kObjectFocusOnly;

		/** @brief What a caster's shadow draws are made of, but for its rows. */
		struct Caster
		{
			std::uint8_t flags = 0;  // ShadowEvents::CasterFlags. 0: casts into no local light's map
			std::uint32_t geometry = 0, inputFlags = 0, mask = 0, key = 0, ranges = 0, root = ~0u;

			bool operator==(const Caster&) const = default;
		};

		Caster CasterOf(const DrawInput* a_input)
		{
			if (!a_input || a_input->view.shadowKey == kNoKey || !(a_input->view.mask & kLocalCaster) || (a_input->flags & kObjectVolumetricOnly) || ObjectFocusOnly(a_input->flags))
				return {};
			Caster out{ .flags = ShadowEvents::kCasts,
				.geometry = a_input->geometryIndex,
				.inputFlags = a_input->flags & kReadFlags,
				.mask = a_input->view.mask & kLocalCaster,
				.key = a_input->view.shadowKey,
				.ranges = a_input->ranges,
				.root = a_input->fadeRoot };
			out.flags |= (a_input->ranges & kRangeLod) ? ShadowEvents::kLodSkin : 0;
			out.flags |= (a_input->flags & kFeatureObjectFlags & ~(kObjectFadeTest | kObjectHeightTest)) ? ShadowEvents::kWind : 0;
			out.flags |= a_input->streamIndex != ~0u ? ShadowEvents::kFace : 0;
			return out;
		}

		const KeptView<DrawInput>& RegionOf(const ViewBatchInputs& a_in) { return a_in.main ? a_in.main->resident : a_in.shadow->regionInputs; }
		std::uint32_t ObjectOf(const DrawInput& a_input) { return a_input.objectIndex & kObjectIndexMask; }
	}

	struct ShadowCasters::State
	{
		std::uint64_t serial = 0;
		std::shared_ptr<const ShadowEvents::CasterTable> table;
		// By object slot, as the last set had it.
		std::vector<Caster> casters;
		std::vector<std::uint32_t> materials;  // the shadow material row
		std::vector<std::uint32_t> regionAt;   // its entry in the region + 1
		std::vector<std::uint32_t> listed;     // the objects of the last set's own lists
		// What the last set was made from.
		KeptView<DrawInput> region;
		KeptView<GeometryDraw> geometries;
		KeptView<ShadowMaterialRow> rows;
		std::vector<ShadowPipelineKey> slotKeys;
		bool regionMain = false;
		// Scratch, kept warm.
		std::vector<std::uint32_t> candidates;
		std::vector<std::uint8_t> marked;
		ankerl::unordered_dense::map<std::uint32_t, const DrawInput*> listEntry;

		void Grow(std::size_t a_objects)
		{
			if (casters.size() >= a_objects)
				return;
			casters.resize(a_objects);
			materials.resize(a_objects, 0);
			regionAt.resize(a_objects, 0);
			marked.resize(a_objects, 0);
		}
		void Add(std::uint32_t a_object)
		{
			Grow(std::size_t(a_object) + 1);
			if (!std::exchange(marked[a_object], std::uint8_t{ 1 }))
				candidates.push_back(a_object);
		}
	};

	ShadowCasters::ShadowCasters() : state(std::make_unique<State>()) {}
	ShadowCasters::~ShadowCasters() = default;

	std::uint64_t ShadowCasters::Update(const ViewBatchInputs& a_in)
	{
		if (!a_in.main && !a_in.shadow)
			return state->serial;
		DCLF_ZONE("CS.DCLF.ShadowCasters.Update");
		auto& s = *state;
		const bool first = !s.table;
		auto news = std::make_unique<ShadowEvents::CasterNews>();
		s.candidates.clear();
		s.listEntry.clear();

		// The region's changed entries: an index had the old object and has the new one.
		const auto& region = RegionOf(a_in);
		const bool swapped = first || s.regionMain != (a_in.main != nullptr);  // another list, whose journal the last epoch is not of
		const std::size_t oldCount = s.region.Count(), newCount = region.Count();
		const auto leave = [&](std::size_t a_index) {
			const std::uint32_t object = ObjectOf(*s.region.At(a_index));
			s.Add(object);
			if (s.regionAt[object] == a_index + 1)
				s.regionAt[object] = 0;
		};
		const auto enter = [&](std::size_t a_index) {
			const std::uint32_t object = ObjectOf(*region.At(a_index));
			s.Add(object);
			s.regionAt[object] = static_cast<std::uint32_t>(a_index) + 1;
		};
		if (swapped) {
			s.geometries.Reset();
			for (std::size_t i = 0; i < oldCount; ++i)
				leave(i);
			for (std::size_t i = 0; i < newCount; ++i)
				enter(i);
		} else {
			std::vector<std::pair<std::uint64_t, std::uint64_t>> runs;
			region.changes.ForEachRun(s.region.ContentEpoch(), newCount, [&](std::uint64_t a_first, std::uint64_t a_count) { runs.emplace_back(a_first, a_count); });
			// Every old entry leaves before a new one enters, as an object can move to a lower index.
			for (const auto& [at, count] : runs)
				for (std::uint64_t i = at; i < std::min<std::uint64_t>(at + count, oldCount); ++i)
					leave(static_cast<std::size_t>(i));
			for (std::size_t i = newCount; i < oldCount; ++i)
				leave(i);
			for (const auto& [at, count] : runs)
				for (std::uint64_t i = at; i < at + count; ++i)
					enter(static_cast<std::size_t>(i));
		}
		// The set's own lists have no journal.
		for (const std::uint32_t object : s.listed)
			s.Add(object);
		s.listed.clear();
		const auto list = [&](const std::vector<DrawInput>& a_list) {
			for (const auto& input : a_list) {
				const std::uint32_t object = ObjectOf(input);
				if (!CasterOf(&input).flags)
					continue;
				s.Add(object);
				s.listed.push_back(object);
				s.listEntry[object] = &input;
			}
		};
		if (a_in.main)
			list(a_in.main->body->inputList);
		if (a_in.shadow)
			list(a_in.shadow->inputList);

		// The rows that differ. A row can be written again with what it had.
		std::vector<std::uint8_t> geometryChanged, rowChanged;
		const auto compare = [&](const auto& a_old, const auto& a_new, std::vector<std::uint8_t>& a_changed, auto&& a_same) {
			a_new.changes.ForEachRun(a_old.ContentEpoch(), a_new.Count(), [&](std::uint64_t a_first, std::uint64_t a_count) {
				for (std::uint64_t i = a_first; i < a_first + a_count; ++i) {
					const auto* before = a_old.At(static_cast<std::size_t>(i));
					if (before && a_same(*before, *a_new.At(static_cast<std::size_t>(i))))
						continue;
					if (a_changed.empty())
						a_changed.resize(a_new.Count(), 0);
					a_changed[static_cast<std::size_t>(i)] = 1;
				}
			});
		};
		const auto& geometries = a_in.main ? a_in.main->body->geometryDraws.slots : a_in.shadow->geometries.slots;
		compare(s.geometries, geometries, geometryChanged, [](const GeometryDraw& a, const GeometryDraw& b) { return std::memcmp(&a, &b, sizeof(a)) == 0; });
		const KeptView<ShadowMaterialRow> noRows{};
		const auto& rows = a_in.shadow ? a_in.shadow->materialRows : noRows;
		compare(s.rows, rows, rowChanged, [](const ShadowMaterialRow& a, const ShadowMaterialRow& b) { return a == b; });
		const auto draws = [&](const Caster& a_caster) {
			std::uint32_t slot = a_caster.geometry;
			for (std::uint32_t link = 0, links = (a_caster.ranges & kRangeChain) ? a_caster.ranges & kRangeChainCount : 1u; link < links && slot != kNoNextRange; ++link) {
				if (slot < geometryChanged.size() && geometryChanged[slot])
					return true;
				const auto* geometry = geometries.At(slot);
				slot = geometry ? geometry->nextRange : kNoNextRange;
			}
			return false;
		};
		bool changed = false;  // the table's flags or roots
		std::vector<std::pair<std::uint32_t, Reason>> rewritten;
		if (!geometryChanged.empty() || !rowChanged.empty())
			for (std::uint32_t o = 0; o < s.casters.size(); ++o) {
				const auto& caster = s.casters[o];
				if (!caster.flags || s.marked[o])
					continue;
				if (!geometryChanged.empty() && draws(caster))
					rewritten.emplace_back(o, Reason::Set);
				else if (const auto row = s.materials[o]; row < rowChanged.size() && rowChanged[row])
					rewritten.emplace_back(o, Reason::Material);
			}

		for (const std::uint32_t object : s.candidates) {
			s.marked[object] = 0;
			const auto listed = s.listEntry.find(object);
			const DrawInput* input = listed != s.listEntry.end() ? listed->second : s.regionAt[object] ? region.At(s.regionAt[object] - 1) :
			                                                                                             nullptr;
			const Caster now = CasterOf(input);
			const std::uint32_t row = now.flags ? input->shadowRow & kRowMaterialMask : 0;
			const Caster before = std::exchange(s.casters[object], now);
			const std::uint32_t rowBefore = std::exchange(s.materials[object], row);
			if (!before.flags && !now.flags)
				continue;
			changed = changed || before.flags != now.flags || before.root != now.root;
			if (before != now || draws(now)) {
				rewritten.emplace_back(object, Reason::Set);
				continue;
			}
			const auto* old = s.rows.At(rowBefore);
			const auto* material = rows.At(row);
			if (old != material && !(old && material && *old == *material))
				rewritten.emplace_back(object, Reason::Material);
		}

		// Appended slots are new keys, which no caster had.
		const auto* keys = a_in.lookups ? &a_in.lookups->shadowSlotKeys : nullptr;
		const std::size_t keyCount = keys ? keys->size() : 0;
		news->all = first || keyCount < s.slotKeys.size() || !std::equal(s.slotKeys.begin(), s.slotKeys.end(), keyCount ? keys->cbegin() : s.slotKeys.cbegin());
		if (keys && (news->all || keyCount != s.slotKeys.size()))
			s.slotKeys = *keys;

		s.region = region;
		s.geometries = geometries;
		s.rows = rows;
		s.regionMain = a_in.main != nullptr;
		if (!news->all && rewritten.empty())
			return s.serial;

		if (first || changed) {
			auto table = std::make_shared<ShadowEvents::CasterTable>();
			table->objects.resize(s.casters.size());
			for (std::uint32_t o = 0; o < s.casters.size(); ++o) {
				const auto& caster = s.casters[o];
				table->objects[o] = caster.flags;
				if (!caster.flags)
					continue;
				if (caster.flags & (ShadowEvents::kWind | ShadowEvents::kFace))
					table->standing.push_back(o);
				if (caster.root == ~0u)
					continue;
				if (table->roots.size() <= caster.root)
					table->roots.resize(std::size_t(caster.root) + 1, 0);
				table->roots[caster.root] |= caster.flags;
			}
			s.table = std::move(table);
		}
		news->serial = ++s.serial;
		news->table = s.table;
		news->changed = std::move(rewritten);
		ShadowEvents::PostCasters(std::move(news));
		return s.serial;
	}
}
