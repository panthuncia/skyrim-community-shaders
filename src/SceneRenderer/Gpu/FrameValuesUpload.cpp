// The frame values' upload job: brings the drawn rows to the render's ticket and presentation time (FrameValuesDrawn.cpp,
// FrameValuesBlend.cpp) and writes what each version lacks to the scatter's staging.

#include "SceneRenderer/Gpu/FrameValuesImpl.h"
#include "Utils/AtomicStats.h"

namespace SceneRenderer
{
	namespace
	{
		/** @brief Past one part, whole parts of one size, which any area's empty chunks fit. The arena rounds a smaller area to a power of two. */
		std::uint64_t StagingBytes(std::uint64_t a_bytes)
		{
			using FrameValuesScatter::kStagingPartBytes;
			return a_bytes <= kStagingPartBytes ? a_bytes : (a_bytes + kStagingPartBytes - 1) / kStagingPartBytes * kStagingPartBytes;
		}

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

	namespace
	{
		/** @brief Replaces the bytes of a_ranges that a_overrides cover. Both sorted, the overrides disjoint. */
		void SpliceOverrides(std::vector<org::StreamingUploadRange>& a_ranges, std::span<const org::StreamingUploadRange> a_overrides,
			std::vector<org::StreamingUploadRange>& a_spliced)
		{
			a_spliced.clear();
			for (const auto& range : a_ranges) {
				std::size_t at = range.dstOffset;
				const std::size_t end = range.dstOffset + range.size;
				const auto piece = [&](std::size_t a_from, std::size_t a_to) {
					if (a_from < a_to)
						a_spliced.push_back({ static_cast<const std::byte*>(range.data) + (a_from - range.dstOffset), a_to - a_from, a_from });
				};
				auto it = std::ranges::upper_bound(a_overrides, at, std::less{}, [](const org::StreamingUploadRange& a_range) { return a_range.dstOffset + a_range.size; });
				for (; it != a_overrides.end() && it->dstOffset < end; ++it) {
					piece(at, std::min(end, it->dstOffset));
					at = std::max(at, it->dstOffset + it->size);
				}
				piece(at, end);
			}
			a_spliced.insert(a_spliced.end(), a_overrides.begin(), a_overrides.end());
			a_ranges.swap(a_spliced);
		}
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
		if (!target.ref || !target.units || !a_job.header)
			return;
		// A version the confirmed upload did not fill is written whole. Rows past the version wait for a bigger one.
		const std::uint64_t from = sendWhole ? 0 : HeldEpoch(a_job, b).value_or(0);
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
			// The scatter copies whole blocks, so any other piece would write over its neighbour.
			if ((range.dstOffset | range.size) % Api::kFrameRowAlignment)
				throw std::runtime_error(fmt::format("buffer {} sends {} bytes at {}, which is not whole blocks of {}", a_buffer, range.size, range.dstOffset, Api::kFrameRowAlignment));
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
		if (!target.ref || !target.units || !a_job.header)
			return;
		// As above.
		const std::uint64_t from = sendWhole ? 0 : HeldEpoch(a_job, b).value_or(0);
		if (a_rows.Size() > target.units)
			rowsPastVersion += a_rows.Size() - target.units;
		auto& ranges = gatherRanges;
		ranges.clear();
		a_rows.Emit(from, [&](const void* a_data, std::size_t a_bytes, std::size_t a_offset) { ranges.push_back({ a_data, a_bytes, a_offset }); }, static_cast<std::size_t>(target.units));
		if (!a_overrides.empty())
			SpliceOverrides(ranges, a_overrides, splicedRanges);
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

	FrameValues::Impl::ScatterBound FrameValues::Impl::FullBound(const FrameValueTargets& a_targets)
	{
		using namespace FrameValuesScatter;
		// No send passes its version's rows and a version's pieces do not overlap, so the scattered versions' bytes hold any upload's rows. A piece
		// takes a table entry for each kChunkBytes it spans and pads to 16 bytes. The spare entries, 4096 and one for every 4 KB of rows, hold a
		// whole send's runs at least twice over. A delta with more runs goes whole.
		ScatterBound bound;
		std::uint64_t versionBytes = 0;
		for (std::size_t b = 0; b < a_targets.size(); ++b) {
			const auto& target = a_targets[b];
			if (!target.ref || !target.units || !Scattered(b))
				continue;
			const std::uint64_t bytes = (target.bytes + 15) & ~std::uint64_t(15);
			versionBytes += bytes;
			bound.entries += (bytes + kChunkBytes - 1) / kChunkBytes;
		}
		bound.entries += 4096 + versionBytes / 4096;
		bound.dataBytes = versionBytes + bound.entries * 16;
		return bound;
	}

	FrameValuesScatter::Layout FrameValues::Impl::LayoutAt(std::uint64_t a_at, std::uint64_t a_entries, std::uint64_t a_dataBytes)
	{
		FrameValuesScatter::Layout layout;
		layout.tableAt = static_cast<std::uint32_t>((a_at + 15) & ~std::uint64_t(15));
		layout.tableEntries = static_cast<std::uint32_t>(a_entries);
		layout.dataAt = layout.tableAt + a_entries * sizeof(FrameValuesScatter::Chunk);
		layout.dataBytes = a_dataBytes;
		return layout;
	}

	RenderGraph::Staging FrameValues::Impl::AcquireParts(std::string_view a_area, FrameValuesScatter::Layout& a_layout, std::uint64_t a_bytes,
		org::FrameArena::OversizeMemory a_memory, StagingParts& a_parts)
	{
		using namespace FrameValuesScatter;
		a_parts.clear();
		a_bytes = (std::max)(a_bytes, a_layout.Bytes());
		if (a_bytes <= kStagingPartBytes) {
			auto region = ::RenderGraph::AcquireStaging(a_area, a_bytes, a_memory);
			a_parts.push_back(region.get());
			return region;
		}
		// A chunk's rows stay in one region, so each region after the first counts kChunkBytes less for what the one before may leave unused. Whole
		// parts of a_bytes hold that much less, and at least the layout's rows.
		const std::uint64_t whole = a_bytes / kStagingPartBytes;
		const std::uint64_t wanted = (std::max)(a_layout.dataBytes, a_bytes - a_layout.dataAt - (whole > 0 ? whole - 1 : 0) * kChunkBytes);
		const std::uint64_t first = (std::max)(kStagingPartBytes, (a_layout.dataAt + kChunkBytes + 255) & ~std::uint64_t(255));
		auto holder = std::make_shared<std::vector<RenderGraph::Staging>>();
		holder->push_back(::RenderGraph::AcquireStaging(a_area, first, a_memory));
		std::uint64_t rows = first - a_layout.dataAt;
		while (rows < wanted) {
			holder->push_back(::RenderGraph::AcquireStaging(a_area, kStagingPartBytes, a_memory));
			rows += kStagingPartBytes - kChunkBytes;
		}
		for (const auto& part : *holder)
			a_parts.push_back(part.get());
		a_layout.dataBytes = rows;
		const auto* front = holder->front().get();
		return RenderGraph::Staging(std::move(holder), front);
	}

	void FrameValues::Impl::ReserveStaging(Job& a_job)
	{
		using namespace FrameValuesScatter;
		namespace Retirement = ::RenderGraph::Frame::Retirement;
		const auto full = FullBound(a_job.targets);
		// An overflow region comes back once the upload it was lent to is done. When that wrote there, its frame's scatter reads it until the GPU
		// passes this point.
		OverflowSlot* free = nullptr;
		const std::uint64_t completed = Retirement::Clock()->Completed();
		for (auto& slot : overflowSlots) {
			if (slot.lentTo && done.load(std::memory_order_acquire) >= slot.lentTo) {
				if (slot.usedBy.load(std::memory_order_acquire) == slot.lentTo)
					slot.busyUntil = Retirement::SubmittedPoint();
				slot.lentTo = 0;
			}
			if (!free && !slot.lentTo && completed >= slot.busyUntil)
				free = &slot;
		}
		const bool lend = free != nullptr;
		if (lend) {
			// Made again with half again the bound when the set outgrew it, or when it is over three times the bound. It is in host memory: only a
			// load's whole writes or a burst use it.
			auto& slot = *free;
			const bool outgrown = slot.layout.tableEntries < full.entries || slot.layout.dataBytes < full.dataBytes;
			const bool oversized = slot.layout.Bytes() > 3 * LayoutAt(0, full.entries, full.dataBytes).Bytes();
			if (!slot.region || outgrown || oversized) {
				slot.layout = LayoutAt(0, full.entries + full.entries / 2, full.dataBytes + full.dataBytes / 2);
				slot.region = AcquireParts("frame values scatter overflow", slot.layout, StagingBytes(slot.layout.Bytes()), org::FrameArena::OversizeMemory::Host, slot.parts);
				std::uint64_t total = 0;
				for (const auto& other : overflowSlots)
					total += other.region ? other.layout.Bytes() : 0;
				overflowSize.store(total, std::memory_order_relaxed);
			}
			a_job.overflow = slot.region;
			a_job.overflowParts = slot.parts;
			a_job.overflowLayout = slot.layout;
			a_job.overflowSlot = static_cast<std::size_t>(&slot - overflowSlots.data());
			slot.lentTo = a_job.seq;
		} else {
			fullReservations.fetch_add(1, std::memory_order_relaxed);
		}
		// The own region: twice the larger of the last two windows' peaks, at least 1 MB of rows and 1024 entries, at most the bound. Without the
		// overflow it holds the bound.
		if (++needWindowKicks >= 128) {
			needWindowKicks = 0;
			needDataLast = needData.exchange(0, std::memory_order_relaxed);
			needEntriesLast = needEntries.exchange(0, std::memory_order_relaxed);
		}
		const std::uint64_t headerBytes = HeaderBytes(a_job.targets.size());
		std::uint64_t entries = full.entries, dataBytes = full.dataBytes;
		if (lend) {
			const auto peakData = (std::max)(needDataLast, needData.load(std::memory_order_relaxed));
			const auto peakEntries = (std::max)(needEntriesLast, needEntries.load(std::memory_order_relaxed));
			dataBytes = std::clamp<std::uint64_t>(2 * peakData, std::min<std::uint64_t>(1u << 20, full.dataBytes), full.dataBytes);
			entries = std::clamp<std::uint64_t>(2 * peakEntries, std::min<std::uint64_t>(1024, full.entries), full.entries);
		}
		a_job.layout = LayoutAt(headerBytes, entries, dataBytes);
		// A step goes up at once and down only after kStepDownKicks kicks in a row fit a lower one. Going down at once would let the arena free the
		// larger step's chunks, which the next swing up makes again (on D3D12 each is a committed buffer, several ms to make or release).
		constexpr std::uint32_t kStepDownKicks = 600;
		std::uint64_t step = StagingBytes(a_job.layout.Bytes());
		if (step >= stagingStep || ++lowerStepKicks >= kStepDownKicks) {
			stagingStep = step;
			lowerStepKicks = 0;
		} else {
			step = stagingStep;
		}
		// Larger areas are for a load or a burst, one per frame in flight. In video memory they would add a few hundred MB to a load's peak, for rows
		// the GPU reads once.
		const auto memoryFor = [](std::uint64_t a_bytes) { return a_bytes > kVideoStagingBytes ? org::FrameArena::OversizeMemory::Host : kStagingMemory; };
		const std::uint64_t asked = a_job.layout.Bytes();  // AcquireParts raises the layout to all the parts hold
		a_job.header = AcquireParts("frame values scatter", a_job.layout, step, memoryFor(step), a_job.headerParts);
		// Past three quarters of a split step, half again its parts are made ahead on a background worker, so a larger step finds parts whose
		// driver allocations (a few ms each on D3D12) are done.
		if (step > kStagingPartBytes && asked * 4 > step * 3 && step != prewarmedStep) {
			prewarmedStep = step;
			(void)::RenderGraph::PrewarmStaging("frame values scatter", kStagingPartBytes,
				static_cast<std::uint32_t>(a_job.headerParts.size() / 2 + 1), memoryFor(step + step / 2));
		}
		const Header written{ .targets = static_cast<std::uint32_t>(a_job.targets.size()) };
		std::memcpy(a_job.header->mapped, &written, sizeof(written));
		auto* refs = reinterpret_cast<RenderGraph::BufferRef*>(a_job.header->mapped + sizeof(Header));
		for (std::size_t b = 0; b < a_job.targets.size(); ++b)
			refs[b] = a_job.targets[b].ref;
		stagingReserved.fetch_add(a_job.layout.Bytes(), std::memory_order_relaxed);
	}

	bool FrameValues::Impl::WriteScatter(const Job& a_job)
	{
		DCLF_ZONE("CS.DCLF.FrameValues.Scatter");
		if (!a_job.header)
			return true;
		using namespace FrameValuesScatter;
		std::uint64_t chunks = 0, dataBytes = 0;
		for (const auto& piece : scatterPieces) {
			chunks += (piece.bytes + kChunkBytes - 1) / kChunkBytes;
			dataBytes += (piece.bytes + 15) & ~std::uint64_t(15);
		}
		Util::AtomicMax(needData, dataBytes);
		Util::AtomicMax(needEntries, chunks);
		const auto fits = [&](const Layout& a_layout) { return chunks <= a_layout.tableEntries && dataBytes <= a_layout.dataBytes; };
		const StagingParts* parts = nullptr;
		const Layout* layout = nullptr;
		if (fits(a_job.layout)) {
			parts = &a_job.headerParts;
			layout = &a_job.layout;
		} else if (a_job.overflow && fits(a_job.overflowLayout)) {
			parts = &a_job.overflowParts;
			layout = &a_job.overflowLayout;
			overflowSlots[a_job.overflowSlot].usedBy.store(a_job.seq, std::memory_order_release);
			overflowUploads.fetch_add(1, std::memory_order_relaxed);
		} else {
			return false;
		}
		const auto start = std::chrono::steady_clock::now();
		if (chunks) {
			const auto& regions = *parts;
			auto* table = reinterpret_cast<Chunk*>(regions[0]->mapped + layout->tableAt);
			// The rows follow the table in the first region, then fill each next region from its start, a chunk's rows in one region. srcByte counts from
			// the view's start, which is the region's chunk.
			std::size_t part = 0;
			std::uint64_t at = layout->dataAt;
			std::size_t c = 0;
			for (const auto& piece : scatterPieces) {
				for (std::uint64_t copied = 0; copied < piece.bytes; copied += kChunkBytes) {
					const std::uint64_t bytes = (std::min<std::uint64_t>)(kChunkBytes, piece.bytes - copied);
					const std::uint64_t padded = (bytes + 15) & ~std::uint64_t(15);
					if (at + padded > regions[part]->size) {
						if (part + 1 >= regions.size()) {
							logger::error("[DCLF] frame values: the scatter's rows outgrew their {} staging regions", regions.size());
							return false;
						}
						++part;
						at = 0;
					}
					const auto* region = regions[part];
					std::memcpy(region->mapped + at, static_cast<const std::byte*>(piece.data) + copied, bytes);
					table[c++] = { .target = piece.buffer, .dstByte = static_cast<std::uint32_t>(piece.dstOffset + copied), .srcByte = static_cast<std::uint32_t>(region->offset + at), .bytes = static_cast<std::uint32_t>(bytes), .view = region->srvIndex };
					at += padded;
				}
			}
			auto* header = reinterpret_cast<Header*>(a_job.header->mapped);
			header->view = regions[0]->srvIndex;
			header->table = static_cast<std::uint32_t>(regions[0]->offset + layout->tableAt);
			// The table, rows and view before the count: the scatter reads the count first.
			std::atomic_thread_fence(std::memory_order_release);
			header->chunks = static_cast<std::uint32_t>(chunks);
		}
		stagingWriteUs += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count());
		for (std::size_t b = 0; b < pending.size(); ++b)
			if (gathered & (std::uint64_t(1) << b))
				pending[b].valid = true;
		return true;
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
		// A field can be shorter than the block the scatter copies, so the whole row goes out with its held fields' earlier bytes in it.
		heldRows.clear();
		for (auto& [key, held] : heldFields) {
			const std::uint64_t slot = key / Extensions::kShadingRowFields;
			++fieldsHeld;
			const auto& range = kShadingFieldRanges[key % Extensions::kShadingRowFields];
			if (slot < drawn.shading.Size() && slot < shadingUnits) {
				auto& row = heldRows.try_emplace(slot, drawn.shading.Get()[static_cast<std::size_t>(slot)]).first->second;
				std::memcpy(reinterpret_cast<std::byte*>(&row) + range.offset, held.previous.data(), range.bytes);
				held.sent = true;
			}
		}
		for (const auto& [slot, row] : heldRows)
			a_overrides.push_back({ &row, sizeof(row), static_cast<std::size_t>(slot) * sizeof(row) });
		std::ranges::sort(a_overrides, {}, &org::StreamingUploadRange::dstOffset);
	}

	void FrameValues::Impl::Upload(const Job& a_job)
	{
		DCLF_ZONE("CS.DCLF.FrameValues.Upload");
		GatherAll(a_job);
		EndStep(StallProbe::ValuesStep::Gather);
		if (WriteScatter(a_job))
			return;
		// The runs outgrew the table Kick sized. Sending each version whole is right too, since the kept arrays hold every row current, and takes few
		// runs. It always fits: the own region or the lent overflow holds the bound.
		if (wholeResends++ == 0)
			logger::warn("[DCLF] frame values {}: {} runs outgrew the scatter's table ({} entries); this upload sends every version whole", a_job.seq,
				scatterPieces.size(), a_job.layout.tableEntries);
		sendWhole = true;
		GatherAll(a_job);
		sendWhole = false;
		if (!WriteScatter(a_job))
			throw std::runtime_error(fmt::format("its whole versions ({} pieces) do not fit the staging Kick sized ({} table entries and {} bytes, overflow {} and {})",
				scatterPieces.size(), a_job.layout.tableEntries, a_job.layout.dataBytes, a_job.overflow ? a_job.overflowLayout.tableEntries : 0,
				a_job.overflow ? a_job.overflowLayout.dataBytes : 0));
	}

	void FrameValues::Impl::GatherAll(const Job& a_job)
	{
		scatterPieces.clear();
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
