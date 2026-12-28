// The foliage draws' demand for pose groups, from the culling counts to the requirement of the scene's buffer set.

#include "SceneRenderer/Render/Readback/FoliageDemand.h"
#include "SceneRenderer/Gpu/PooledBackings.h"
#include "SceneRenderer/Render/Internal.h"
#include "SceneRenderer/Render/Revision/Shapes.h"
#include "Snapshot/Publication.h"

#include <RenderPasses/RunReadbackPass.h>

#include <cstddef>
#include <cstring>

namespace SceneRenderer::Draws
{
	namespace
	{
		constexpr std::uint32_t kWordBytes = sizeof(std::uint32_t);
		constexpr std::uint32_t kRegionBytes = 2 * kWordBytes;  // the count, then the stamp
	}

	FoliageDemand::FoliageDemand() :
		readback(org::RunReadback::CreateRegions("cs.dclf.foliage-demand-readback", kRegionBytes, kReadbackRanges, RenderGraph::FatalHandler("Drawcall Limit Fix")))
	{}

	std::shared_ptr<org::RenderPass> FoliageDemand::MakePass(const std::shared_ptr<FoliageDemand>& a_demand, const std::shared_ptr<org::Buffer>& a_counts)
	{
		org::RunReadbackPassDesc desc;
		desc.readback = a_demand->readback;
		desc.sources.push_back(org::ReadbackSourceOf(a_counts));
		// On the copy queue it would add a wait between queues.
		desc.queue = org::QueueKind::Graphics;
		desc.copies = [](const org::PassPrepareContext& a_preparation) {
			org::RunReadbackCopies copies;
			// The colour shape's culling latch is at its slot region's start.
			if (const auto frame = CurrentFrame(a_preparation, RenderGraphRuntime::Segment::MainOpaque); frame && frame->latch) {
				copies.latch = frame->latch;
				copies.copies.push_back({ 0, std::uint64_t(kCountFoliagePoseGroupsWord) * kWordBytes, 0, kWordBytes });
				copies.copies.push_back({ org::RunReadbackCopy::kLatch, offsetof(BuildDrawsLatch, visibilityStamp), kWordBytes, kWordBytes });
			}
			return copies;
		};
		return org::MakeRunReadbackPass(std::move(desc));
	}

	void FoliageDemand::Commit(const org::RunRef& a_run, std::uint32_t a_stamp)
	{
		const std::uint32_t region = readback->RegionOf(a_run);
		if (region >= stamps.size())
			return;
		if (stamped[region]) {
			std::array<std::uint32_t, 2> words{};
			readback->ReadRegion(region, [&](const std::byte* a_bytes) { std::memcpy(words.data(), a_bytes, sizeof(words)); });
			const auto fits = [](std::uint32_t a_groups) {
				return PooledBackings::RoomFor(std::uint64_t(a_groups) * FoliageLayout::kPoseGroupVertices * FoliageLayout::kPosedBytes);
			};
			if (words[1] == stamps[region] && demand.Note(words[0], Snapshot::LoadEpoch(), FoliageLayout::kPoseGroups, fits)) {
				groups.store(demand.groups, std::memory_order_relaxed);
				logger::info("[DCLF] posed foliage: room for {} pose groups ({:.0f} MB) asked for; the last frame wanted {}", demand.groups,
					double(demand.groups) * FoliageLayout::kPoseGroupVertices * FoliageLayout::kPosedBytes / 1048576.0, words[0]);
			}
		}
		stamps[region] = a_stamp;
		stamped[region] = true;
	}
}
