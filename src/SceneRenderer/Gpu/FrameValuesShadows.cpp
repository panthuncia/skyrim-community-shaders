// FrameValues: what a sampling job sampled, for the local shadow lights' events (ShadowEvents.h).

#include "SceneRenderer/Gpu/FrameValuesImpl.h"
#include "SceneRenderer/Gpu/ShadowEvents.h"

#include "Utils/Zones.h"

namespace SceneRenderer
{
	void FrameValues::Impl::TellShadowEvents(const Job& a_job)
	{
		DCLF_ZONE("CS.DCLF.FrameValues.ShadowEvents");
		const auto start = std::chrono::steady_clock::now();
		// The palette blocks whose drawn half changed, by its first row, with their clock.
		auto& posed = shadowPosed;
		posed.clear();
		for (const auto& chunk : sampleChanged) {
			for (const auto& block : chunk.blocks)
				if (block.posed)
					posed[PaletteRowsOf(block.offset, block.rows).current] = block.clock;
			// A class's rows follow every sample, or every render.
			for (const auto& [first, count] : chunk.paletteRuns)
				posed[first] = kNoClock;
			for (const auto& held : chunk.held)
				if (held.copy)
					posed[PaletteRowsOf(held.offset, held.rows).current] = kNoClock;
		}
		auto& sampled = shadowSampled;
		sampled.clear();
		for (const auto& listed : sampleItems) {
			const auto& item = *listed.item;
			if (item.firstPerson)
				continue;
			const auto add = [&](std::uint32_t a_slot) {
				if (a_slot >= slotSamples.size())
					return;
				std::uint8_t clock = slotSamples[a_slot].clock;
				const auto block = item.boneRows ? posed.find(PaletteRowsOf(item.boneOffset, item.boneRows).current) : posed.end();
				if (block != posed.end())
					clock |= block->second;
				sampled.push_back({ a_slot, static_cast<std::uint8_t>(clock & kClockMask), block != posed.end(), (clock & kPlayerBody) != 0 });
			};
			add(item.slot);
			if (item.layerSlot != kNoObjectSlot)
				add(item.layerSlot);
		}
		shadowTurned.clear();
		for (const auto& [slot, turned] : turnedRows)
			shadowTurned.push_back(slot);
		ShadowEvents::OnSampled(a_job.seq, a_job.times.clock, rows.Get(), sampled, shadowTurned, start);
	}
}
