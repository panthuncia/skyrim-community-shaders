// Plain bucket parity. Every kInterval-th colour epoch, BuildDraws' bucket sequences and count words are copied to staging and
// read a few epochs later without waiting. Each drawn sequence must be in the bucket of a set index its object's inputs have.
// A draw in another bucket would get that bucket's pipeline.

#include "DrawsState.h"
#include "DrawsView.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Observers.h"
#include "SceneRenderer/Observe/DrawEvents.h"

namespace DCLF::Diagnostics
{
	namespace
	{
		constexpr std::uint32_t kReadDelay = 3;   // colour epochs before the first read
		constexpr std::uint32_t kReadTries = 60;  // colour epochs to retry a copy still in flight before giving up

		/** @brief A staging copy of a_source, after the epoch in D3D11 stream order. Null when none was made. */
		winrt::com_ptr<ID3D11Buffer> Staging(ID3D11Buffer* a_source)
		{
			winrt::com_ptr<ID3D11Buffer> buffer;
			if (!a_source)
				return buffer;
			D3D11_BUFFER_DESC desc{};
			a_source->GetDesc(&desc);
			desc.Usage = D3D11_USAGE_STAGING;
			desc.BindFlags = 0;
			desc.MiscFlags = 0;
			desc.StructureByteStride = 0;
			desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			if (FAILED(globals::d3d::device->CreateBuffer(&desc, nullptr, buffer.put())))
				return {};
			globals::d3d::context->CopyResource(buffer.get(), a_source);
			return buffer;
		}

		std::uint32_t BufferBytes(ID3D11Buffer* a_buffer)
		{
			D3D11_BUFFER_DESC desc{};
			a_buffer->GetDesc(&desc);
			return desc.ByteWidth;
		}

		/** @brief The staged buffers mapped together without waiting. False if one is still in flight or a map failed, and then none stays mapped. */
		struct Mapped
		{
			std::array<D3D11_MAPPED_SUBRESOURCE, 3> maps{};
			std::array<ID3D11Buffer*, 3> buffers{};
			std::uint32_t mappedCount = 0;
			HRESULT failure = S_OK;

			bool Map(const DrawsState::SetClassReadback& a_readback)
			{
				buffers = { a_readback.sequences.get(), a_readback.count.get(), a_readback.classCounts.get() };
				for (; mappedCount < buffers.size(); ++mappedCount) {
					failure = globals::d3d::context->Map(buffers[mappedCount], 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &maps[mappedCount]);
					if (FAILED(failure)) {
						Unmap();
						return false;
					}
				}
				return true;
			}
			void Unmap()
			{
				for (std::uint32_t b = 0; b < mappedCount; ++b)
					globals::d3d::context->Unmap(buffers[b], 0);
				mappedCount = 0;
			}
			~Mapped() { Unmap(); }
		};

		/** @brief Checks the readback against its shape and logs the verdict. */
		void CheckReadback(const DrawsState::SetClassReadback& a_readback, const Mapped& a_mapped)
		{
			const auto* sequences = static_cast<const DrawSequence*>(a_mapped.maps[0].pData);
			const auto* count = static_cast<const std::uint32_t*>(a_mapped.maps[1].pData);
			const auto* classCounts = static_cast<const std::uint32_t*>(a_mapped.maps[2].pData);
			const std::uint64_t sequenceSlots = BufferBytes(a_readback.sequences.get()) / sizeof(DrawSequence);
			const std::uint32_t countWords = BufferBytes(a_readback.count.get()) / sizeof(std::uint32_t);
			const std::uint32_t classCountWords = BufferBytes(a_readback.classCounts.get()) / sizeof(std::uint32_t);
			const auto& plan = *a_readback.plan;
			ParityCounter parity;
			std::uint64_t draws = 0, decalDraws = 0, otherDraws = 0;
			// BuildDraws counts dropped draws here. There must be none, since a dropped draw is an object not drawn.
			const std::uint32_t unplanned = kCountClassUnplannedWord < countWords ? count[kCountClassUnplannedWord] : 0;
			const std::uint32_t overflow = kCountClassOverflowWord < countWords ? count[kCountClassOverflowWord] : 0;
			parity.Check(unplanned == 0, [&] { return fmt::format("{} colour draws had no bucket (kCountClassUnplannedWord)", unplanned); });
			parity.Check(overflow == 0, [&] { return fmt::format("{} colour draws were past their bucket's capacity (kCountClassOverflowWord)", overflow); });
			// Plain buckets. Each count must be within capacity, each drawn sequence must carry a set index its object's inputs have,
			// and its first instance must be its slot, since the plain draw finds it by instance.
			const auto checkBuckets = [&](const char* a_kind, std::span<const SetClassPlan::PlainBucket> a_buckets, auto&& a_countWord, std::uint32_t a_halves,
										  std::uint64_t& a_draws) {
				for (std::size_t b = 0; b < a_buckets.size(); ++b) {
					const auto& bucket = a_buckets[b];
					const std::uint32_t countWord = a_countWord(b);
					const std::uint32_t drawn = countWord < classCountWords ? classCounts[countWord] : 0;
					parity.Check(countWord < classCountWords && drawn <= bucket.capacity, [&] {
						return fmt::format("{} bucket {} (set {}): count {} over its capacity {}", a_kind, b, bucket.set, drawn, bucket.capacity);
					});
					const bool fits = std::uint64_t(bucket.first) + std::uint64_t(a_halves) * bucket.capacity <= sequenceSlots;
					parity.Check(fits, [&] {
						return fmt::format("{} bucket {} (set {}) [{}, +{} * {}) past the sequences' {} slots", a_kind, b, bucket.set, bucket.first, a_halves, bucket.capacity, sequenceSlots);
					});
					if (!fits)
						continue;
					const DrawSequence* drawnSequences = sequences + bucket.first + (a_halves - 1) * bucket.capacity;
					for (std::uint32_t k = 0; k < std::min(drawn, bucket.capacity); ++k) {
						if (drawnSequences[k].indexCount == 0)
							continue;
						++a_draws;
						++draws;
						const std::uint32_t object = drawnSequences[k].objectIndex & kObjectIndexMask;
						const auto found = a_readback.setsOf.find(object);
						const bool routed = found != a_readback.setsOf.end() && std::ranges::find(found->second, bucket.set) != found->second.end();
						parity.Check(routed, [&] { return fmt::format("{} bucket {} (set {}) slot {}: object {} has no input of that set index", a_kind, b, bucket.set, k, object); });
						parity.Check(drawnSequences[k].firstInstance == k, [&] {
							return fmt::format("{} bucket {} (set {}) slot {}: first instance {}", a_kind, b, bucket.set, k, drawnSequences[k].firstInstance);
						});
					}
				}
			};
			checkBuckets("main", plan.main, [&](std::size_t a_b) { return plan.MainCountWord(a_b); }, 1, otherDraws);
			checkBuckets("terrain", plan.terrain, [&](std::size_t a_b) { return plan.TerrainCountWord(a_b); }, 1, otherDraws);
			checkBuckets("decal", plan.decals, [&](std::size_t a_b) { return plan.DecalCountWord(a_b); }, 2, decalDraws);
			const auto line = fmt::format(
				"[DCLF] plain buckets (GPU, colour epoch {}): {} buckets, {} draws checked ({} main and terrain, {} decals), "
				"{} without a bucket, {} over capacity; {} checks, {} failed",
				a_readback.armedEpoch, plan.main.size() + plan.terrain.size() + plan.decals.size(), draws, otherDraws, decalDraws, unplanned, overflow, parity.checks,
				parity.mismatches);
			if (!parity.mismatches)
				logger::info("{} <- OK", line);
			else
				logger::warn("{} <- PLAIN BUCKETS; first: {}", line, parity.first);
		}
	}

	void CheckSetClassParity(const MainEpochDone& a_epoch)
	{
		auto& state = DrawsState::Get();
		auto& readback = state.setClass;
		if (a_epoch.depthOnly)
			return;
		if (readback) {
			if (readback->framesLeft && --readback->framesLeft)
				return;
			Mapped mapped;
			if (!mapped.Map(*readback)) {
				// Still in flight, so retry on the next colour epoch for a while. Never wait.
				if (mapped.failure != DXGI_ERROR_WAS_STILL_DRAWING || ++readback->tries >= kReadTries) {
					logger::warn("[DCLF] plain buckets (GPU, colour epoch {}): the readback could not be mapped ({:#x}, {} tries); not checked", readback->armedEpoch,
						static_cast<std::uint32_t>(mapped.failure), readback->tries);
					readback.reset();
				}
				return;
			}
			CheckReadback(*readback, mapped);
			mapped.Unmap();
			readback.reset();
			return;
		}
		if ((state.setClassEpochs++ % Reports::kInterval) != Reports::kInterval / 2)
			return;
		const auto& resources = a_epoch.resources;
		if (!resources || !resources->count || !resources->classCounts)
			return;
		// The adopted revision's shape, which holds its buckets.
		const auto& active = DrawsView::Get().revisions.active;
		const auto epoch = Draws::EpochOfShape(Draws::ShapeKind::Main, static_cast<std::uint32_t>(kColourShape));
		const auto shape = active ? active->Get<PassFrame>(DrawsView::Impl::SceneRevisions::kShapeSlot + epoch) : nullptr;
		if (!shape || !shape->classPlan)
			return;
		// The versions the adopted set names, which need not be the buffers' current ones.
		const auto& adopted = DrawsView::Get().Adopted();
		auto namedSequences = adopted.Find(*resources->sequences);
		auto* const sequencesView = state.setClassSequences.Of(namedSequences ? std::move(namedSequences) : resources->sequences->Current());
		auto* const classCountsView = state.setClassCounts.Of(adopted.Find(*resources->classCounts));
		if (!sequencesView || !classCountsView)
			return;
		DrawsState::SetClassReadback armed;
		armed.plan = shape->classPlan;
		// Each object's set indices, from the payload's inputs. The checked buckets hold no refraction or deferred range draws.
		const Draws::MainPayload& payload = a_epoch.payload;
		auto note = [&](const Draws::DrawInput& a_input) {
			if (a_input.view.mask & (Draws::kViewRefraction | Draws::kViewWater))
				return;
			auto& sets = armed.setsOf[a_input.objectIndex];
			if (std::ranges::find(sets, a_input.pipelineIndex) == sets.end())
				sets.push_back(a_input.pipelineIndex);
		};
		for (std::size_t i = 0; i < payload.resident.Count(); ++i)
			note(*payload.resident.At(i));
		for (const auto& input : payload.body->inputList)
			note(input);
		armed.sequences = Staging(sequencesView);
		armed.count = Staging(WrappedVersion::WrapWords(*resources->count).get());
		armed.classCounts = Staging(classCountsView);
		armed.armedEpoch = state.setClassEpochs - 1;
		armed.framesLeft = kReadDelay;
		if (armed.sequences && armed.count && armed.classCounts)
			readback = std::move(armed);
	}
}
