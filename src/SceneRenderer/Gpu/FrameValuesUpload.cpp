// The frame values' upload job: brings the drawn rows to the render's ticket and presentation time (FrameValuesDrawn.cpp,
// FrameValuesBlend.cpp) and writes what each version lacks to the scatter's staging.

#include "SceneRenderer/Gpu/FrameValuesImpl.h"
#include "SceneRenderer/Gpu/ScatterRuns.h"
#include "Utils/AtomicStats.h"

namespace SceneRenderer
{
	namespace
	{
		/** @brief Copied whole so far, because a view held an array when a build first wrote it. */
		template <class... Rows>
		std::uint64_t CopiedBytes(const Rows&... a_rows)
		{
			return (a_rows.CopyStats().bytesCopied + ...);
		}
	}

	void FrameValues::Impl::BeginProbe(const Job& a_job)
	{
		probedAt = 0;
		if (!StallProbe::On())
			return;
		probed = {};
		probed.seq = a_job.seq;
		probed.kickNs = a_job.kickNs;
		probed.dispatchNs = a_job.dispatchNs;
		probed.startNs = probedAt = Util::ClockNs();
		probed.cycles = Util::ThreadCycles();
	}

	void FrameValues::Impl::EndProbe()
	{
		if (!probedAt)
			return;
		EndStep(StallProbe::ValuesStep::Publish);
		probed.endNs = probedAt;
		probed.cycles = Util::ThreadCycles() - probed.cycles;
		probed.cpu = ::GetCurrentProcessorNumber();
		StallProbe::OnValuesJob(probed);
		probedAt = 0;
	}

	void FrameValues::Impl::SampleRenderSide(const Job& a_job, bool a_startsCulls)
	{
		DCLF_ZONE("CS.DCLF.FV.S.RenderSidePools");
		std::size_t probedPools = 0;
		ForEachRegistered(a_job, Pools::RenderSide, [&](const Api::FrameRowSet& a_entry, Api::FrameRowSetProducer& a_producer) {
			const auto p = probedPools++;
			if (a_entry.startsCulls != a_startsCulls)
				return;
			const auto began = probedAt ? Util::ClockNs() : 0;
			a_entry.sample(a_producer);
			if (began && p < StallProbe::kValuesPools) {
				StallProbe::NameValuesPool(p, a_entry.name.data());
				probed.poolNs[p] = Util::ClockNs() - began;
			}
		});
	}

	void FrameValues::Impl::RunUpload(Job& a_job)
	{
		DCLF_ZONE("CS.DCLF.FrameValues");
		using Step = StallProbe::ValuesStep;
		BeginProbe(a_job);
		WaitTurn(a_job.chain);
		EndStep(Step::Turn);
		// With one of the last render's views held, this job's first write would copy the whole array. That render's thread reads none until this job is
		// done, since it kicked it.
		renderRows.reset();
		renderPalettes.reset();
		renderShading.reset();
		drawnChanges.rows = nullptr;
		drawnChanges.paletteRows = nullptr;
		const std::uint64_t copiedBefore = probedAt ? CopiedBytes(drawn.rows, drawn.palettes, drawn.shading) : 0;
		const std::uint64_t runsBefore = runs.load(std::memory_order_relaxed), bytesBefore = bytes.load(std::memory_order_relaxed);
		// The last upload's sends are in the versions only if an epoch took its scatter. Otherwise they are sent again.
		for (std::size_t b = 0; b < pending.size(); ++b) {
			if (a_job.lastScattered && pending[b].valid)
				confirmed[b] = pending[b];
			pending[b].valid = false;
		}
		if (a_job.lastScattered && pendingOwners)
			confirmedOwners = pendingOwners;
		pendingOwners.reset();
		// The versions' shading rows name these until the job's scatter replaces them.
		if (confirmedOwners)
			a_job.fieldResources->push_back(confirmedOwners);
		// A late twin keeps the journal only while the late poses run, or every upload in between would read its history.
		const bool lateCounted = a_job.latePlan || lastUploadLate;
		lastUploadLate = a_job.latePlan != nullptr;
		drawnFloors = DrawnFloors(a_job, lateCounted);
		// The game-side samples until the next upload open at the same floor.
		for (std::size_t i = 0; i < a_job.registered.size(); ++i)
			registered[i].sampleFloor = a_job.registered[i].oldestContentEpoch = HeldEpoch(a_job, kFrameValueBuffers + i);
		const auto start = std::chrono::steady_clock::now();
		try {
			// Each upload opens its own builds, so what it applies and marks is a new content epoch that every version is sent.
			OpenDrawnBuilds(drawnFloors);
			EndStep(Step::Open);
			// Only forced early applies (kMaxStaged) can have sent a later ticket's rows than this render's.
			if (drawn.applied > a_job.ticketSample)
				++aheadUploads;
			const std::uint64_t appliedSeq = drawn.applied;
			ApplyStaged(a_job.ticketSample);
			EndStep(Step::Apply);
			if (!staged.empty())
				++heldBack;
			// The late copies' rows of the last upload go back to the plain rows in the versions that held them.
			MarkLateDirty();
			DrawStill();
			EndStep(Step::Still);
			BlendDrawn(a_job);
			EndStep(Step::Blend);
			TurnDrawn(a_job);
			EndStep(Step::Billboards);
			NotifyPalettesDrawn(a_job);
			const auto& out = drawn.rows.Get();
			if (StallProbe::On())
				MeasureDrawnBodies(a_job.seq, drawn.palettes.Get());
			EndStep(Step::Probe);
			StoreLiveSpheres(a_job, out);
			EndStep(Step::Live);
			StoreForwardRows(a_job, out);
			EndStep(Step::Forward);
			PostSnapshotSpheres(a_job, out);
			EndStep(Step::Spheres);
			{
				DCLF_ZONE("CS.DCLF.FV.S.OnSampled");
				Direct::OnFrameValuesSampled(a_job.seq, std::span<const BindlessPlacement>(out));
			}
			// The recorders wait for the culls, so the row set that starts them goes first.
			SampleRenderSide(a_job, true);
			EndStep(Step::Pools);
			ExpandHeld(a_job, drawn.applied == appliedSeq);
			EndStep(Step::Held);
			SampleRenderSide(a_job, false);
			EndStep(Step::Pools);
			if (a_job.latePlan)
				BuildLateRows(a_job);
			EndStep(Step::Late);
			ReleaseFields(a_job);
			// Before the rows are sent: what waits for this goes on meanwhile, and the GPU waits for them anyway.
			FollowChanges(a_job);
			Upload(a_job);
			if (heldFields.empty())
				settledSample.store(drawn.applied, std::memory_order_release);
			EndStep(Step::Write);
			uploadUs += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count());
		} catch (const std::exception& e) {
			::RenderGraph::Fatal("Drawcall Limit Fix", fmt::format("frame values {} failed: {}", a_job.seq, e.what()));
		}
		// The CPU stage may not have published the frame's CullFrame, whose culls the forward draws' recorders wait for.
		Direct::SettleCullFrame(a_job.cullPromise);
		// Always, from the CPU: the frame's scatters wait for it.
		if (!a_job.timeline || !*a_job.timeline || (*a_job.timeline)->HostSignal(a_job.seq) != rhi::Result::Ok)
			::RenderGraph::Fatal("Drawcall Limit Fix", fmt::format("frame values {} could not signal the frame's wait; the GPU would wait for it forever", a_job.seq));
		const auto total = std::exchange(pendingSampleUs, 0) +
		                   static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count());
		Util::AtomicMax(maxTotalUs, total);
		++frames;
		renderRows = drawn.rows.Shared();
		renderPalettes = drawn.palettes.Shared();
		renderShading = drawn.shading.Shared();
		done.store(a_job.seq, std::memory_order_release);
		if (probedAt) {
			probed.copiedKb = static_cast<std::uint32_t>((CopiedBytes(drawn.rows, drawn.palettes, drawn.shading) - copiedBefore) / 1024);
			probed.runs = static_cast<std::uint32_t>(runs.load(std::memory_order_relaxed) - runsBefore);
			probed.sentKb = static_cast<std::uint32_t>((bytes.load(std::memory_order_relaxed) - bytesBefore) / 1024);
		}
		EndProbe();
		EndTurn(a_job.chain);
	}

	std::optional<std::uint64_t> FrameValues::Impl::HeldEpoch(const Job& a_job, std::size_t a_buffer) const
	{
		const auto& held = confirmed[a_buffer];
		if (!held.valid || !a_job.targets[a_buffer].serial || held.serial != a_job.targets[a_buffer].serial)
			return std::nullopt;  // written whole next, so it needs no history
		return held.epoch;
	}

	void FrameValues::Impl::GatherPool(const Job& a_job, std::size_t a_pool, std::uint64_t a_contentEpoch, const void* a_view, Api::FrameRowSetProducer::EmitRowsFn a_emit)
	{
		const std::size_t b = kFrameValueBuffers + a_pool;
		const auto& target = a_job.targets[b];
		if (!target.ref || !target.units || !a_job.staging)
			return;
		// A version the confirmed upload did not fill is written whole. Rows past the version wait for a bigger one.
		const std::uint64_t from = HeldEpoch(a_job, b).value_or(0);
		auto& ranges = gatherRanges;
		ranges.clear();
		auto put = [&](const void* a_data, std::size_t a_bytes, std::size_t a_offset) { ranges.push_back({ a_data, a_bytes, a_offset }); };
		using Put = decltype(put);
		const Api::FrameRowSetProducer::RowSink sink{ &put, [](void* a_owner, const void* a_data, std::size_t a_bytes, std::size_t a_offset) {
														 (*static_cast<Put*>(a_owner))(a_data, a_bytes, a_offset);
													 } };
		const Api::FrameRowSetProducer::SendTarget sendTarget{ target.address, target.units };
		{
			DCLF_ZONE("CS.DCLF.FrameValues.Send.Emit");
			a_emit(a_view, from, sendTarget, sink);
		}
		QueueGathered(a_job, b, registered[a_pool].sent, a_contentEpoch);
	}

	void FrameValues::Impl::QueueGathered(const Job& a_job, std::size_t a_buffer, Sent& a_sent, std::uint64_t a_contentEpoch)
	{
		for (const auto& range : gatherRanges) {
			scatterPieces.push_back({ static_cast<std::uint32_t>(a_buffer), range.data, range.size, range.dstOffset });
			a_sent.bytes += range.size;
			bytes += range.size;
		}
		a_sent.runs += gatherRanges.size();
		runs += gatherRanges.size();
		pending[a_buffer] = { a_job.targets[a_buffer].serial, a_contentEpoch, false };
		gathered |= std::uint64_t(1) << a_buffer;
	}

	// Emitted from the rows themselves. No producer writes them until the scatter's staging holds them.
	template <class T>
	void FrameValues::Impl::Gather(const Job& a_job, FrameValueBuffer a_buffer, const KeptWholeArray<T>& a_rows, std::span<const org::StreamingUploadRange> a_overrides)
	{
		const auto b = static_cast<std::size_t>(a_buffer);
		const auto& target = a_job.targets[b];
		if (!target.ref || !target.units || !a_job.staging)
			return;
		// As above.
		const std::uint64_t from = HeldEpoch(a_job, b).value_or(0);
		if (a_rows.Size() > target.units)
			rowsPastVersion += a_rows.Size() - target.units;
		auto& ranges = gatherRanges;
		ranges.clear();
		a_rows.Emit(from, [&](const void* a_data, std::size_t a_bytes, std::size_t a_offset) { ranges.push_back({ a_data, a_bytes, a_offset }); }, static_cast<std::size_t>(target.units));
		if (!a_overrides.empty())
			ScatterRuns::Join(ranges, a_overrides, reinterpret_cast<const std::byte*>(a_rows.Get().data()), org::async::kKeptMergeGapBytes);
		scatterPatches[b].assign(a_overrides.begin(), a_overrides.end());
		QueueGathered(a_job, b, builtInSent[b % kBuiltInPools], a_rows.ContentEpoch());
	}

	std::array<std::optional<std::uint64_t>, FrameValues::kBuiltInPools> FrameValues::Impl::DrawnFloors(const Job& a_job, bool a_lateCounted) const
	{
		const auto holds = [&](FrameValueBuffer a_buffer) { return HeldEpoch(a_job, static_cast<std::size_t>(a_buffer)); };
		const auto lower = [](std::optional<std::uint64_t> a_a, std::optional<std::uint64_t> a_b) {
			return a_a && a_b ? std::optional(std::min(*a_a, *a_b)) : (a_a ? a_a : a_b);
		};
		std::array<std::optional<std::uint64_t>, kBuiltInPools> floors;
		floors[kPlacements] = holds(FrameValueBuffer::Placements);
		floors[kPalettes] = holds(FrameValueBuffer::Palettes);
		floors[kShading] = holds(FrameValueBuffer::Shading);
		if (a_lateCounted) {
			floors[kPlacements] = lower(floors[kPlacements], holds(FrameValueBuffer::PlacementsLate));
			floors[kPalettes] = lower(floors[kPalettes], holds(FrameValueBuffer::PalettesLate));
		}
		return floors;
	}

	void FrameValues::Impl::WriteScatter(const Job& a_job)
	{
		DCLF_ZONE("CS.DCLF.FrameValues.Scatter");
		using namespace FrameValuesScatter;
		// Runs that lie less than two entries apart would take more than MostBytes.
		static_assert(org::async::kKeptMergeGapBytes >= 2 * sizeof(Chunk) && kChunkBytes % 16 == 0);
		if (!a_job.staging)
			return;
		const auto start = std::chrono::steady_clock::now();
		const auto& memory = *a_job.staging.memory;
		std::uint64_t chunks = 0, rowBytes = 0;
		for (const auto& piece : scatterPieces) {
			chunks += (piece.bytes + kChunkBytes - 1) / kChunkBytes;
			rowBytes += (piece.bytes + 15) & ~std::uint64_t(15);
		}
		const std::uint64_t tableAt = TableAt(a_job.targets.size());
		std::uint64_t at = tableAt + chunks * sizeof(Chunk);
		const std::uint64_t need = at + rowBytes;
		sliceBytes.store(memory.SliceBytes(), std::memory_order_relaxed);
		stagingUsed += need;
		Util::AtomicMax(stagingMost, need);
		if (need > memory.SliceBytes())
			throw std::runtime_error(fmt::format("its rows need {} bytes of staging and the scene's set holds {} ({})", need, memory.SliceBytes(), DescribePieces(a_job)));
		std::byte* const slice = memory.Slice(a_job.staging.slice);
		const std::uint32_t offset = memory.Offset(a_job.staging.slice);
		// The table, then the rows.
		auto* chunk = reinterpret_cast<Chunk*>(slice + tableAt);
		std::array<std::size_t, kFrameValueBuffers> nextPatch{};
		for (const auto& piece : scatterPieces) {
			for (std::uint64_t copied = 0; copied < piece.bytes; copied += kChunkBytes) {
				const std::uint64_t bytes = (std::min<std::uint64_t>)(kChunkBytes, piece.bytes - copied);
				std::memcpy(slice + at, static_cast<const std::byte*>(piece.data) + copied, bytes);
				if (piece.buffer < kFrameValueBuffers)
					ScatterRuns::Patch(slice + at, piece.dstOffset + copied, bytes, std::span<const org::StreamingUploadRange>(scatterPatches[piece.buffer]), nextPatch[piece.buffer]);
				*chunk++ = { .target = piece.buffer, .dstByte = static_cast<std::uint32_t>(piece.dstOffset + copied), .srcByte = static_cast<std::uint32_t>(offset + at), .bytes = static_cast<std::uint32_t>(bytes) };
				at += (bytes + 15) & ~std::uint64_t(15);
			}
		}
		auto* refs = reinterpret_cast<RenderGraph::BufferRef*>(slice + sizeof(Header));
		for (std::size_t b = 0; b < a_job.targets.size(); ++b)
			refs[b] = a_job.targets[b].ref;
		*reinterpret_cast<Header*>(slice) = { .chunks = static_cast<std::uint32_t>(chunks), .table = static_cast<std::uint32_t>(offset + tableAt), .targets = static_cast<std::uint32_t>(a_job.targets.size()) };
		stagingWriteUs += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count());
		for (std::size_t b = 0; b < pending.size(); ++b)
			if (gathered & (std::uint64_t(1) << b))
				pending[b].valid = true;
	}

	std::string FrameValues::Impl::DescribePieces(const Job& a_job) const
	{
		std::string text;
		for (std::size_t b = 0; b < a_job.targets.size(); ++b) {
			std::uint64_t count = 0, sent = 0;
			for (const auto& piece : scatterPieces)
				if (piece.buffer == b) {
					++count;
					sent += piece.bytes;
				}
			if (count)
				text += fmt::format("{}buffer {}: {} bytes in {} runs of a version of {}", text.empty() ? "" : ", ", b, sent, count, a_job.targets[b].bytes);
		}
		return text;
	}

	void FrameValues::Impl::BuildLateRows(const Job& a_job)
	{
		DCLF_ZONE("CS.DCLF.FrameValues.LatePoses");
		// Only plain kept movers, not first-person members or palette rows class items.
		const auto find = [&](const void* a_geometry, LatePoses::Location& a_at) {
			const auto it = moverAt.find(a_geometry);
			if (it == moverAt.end())
				return false;
			const auto& mover = keptMovers[it->second];
			if (!mover.live || mover.item.firstPerson || mover.item.itemClass != Api::FrameValueItemClass::None)
				return false;
			const auto world = [&](std::uint32_t a_slot) {
				const auto* track = rowBlends.Find(a_slot);
				return track && track->count ? track->Newest().Row() : nullptr;
			};
			const auto* block = BlockTrackOf(mover.item.boneOffset, mover.item.boneRows);
			a_at = { mover.item.slot, mover.item.layerSlot, mover.item.boneOffset, mover.item.boneRows, world(mover.item.slot), world(mover.item.layerSlot),
				block ? block->Newest().Palette() : nullptr };
			return true;
		};
		LatePoses::BuildRows(*a_job.latePlan, find, drawn.rows.Get(), drawn.palettes.Get(), lateRows);
	}

	void FrameValues::Impl::MarkLateDirty()
	{
		for (const auto& [first, count] : lateDirtyPlacements)
			drawn.rows.MarkRange(first, count);
		for (const auto& [first, count] : lateDirtyPalettes)
			drawn.palettes.MarkRange(first, count);
		lateDirtyPlacements.clear();
		lateDirtyPalettes.clear();
	}

	void FrameValues::Impl::ReleaseFields(const Job& a_job)
	{
		std::erase_if(heldFields, [&](const auto& a_entry) {
			const auto& held = a_entry.second;
			const std::size_t b = kFrameValueBuffers + held.pool;
			if (b >= a_job.targets.size() || held.row >= a_job.targets[b].units)
				return false;
			// The version holds the row now, so the value goes out, again if an earlier upload sent the held bytes.
			if (const std::uint64_t slot = a_entry.first / Extensions::kShadingRowFields; held.sent && slot < drawn.shading.Size())
				drawn.shading.Mark(static_cast<std::size_t>(slot));
			return true;
		});
	}

	void FrameValues::Impl::HoldFields(const Job& a_job, std::vector<org::StreamingUploadRange>& a_overrides)
	{
		const std::uint64_t shadingUnits = a_job.targets[static_cast<std::size_t>(FrameValueBuffer::Shading)].units;
		for (auto& [key, held] : heldFields) {
			const std::uint64_t slot = key / Extensions::kShadingRowFields;
			++fieldsHeld;
			const auto& range = kShadingFieldRanges[key % Extensions::kShadingRowFields];
			if (slot < drawn.shading.Size() && slot < shadingUnits) {
				a_overrides.push_back({ held.previous.data(), range.bytes, static_cast<std::size_t>(slot) * sizeof(BindlessShading) + range.offset });
				held.sent = true;
			}
		}
		std::ranges::sort(a_overrides, {}, &org::StreamingUploadRange::dstOffset);
	}

	void FrameValues::Impl::Upload(const Job& a_job)
	{
		DCLF_ZONE("CS.DCLF.FrameValues.Upload");
		GatherAll(a_job);
		EndStep(StallProbe::ValuesStep::Gather);
		WriteScatter(a_job);
	}

	void FrameValues::Impl::GatherAll(const Job& a_job)
	{
		scatterPieces.clear();
		for (auto& patches : scatterPatches)
			patches.clear();
		gathered = 0;
		{
			DCLF_ZONE("CS.DCLF.FrameValues.Send.placements");
			Gather(a_job, FrameValueBuffer::Placements, drawn.rows);
		}
		{
			DCLF_ZONE("CS.DCLF.FrameValues.Send.palettes");
			Gather(a_job, FrameValueBuffer::Palettes, drawn.palettes);
		}
		// The next build marks the late rows changed, so the twins are sent the frame's rows there again. Overrides past the version wait.
		const auto inVersion = [&](FrameValueBuffer a_buffer, std::uint64_t a_endRow) { return a_endRow <= a_job.targets[static_cast<std::size_t>(a_buffer)].units; };
		auto& overrides = overrideRanges;
		if (a_job.latePlan) {
			DCLF_ZONE("CS.DCLF.FrameValues.Send.latePlacements");
			overrides.clear();
			for (std::size_t i = 0; i < lateRows.placements.size(); ++i) {
				const std::uint32_t slot = lateRows.placementSlots[i];
				lateDirtyPlacements.emplace_back(slot, 1u);
				if (inVersion(FrameValueBuffer::PlacementsLate, std::uint64_t(slot) + 1))
					overrides.push_back({ &lateRows.placements[i], sizeof(BindlessPlacement), std::size_t(slot) * sizeof(BindlessPlacement) });
			}
			std::ranges::sort(overrides, {}, &org::StreamingUploadRange::dstOffset);
			Gather(a_job, FrameValueBuffer::PlacementsLate, drawn.rows, overrides);
		}
		if (a_job.latePlan) {
			DCLF_ZONE("CS.DCLF.FrameValues.Send.latePalettes");
			overrides.clear();
			std::size_t at = 0;
			for (const auto& [first, count] : lateRows.paletteRuns) {
				lateDirtyPalettes.emplace_back(first, count);
				if (inVersion(FrameValueBuffer::PalettesLate, std::uint64_t(first) + count))
					overrides.push_back({ &lateRows.palettes[at], std::size_t(count) * sizeof(PaletteRow), std::size_t(first) * sizeof(PaletteRow) });
				at += count;
			}
			std::ranges::sort(overrides, {}, &org::StreamingUploadRange::dstOffset);
			Gather(a_job, FrameValueBuffer::PalettesLate, drawn.palettes, overrides);
		}
		{
			DCLF_ZONE("CS.DCLF.FrameValues.Send.shading");
			overrides.clear();
			HoldFields(a_job, overrides);
			auto owners = std::make_shared<ResourceOwners>();
			owners->reserve(fieldOwners.size());
			for (const auto& [key, owner] : fieldOwners)
				owners->push_back(owner);
			a_job.fieldResources->push_back(owners);
			Gather(a_job, FrameValueBuffer::Shading, drawn.shading, overrides);
			pendingOwners = std::move(owners);
		}
		// Tracy zone names are static.
		ForEachRegistered(a_job, Pools::All, [](const Api::FrameRowSet& a_entry, Api::FrameRowSetProducer& a_producer) {
			DCLF_ZONE("CS.DCLF.FrameValues.Send.Registered");
			ZoneText(a_entry.name.data(), a_entry.name.size());
			a_entry.send(a_producer);
		});
	}
}
