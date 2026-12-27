// Kept stores against a rebuild from the tables, each check on its store's thread, and the shading rows' sampling (set parity).

#include "DrawsState.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Observers.h"
#include "SceneRenderer/Observe/DrawEvents.h"

namespace DCLF::Diagnostics
{
	namespace
	{
		/** @brief One buffer's uploaded rows against the view they were sent from. A shorter mirror differs. a_first gets the first difference. */
		bool CompareExtras(const std::vector<float>& a_mirror, const ExtrasOut& a_out, const SceneTables* a_tables, std::uint64_t& a_freedRows,
			std::string* a_first)
		{
			const std::uint32_t rows = a_out.Rows();
			if (a_mirror.size() < std::size_t(rows) * 4) {
				if (a_first)
					*a_first = fmt::format("{} rows (version {}), the mirror holds {}: rows never sent", rows, a_out.ContentEpoch(), a_mirror.size() / 4);
				return false;
			}
			// A freed block's rows are neither read nor journalled, so only blocks a live object owns are compared.
			std::vector<std::uint8_t> owned;
			if (a_tables) {
				owned.assign((std::size_t(rows) + kExtraRows - 1) / kExtraRows, 0);
				for (const std::uint32_t offset : a_tables->extraOffset)
					if (offset != kNoExtraRows && offset / kExtraRows < owned.size())
						owned[offset / kExtraRows] = 1;
			}
			for (std::uint32_t row = 0; row < rows; ++row) {
				const float* u = &a_mirror[std::size_t(row) * 4];
				const float* t = a_out.Row(row);
				if (std::memcmp(u, t, 16) == 0)
					continue;
				if (!owned.empty() && !owned[row / kExtraRows]) {
					++a_freedRows;
					continue;
				}
				if (a_first)
					*a_first = fmt::format("row {} of {} (version {}): uploaded ({} {} {} {}), tables ({} {} {} {})", row, rows, a_out.ContentEpoch(), u[0], u[1], u[2], u[3],
						t[0], t[1], t[2], t[3]);
				return false;
			}
			return true;
		}
	}

	void MirrorExtras(const ExtrasSending& a_sending)
	{
		// Keep the predecessor's mirror, since a failed build is made again from it, and write the delta over it.
		auto& mirrors = DrawsState::Get().kept.extrasMirrors;
		std::vector<float> base;
		if (const auto it = mirrors.find(a_sending.previous); a_sending.previous && it != mirrors.end())
			base = it->second;
		for (auto it = mirrors.begin(); it != mirrors.end();)
			it = it->first != a_sending.previous ? mirrors.erase(it) : std::next(it);
		auto& mirror = mirrors[a_sending.version] = std::move(base);
		a_sending.mirror = &mirror;
	}

	void CheckExtras(const ExtrasSent& a_sent)
	{
		// Each version's predecessor rows plus its delta, against the rows it was built to. A delta that missed a change differs here.
		auto& kept = DrawsState::Get().kept;
		const auto it = kept.extrasMirrors.find(a_sent.version);
		static const std::vector<float> none;
		std::string first;
		const bool same = CompareExtras(it != kept.extrasMirrors.end() ? it->second : none, a_sent.rows, a_sent.tables, kept.extrasFreedRows,
			kept.extras.mismatches ? nullptr : &first);
		kept.extras.Check(same, [&] { return fmt::format("extras version {}: {}", a_sent.version, first); });
	}

	void CheckObjectRecords(const StoreUpdated<Draws::ObjectRecordStore>& a_updated)
	{
		if (!ParityDue(a_updated.frame))
			return;
		const auto& a_tables = a_updated.tables;
		auto& parity = DrawsState::Get().kept.objects;
		BindlessObject fresh;
		const auto& records = a_updated.store.records.Get();
		const std::size_t count = a_tables.objects.size();
		for (std::size_t r = 0; r < count; ++r) {
			BuildObjectRecord(a_tables, static_cast<std::uint32_t>(r), fresh);
			parity.Check(std::memcmp(&fresh, &records[r], sizeof(fresh)) == 0, [&] {
				const auto* geometry = r < a_tables.objectGeometry.size() ? a_tables.objectGeometry[r] : nullptr;
				return fmt::format("record {} '{}'", r, geometry && geometry->name.c_str() ? geometry->name.c_str() : "?");
			});
		}
	}

	void CheckGeometryDraws(const StoreUpdated<Draws::GeometryStore>& a_updated)
	{
		if (!ParityDue(a_updated.frame))
			return;
		const auto& a_tables = a_updated.tables;
		const std::size_t count = a_tables.geometries.size();
		const auto& packed = a_updated.store.packed.Get();
		std::size_t differs = count;
		for (std::size_t g = 0; g < count && differs == count; ++g) {
			const GeometryDraw fresh = PackGeometryDraw(a_tables, static_cast<std::uint32_t>(g), count);
			if (std::memcmp(&fresh, &packed[g], sizeof(fresh)) != 0)
				differs = g;
		}
		DrawsState::Get().kept.geometry.Check(differs == count, [&] { return fmt::format("slot {}", differs); });
	}

	void CheckDrawBound(const StoreUpdated<Draws::DrawBoundStore>& a_updated)
	{
		if (!ParityDue(a_updated.frame))
			return;
		const auto& s = a_updated.store;
		const auto scan = ScanDrawBound(a_updated.tables);
		const auto& perPipeline = scan.perPipeline;
		const std::uint32_t scanned = scan.draws;
		bool same = scanned == s.Draws();
		std::size_t differs = perPipeline.size();
		for (std::size_t p = 0; same && p < perPipeline.size(); ++p)
			if (perPipeline[p] != s.PipelineDraws(p)) {
				same = false;
				differs = p;
			}
		// And the casting draws per mode and key.
		const auto& modeKeys = scan.modeKeys;
		std::uint32_t modeDiffers = kShadowModeCount;
		for (std::uint32_t m = 0; same && m < kShadowModeCount; ++m)
			if (modeKeys[m] != s.modeKeyDraws[m]) {
				same = false;
				modeDiffers = m;
			}
		DrawsState::Get().kept.drawBound.Check(same, [&] {
			return differs < perPipeline.size()   ? fmt::format("pipeline slot {}: {} kept, {} scanned", differs, s.PipelineDraws(differs), perPipeline[differs]) :
			       modeDiffers < kShadowModeCount ? fmt::format("shadow mode {}: {} keys kept, {} scanned", modeDiffers, s.modeKeyDraws[modeDiffers].size(), modeKeys[modeDiffers].size()) :
			                                        fmt::format("{} draws kept, {} scanned", s.Draws(), scanned);
		});
	}

	void CheckShadingSampled(const SceneTables& a_tables)
	{
		// A shading row is sampled once, when named. A row still zero at two checks was never sampled and draws with alpha 0.
		// Frames whose rows are not done are skipped.
		const auto* shading = FrameValues::Get().ShadingIfDone();
		if (!shading)
			return;
		auto& s = DrawsState::Get().frameValues;
		auto& before = DrawsState::Get().shadingUnsampledBefore;
		const std::size_t count = std::min(a_tables.objects.size(), a_tables.residentSlot.size());
		before.resize(count, 0);
		for (std::uint32_t slot = 0; slot < count; ++slot) {
			const bool resident = a_tables.residentSlot[slot] && !(a_tables.objects[slot].flags & (kObjectNoBindings | kObjectFree));
			const bool unsampled = resident && (slot >= shading->size() || (*shading)[slot].written == 0);
			s.shadingChecks += resident ? 1 : 0;
			if (unsampled && before[slot] && s.shadingUnsampled++ == 0) {
				const auto* geometry = slot < a_tables.objectGeometry.size() ? a_tables.objectGeometry[slot] : nullptr;
				s.shadingFirst = fmt::format("slot {} '{}' (flags {:08X})", slot, geometry && geometry->name.c_str() ? geometry->name.c_str() : "?",
					a_tables.objects[slot].flags);
			}
			before[slot] = unsampled ? 1 : 0;
		}
	}
}
