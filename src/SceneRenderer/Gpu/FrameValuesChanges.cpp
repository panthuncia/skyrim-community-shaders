// FrameValues: which drawn placements each upload changed (DrawnChanges.h).

#include "SceneRenderer/Gpu/FrameValuesImpl.h"

#include "Utils/Zones.h"

#include <algorithm>

namespace SceneRenderer
{
	bool DrawnChanges::PlacementSince(std::uint32_t a_slot, std::uint64_t a_upload) const
	{
		return all > a_upload || a_slot >= held || a_slot >= changed.size() || changed[a_slot] > a_upload;
	}

	void DrawnChanges::Mark(std::uint64_t a_first, std::uint64_t a_count)
	{
		const std::uint64_t end = std::min<std::uint64_t>(a_first + a_count, changed.size());
		for (std::uint64_t i = a_first; i < end; ++i)
			changed[i] = static_cast<std::uint32_t>(upload);
	}

	const BindlessPlacement* DrawnChanges::Placement(std::uint32_t a_slot) const
	{
		return rows && a_slot < rows->size() ? &(*rows)[a_slot] : nullptr;
	}

	void FrameValues::Impl::FollowChanges(const Job& a_job)
	{
		if (!a_job.changesReady)
			return;
		DCLF_ZONE("CS.DCLF.FrameValues.Changes");
		auto& c = drawnChanges;
		c.upload = a_job.seq;
		const auto units = [&](FrameValueBuffer a_buffer) { return a_job.targets[static_cast<std::size_t>(a_buffer)].units; };
		const bool late = a_job.latePlan != nullptr;
		c.held = std::min(units(FrameValueBuffer::Placements), late ? units(FrameValueBuffer::PlacementsLate) : ~0ull);
		c.changed.resize(drawn.rows.Size(), static_cast<std::uint32_t>(c.upload));
		// Without a journal to follow, any row may be another one than before.
		if (!c.journal)
			c.all = c.upload;
		else
			(void)drawn.rows.View().changes.ForEachRun(c.journal, drawn.rows.Size(), [&](std::uint64_t a_first, std::uint64_t a_count) { c.Mark(a_first, a_count); });
		c.journal = drawn.rows.ContentEpoch();
		// The late poses replace these in this render only. The next upload marks them again.
		if (late)
			for (const std::uint32_t slot : lateRows.placementSlots)
				c.Mark(slot, 1);
		c.rows = drawn.rows.Shared();
		a_job.changesReady->Open();
	}

	void FrameValues::AfterValues(std::function<void(const DrawnChanges&)> a_then)
	{
		auto& s = *impl;
		s.changesWanted = true;
		// The uploads follow the changes from the next one on. Until then any row may be a new one.
		static const DrawnChanges unknown;
		if (!s.kicked || !s.changesReady) {
			a_then(unknown);
			return;
		}
		s.changesReady->Then([&s, then = std::move(a_then)] { then(s.drawnChanges); });
	}
}
