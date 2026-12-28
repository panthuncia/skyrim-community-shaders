// The colour epoch's host copies: the readbacks by size, the pass that fills them and the reads.

#include "ColourCopies.h"
#include "DrawsView.h"
#include "RenderGraph/Fatal.h"
#include "SceneRenderer/Observe/DrawEvents.h"
#include "SceneRenderer/Render/Epochs/GraphConditions.h"
#include "SceneRenderer/Render/Revision/Shapes.h"

#include <OpenRenderGraph/Host/HostAccess.h>
#include <Render/PassBuilders.h>
#include <RenderPasses/Base/TypedRenderGraphPass.h>

namespace DCLF::Diagnostics
{
	struct ColourCopies::Set
	{
		std::vector<std::uint64_t> sizes;    // bytes, by source
		std::vector<std::uint64_t> offsets;  // in a region, by source
		// A region per colour run. It starts with the run's stamp.
		std::shared_ptr<org::RunReadback> readback;
	};

	namespace
	{
		// The alignment of a region and of each part in it, so a region's rows can be read in place.
		constexpr std::uint64_t kColourCopyAlign = 16;
		constexpr std::uint64_t AlignColourCopy(std::uint64_t a_bytes) { return (a_bytes + kColourCopyAlign - 1) / kColourCopyAlign * kColourCopyAlign; }

		struct ColourCopyBindings
		{
			std::vector<org::ResourceBindingToken> sources;
		};

		struct ColourCopyPrepared
		{
			std::shared_ptr<const ColourCopies::Set> set;  // null copies nothing
			std::shared_ptr<const org::LatchBlock> latch;
			bool operator==(const ColourCopyPrepared&) const = default;
		};

		class ColourCopiesPass final : public org::TypedRenderGraphPass<ColourCopiesPass, ColourCopyPrepared, ColourCopyBindings>
		{
		public:
			ColourCopiesPass(const ColourCopies& a_copies, std::vector<ColourCopies::Source> a_sources, std::shared_ptr<Draws::Resources> a_resources) :
				copies(a_copies), sources(std::move(a_sources)), resources(std::move(a_resources)) {}

			ColourCopyBindings Declare(org::PassBuilder& a_builder)
			{
				// The graphics queue, after the draws. On the copy queue it would add a wait between queues.
				a_builder.PreferQueue(org::QueueKind::Graphics);
				ColourCopyBindings bindings;
				for (const auto& source : sources)
					bindings.sources.push_back(source.versioned ? a_builder.CopySource(*source.versioned) : a_builder.CopySource(source.fixed));
				return bindings;
			}

			// Empty: the recording depends only on its bindings, the run and the prepared set.
			void Revision(std::vector<std::uint64_t>&) const {}

			ColourCopyPrepared Prepare(const ColourCopyBindings&, const org::PassPrepareContext& a_preparation) const
			{
				const auto* versions = a_preparation.preparationData ? a_preparation.preparationData->Get<Draws::NamedVersions>() : nullptr;
				const auto frame = Draws::CurrentFrame(a_preparation, RenderGraphRuntime::Segment::MainOpaque);
				if (!versions || !frame || !frame->latch)
					return {};
				return { copies.SetFor(*resources, *versions), frame->latch };
			}

			static void Record(const ColourCopyBindings& a_bindings, const ColourCopyPrepared& a_prepared, org::PassRecordContext& a_recording)
			{
				if (!a_prepared.set)
					return;
				const auto& set = *a_prepared.set;
				const auto run = a_recording.Run();
				const std::uint32_t region = set.readback->RegionOf(run);
				if (region == org::RunReadback::kNoRegion)
					return;
				const auto latch = a_prepared.latch->At(run);
				if (!latch.buffer)
					return;
				auto& commands = a_recording.Commands();
				// The colour shape's culling latch is at its region's start.
				set.readback->RecordCopy(commands, region, 0, latch.buffer->GetAPIResource().GetHandle(), latch.offset + offsetof(Draws::BuildDrawsLatch, visibilityStamp),
					sizeof(std::uint32_t));
				for (std::size_t s = 0; s < set.sizes.size(); ++s)
					set.readback->RecordCopy(commands, region, set.offsets[s], a_recording.Resolve(a_bindings.sources[s]).GetHandle(), 0, set.sizes[s]);
			}

		private:
			const ColourCopies& copies;  // never destroyed
			std::vector<ColourCopies::Source> sources;
			std::shared_ptr<Draws::Resources> resources;
		};
	}

	std::vector<std::uint64_t> ColourCopies::SizesOf(const Draws::Resources& a_resources, const Draws::NamedVersions& a_versions) const
	{
		std::vector<std::uint64_t> sizes;
		for (const auto& source : sources(a_resources)) {
			const auto version = source.versioned ? a_versions.Find(*source.versioned) : nullptr;
			const auto* buffer = source.versioned ? (version ? version->buffer.get() : nullptr) : source.fixed.get();
			if (!buffer)
				return {};
			sizes.push_back(buffer->GetSize());
		}
		return sizes;
	}

	std::shared_ptr<const ColourCopies::Set> ColourCopies::Find(const std::vector<std::uint64_t>& a_sizes) const
	{
		if (a_sizes.empty())
			return nullptr;
		for (const auto* node = sets.load(std::memory_order_acquire); node; node = node->next)
			if (node->set->sizes == a_sizes)
				return node->set;
		return nullptr;
	}

	std::shared_ptr<const ColourCopies::Set> ColourCopies::SetFor(const Draws::Resources& a_resources, const Draws::NamedVersions& a_versions) const
	{
		return Find(SizesOf(a_resources, a_versions));
	}

	void ColourCopies::Grow(const Draws::Resources& a_resources, const Draws::NamedVersions& a_sealed)
	{
		auto sizes = SizesOf(a_resources, a_sealed);
		auto* host = RenderGraphRuntime::Get().Host();
		if (sizes.empty() || !host || Find(sizes))
			return;
		auto set = std::make_shared<Set>();
		std::uint64_t bytes = kColourCopyAlign;  // the stamp
		for (const auto size : sizes) {
			set->offsets.push_back(bytes);
			bytes += AlignColourCopy(size);
		}
		set->sizes = std::move(sizes);
		// The colour epoch is submitted from published copies, one per frame in flight, and each keeps its region.
		set->readback = org::RunReadback::CreateRegions(name, static_cast<std::uint32_t>(bytes), std::max(org::host::FramesInFlight(*host), 1u),
			::RenderGraph::FatalHandler("Drawcall Limit Fix"));
		if (!set->readback)
			return;
		sets.store(new Node{ std::move(set), sets.load(std::memory_order_relaxed) }, std::memory_order_release);
	}

	void ColourCopies::AppendPass(const std::shared_ptr<Draws::Resources>& a_resources, std::uint32_t a_epoch, std::vector<org::ExternalPassDesc>& a_out) const
	{
		auto copied = sources(*a_resources);
		if (!std::ranges::all_of(copied, [](const Source& a_source) { return a_source.versioned || a_source.fixed; }))
			return;
		auto pass = std::make_shared<ColourCopiesPass>(*this, std::move(copied), a_resources);
		a_out.push_back(org::ExternalPassDesc::Copy(name, std::move(pass)).PreferQueue(org::QueueKind::Graphics).Epoch(a_epoch));
	}

	std::optional<ColourCopies::Ticket> ColourCopies::TicketOf(const org::RunRef& a_run, const CullLatchWritten& a_written) const
	{
		// The CPU-driven graph has no such pass: nothing on the GPU culls or builds draws there.
		const auto& impl = DrawsView::Get();
		if (Draws::AttachedGraphConditions().cpuPipeline || !impl.resources)
			return std::nullopt;
		auto set = SetFor(*impl.resources, impl.Adopted());
		const std::uint32_t region = set ? set->readback->RegionOf(a_run) : org::RunReadback::kNoRegion;
		if (region == org::RunReadback::kNoRegion)
			return std::nullopt;
		return Ticket{ std::move(set), a_run.lease, region, a_written.latch.visibilityStamp };
	}

	bool ColourCopies::Read(const Ticket& a_ticket, const std::function<void(std::span<const std::span<const std::uint32_t>>)>& a_read)
	{
		const auto& set = *a_ticket.set;
		bool held = false;
		set.readback->ReadRegion(a_ticket.region, [&](const std::byte* a_bytes) {
			// Another stamp means the run did not make this copy.
			std::uint32_t stamp = 0;
			std::memcpy(&stamp, a_bytes, sizeof(stamp));
			held = stamp == a_ticket.stamp;
			if (!held)
				return;
			std::vector<std::span<const std::uint32_t>> parts;
			for (std::size_t s = 0; s < set.sizes.size(); ++s)
				parts.emplace_back(reinterpret_cast<const std::uint32_t*>(a_bytes + set.offsets[s]), set.sizes[s] / sizeof(std::uint32_t));
			a_read(parts);
		});
		return held;
	}
}
