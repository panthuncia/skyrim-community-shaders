// Plain bucket parity. The colour epoch's bucket sequences and count words are copied to the host after its draws, and every
// kInterval-th epoch's copy is checked. Each drawn sequence must be in the bucket of a set index its object's inputs have.
// A draw in another bucket would get that bucket's pipeline.

#include "DrawsState.h"
#include "DrawsView.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Observers.h"
#include "SceneRenderer/Observe/DrawEvents.h"
#include "SceneRenderer/Render/Epochs/GraphConditions.h"

#include <OpenRenderGraph/Host/HostAccess.h>

namespace DCLF::Diagnostics
{
	namespace
	{
		/** @brief The sequences, the count words and the buckets' counts, in this order. */
		ColourCopies& PlainBucketCopies()
		{
			// Never destroyed: graphs and recordings hold its readbacks.
			static auto* copies = new ColourCopies("cs.dclf.plain-bucket-copy", [](const Draws::Resources& a_resources) {
				return std::vector<ColourCopies::Source>{ { a_resources.sequences, nullptr }, { nullptr, a_resources.count }, { a_resources.plainCounts, nullptr } };
			});
			return *copies;
		}

		/** @brief Checks the readback against its shape and logs the verdict. */
		void CheckReadback(const DrawsState::PlainBucketReadback& a_readback, std::span<const std::span<const std::uint32_t>> a_words)
		{
			const auto* sequences = reinterpret_cast<const DrawSequence*>(a_words[0].data());
			const auto count = a_words[1], plainCounts = a_words[2];
			const std::uint64_t sequenceSlots = a_words[0].size_bytes() / sizeof(DrawSequence);
			const std::size_t countWords = count.size(), plainCountWords = plainCounts.size();
			const auto& plan = *a_readback.plan;
			ParityCounter parity;
			std::uint64_t draws = 0, decalDraws = 0, otherDraws = 0;
			// BuildDraws counts dropped draws here. There must be none, since a dropped draw is an object not drawn.
			const std::uint32_t unplanned = kCountUnplannedWord < countWords ? count[kCountUnplannedWord] : 0;
			const std::uint32_t overflow = kCountBucketOverflowWord < countWords ? count[kCountBucketOverflowWord] : 0;
			parity.Check(unplanned == 0, [&] { return fmt::format("{} colour draws had no bucket (kCountUnplannedWord)", unplanned); });
			parity.Check(overflow == 0, [&] { return fmt::format("{} colour draws were past their bucket's capacity (kCountBucketOverflowWord)", overflow); });
			// Plain buckets. Each count must be within capacity, each drawn sequence must carry a set index its object's inputs have,
			// and its first instance must be its slot, since the plain draw finds it by instance.
			const auto checkBuckets = [&](const char* a_kind, std::span<const PlainBucketPlan::PlainBucket> a_buckets, auto&& a_countWord, std::uint32_t a_halves,
										  std::uint64_t& a_draws) {
				for (std::size_t b = 0; b < a_buckets.size(); ++b) {
					const auto& bucket = a_buckets[b];
					const std::uint32_t countWord = a_countWord(b);
					const std::uint32_t drawn = countWord < plainCountWords ? plainCounts[countWord] : 0;
					parity.Check(countWord < plainCountWords && drawn <= bucket.capacity, [&] {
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
			if (!parity.mismatches && !draws)
				logger::info("{} <- NOTHING JUDGED: no draw was in a bucket", line);
			else if (!parity.mismatches)
				logger::info("{} <- OK", line);
			else
				logger::warn("{} <- PLAIN BUCKETS; first: {}", line, parity.first);
		}
	}

	void GrowPlainBucketCopies(const MainVersionsSealed& a_sealed) { PlainBucketCopies().Grow(a_sealed.resources, a_sealed.sealed); }

	void AppendPlainBucketPass(const MainGraphPasses& a_passes) { PlainBucketCopies().AppendPass(a_passes.resources, a_passes.epoch, a_passes.out); }

	void ReadPlainBucketCopies(const CullLatchWritten& a_written)
	{
		auto* host = RenderGraphRuntime::Get().Host();
		if (a_written.depthOnly || !host)
			return;
		auto& state = DrawsState::Get();
		const auto run = org::host::CurrentRun(*host);
		if (auto& readback = state.plainBuckets; readback && readback->ticket.lease == run.lease) {
			if (!ColourCopies::Read(readback->ticket, [&](std::span<const std::span<const std::uint32_t>> a_words) { CheckReadback(*readback, a_words); }))
				logger::warn("[DCLF] plain buckets (GPU, colour epoch {}): its copy holds another epoch's words; not checked", readback->armedEpoch);
			readback.reset();
		}
		state.plainBucketTicket = PlainBucketCopies().TicketOf(run, a_written);
	}

	void CheckPlainBucketParity(const MainEpochDone& a_epoch)
	{
		auto& state = DrawsState::Get();
		if (a_epoch.depthOnly)
			return;
		auto ticket = std::exchange(state.plainBucketTicket, std::nullopt);
		if (state.plainBuckets)
			return;
		if ((state.plainBucketEpochs++ % Reports::kInterval) != Reports::kInterval / 2)
			return;
		const std::uint32_t armedEpoch = state.plainBucketEpochs - 1;
		if (!ticket) {
			logger::info("[DCLF] plain buckets (GPU, colour epoch {}): not checked, {}", armedEpoch,
				Draws::AttachedGraphConditions().cpuPipeline ? "the CPU draws the view" : "the epoch made no copy");
			return;
		}
		// The adopted revision's shape, which holds its buckets.
		const auto& active = DrawsView::Get().revisions.active;
		const auto epoch = Draws::EpochOfShape(Draws::ShapeKind::Main, static_cast<std::uint32_t>(kColourShape));
		const auto shape = active ? active->Get<PassFrame>(DrawsView::Impl::SceneRevisions::kShapeSlot + epoch) : nullptr;
		if (!shape || !shape->plainPlan)
			return;
		auto& armed = state.plainBuckets.emplace();
		armed.ticket = std::move(*ticket);
		armed.plan = shape->plainPlan;
		armed.armedEpoch = armedEpoch;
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
	}
}
