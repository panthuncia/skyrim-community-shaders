// volk must precede every Vulkan header in this translation unit.
#include <rhi_interop_vulkan.h>

#include "RenderGraph/SharedConstants.h"
#include "Snapshot/FrameCamera.h"

#include "Globals.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/Frame/RecipeTable.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "State.h"

#include <OpenRenderGraph/Host/HostAccess.h>
#include <OpenRenderGraph/Host/HostOptions.h>
#include <Render/LatchBlock.h>
#include <Render/PassBuilders.h>
#include <RenderPasses/Base/TypedRenderGraphPass.h>
#include <Resources/Buffers/Buffer.h>

#include <array>
#include <atomic>
#include <cstring>
#include <span>
#include <vector>

namespace SharedConstants
{
	namespace
	{
		enum Block : std::uint32_t
		{
			kFrameBuffer,
			kSharedData,
			kFeatureData,
			kPermutation,
			kBlocks
		};

		constexpr std::array<const char*, kBlocks> kNames{ "cs.shared.frame-buffer", "cs.shared.shared-data", "cs.shared.feature-data",
			"cs.shared.permutation" };

		constexpr std::uint32_t Align256(std::uint32_t a_bytes) { return (a_bytes + 255u) & ~255u; }

		// One upload point per step of a declared segment, each with its own latch block. A step past the last would read another's values.
		constexpr auto kUploadPoints = static_cast<std::uint32_t>(RenderGraph::Frame::Recipes::Table::kMaxSteps);

		using PointBuffers = std::array<std::shared_ptr<org::Buffer>, kBlocks>;

		struct Buffers
		{
			// Per segment, one set per step.
			std::array<std::vector<PointBuffers>, RenderGraph::Frame::kSegments> points;
			std::array<std::uint32_t, kBlocks> bytes{};
			std::array<std::uint32_t, kBlocks> offsets{};  // offset in a latch region
			// One latch block per upload point. A run's region is allocated only on request, so unused points cost nothing.
			std::array<std::shared_ptr<org::LatchBlock>, kUploadPoints> latches;
		};

		struct Store
		{
			std::shared_ptr<const Buffers> buffers;
		};

		Store& Shared()
		{
			static Store s_state;
			return s_state;
		}

		/**
		* @brief The FrameBuffer a segment's clients read: always the drawn frame's own camera, never the engine's block, which holds
		* whatever view the engine set last and nothing of a frame CS drives. A pass that draws from another camera (a reflection face, a
		* menu scene) takes that camera from its own constants.
		*/
		const globals::FrameBuffer& FrameOf(RenderGraph::Frame::SegmentId a_segment)
		{
			using RenderGraph::Frame::SegmentId;
			switch (a_segment) {
			case SegmentId::PreDepth:
			case SegmentId::PreMain:
			case SegmentId::Deferred:
				return Snapshot::FrameCamera::Main().data;
			case SegmentId::Sun:  // the engine sets the main camera unjittered for the sun's query, and for the post chain
			case SegmentId::Ui:
				return Snapshot::FrameCamera::Post().data;
			case SegmentId::Count:
				break;
			}
			return Snapshot::FrameCamera::Main().data;
		}

		/** @brief The bytes D3D11 reads from each block now. Empty where CS has not uploaded one yet. */
		std::array<std::span<const std::byte>, kBlocks> Sources(RenderGraph::Frame::SegmentId a_segment)
		{
			std::array<std::span<const std::byte>, kBlocks> sources{};
			const auto& frame = FrameOf(a_segment);
			sources[kFrameBuffer] = std::as_bytes(std::span(&frame, 1));
			if (auto* state = globals::state) {
				sources[kSharedData] = std::as_bytes(std::span(&state->lastSharedData, 1));
				sources[kFeatureData] = state->lastFeatureData;
				// CS's state as it is now: no engine state flush refreshes the uploaded block in a frame CS drives.
				sources[kPermutation] = std::as_bytes(std::span(&state->permutationData, 1));
			}
			return sources;
		}

		struct UploadBindings
		{
			std::vector<std::pair<std::uint32_t, std::array<org::ResourceBindingToken, kBlocks>>> targets;  // by upload point
		};

		struct UploadFrame
		{
			std::shared_ptr<const Buffers> buffers;
		};

		class UploadPass final : public org::TypedRenderGraphPass<UploadPass, UploadFrame, UploadBindings>
		{
		public:
			UploadPass(std::shared_ptr<const Buffers> a_buffers, std::uint32_t a_segment, std::uint64_t a_points) :
				buffers(std::move(a_buffers)), segment(a_segment), points(a_points) {}

			UploadBindings Declare(org::PassBuilder& a_builder)
			{
				a_builder.PreferQueue(org::QueueKind::Graphics);
				UploadBindings bindings{};
				for (std::uint32_t point = 0; point < kUploadPoints; ++point) {
					if (!(points >> point & 1u))
						continue;
					auto& targets = bindings.targets.emplace_back(point, std::array<org::ResourceBindingToken, kBlocks>{}).second;
					for (std::uint32_t i = 0; i < kBlocks; ++i)
						targets[i] = a_builder.CopyDestination(buffers->points[segment].at(point)[i]);
				}
				return bindings;
			}

			void Revision(std::vector<std::uint64_t>& a_out) const
			{
				a_out.push_back(reinterpret_cast<std::uintptr_t>(buffers.get()));
				a_out.push_back(points);
			}

			UploadFrame Prepare(const UploadBindings&, const org::PassPrepareContext&) const { return { buffers }; }

			static void Record(const UploadBindings& a_bindings, const UploadFrame& a_frame, org::PassRecordContext& a_recording)
			{
				for (const auto& [point, targets] : a_bindings.targets) {
					const auto region = a_frame.buffers->latches[point]->At(a_recording.Run());
					const auto source = region.buffer->GetAPIResource().GetHandle();
					for (std::uint32_t i = 0; i < kBlocks; ++i)
						a_recording.Commands().CopyBufferRegion(a_recording.Resolve(targets[i]).GetHandle(), 0, source,
							region.offset + a_frame.buffers->offsets[i], a_frame.buffers->bytes[i]);
				}
			}

		private:
			std::shared_ptr<const Buffers> buffers;
			std::uint32_t segment = 0;
			std::uint64_t points = 0;
		};
	}

	Bindings Declare(org::PassBuilder& a_builder)
	{
		// 0 is no tag: the pass is not one of a stage's step.
		const auto tag = a_builder.HostTag();
		if (!tag)
			throw std::logic_error("shared constants declared by a pass outside a stage's steps");
		const auto& buffers = Shared().buffers->points.at((tag - 1) / kUploadPoints).at((tag - 1) % kUploadPoints);
		return {
			a_builder.ConstantBuffer(buffers[kFrameBuffer]).View(),
			a_builder.ConstantBuffer(buffers[kSharedData]).View(),
			a_builder.ConstantBuffer(buffers[kFeatureData]).View(),
			a_builder.ConstantBuffer(buffers[kPermutation]).View(),
		};
	}

	Handles Index(const org::RecordingContext& a_recording, const Bindings& a_bindings)
	{
		return { a_recording.Index(a_bindings.frameBuffer), a_recording.Index(a_bindings.sharedData), a_recording.Index(a_bindings.featureData),
			a_recording.Index(a_bindings.permutation) };
	}

	void Make()
	{
		auto& state = Shared();
		if (state.buffers)
			RenderGraph::Fatal("shared constants", "made twice");
		auto* cs = globals::state;
		if (!RenderGraphRuntime::Get().Host() || !RenderGraphRuntime::Get().IsActive())
			RenderGraph::Fatal("shared constants", "the render graph does not run at setup");
		if (!cs || !cs->featureDataBytes)
			RenderGraph::Fatal("shared constants", "FeatureData was not sized before the render graph's setup (State::SetupResources)");
		try {
			auto buffers = std::make_shared<Buffers>();
			buffers->bytes = { static_cast<std::uint32_t>(sizeof(globals::game::frameBufferCached.data)),
				static_cast<std::uint32_t>(sizeof(::State::SharedDataCB)), cs->featureDataBytes,
				static_cast<std::uint32_t>(sizeof(::State::PermutationCB)) };
			std::uint32_t regionBytes = 0;
			for (std::uint32_t i = 0; i < kBlocks; ++i) {
				buffers->offsets[i] = regionBytes;
				regionBytes += Align256(buffers->bytes[i]);
			}
			for (std::uint32_t segment = 0; segment < buffers->points.size(); ++segment)
				for (std::uint32_t point = 0; point < RenderGraph::Frame::Recipes::Table::StepCount(RenderGraph::Frame::Recipes::Table::CsStage(segment)); ++point) {
					auto& set = buffers->points[segment].emplace_back();
					for (std::uint32_t i = 0; i < kBlocks; ++i) {
						// A CBV's range is whole 256-byte rows on D3D12. The shader reads only the block.
						const std::uint32_t size = Align256(buffers->bytes[i]);
						auto buffer = org::Buffer::CreateSharedUnmaterialized(rhi::ContentLifetime::Transient, rhi::HeapType::DeviceLocal, size);
						org::BufferBase::DescriptorRequirements views{};
						views.createCBV = true;
						views.cbvDesc = { 0, size };
						buffer->SetDescriptorRequirements(views);
						buffer->SetName(fmt::format("{}.{}.{}", kNames[i], segment, point));
						buffer->Materialize();
						set[i] = std::move(buffer);
					}
				}
			for (std::uint32_t point = 0; point < kUploadPoints; ++point)
				buffers->latches[point] = std::make_shared<org::LatchBlock>(point ? fmt::format("cs.shared.latch.{}", point) : std::string("cs.shared.latch"), regionBytes);
			state.buffers = std::move(buffers);
			logger::info("[ORG] Shared constants for graph passes: FrameBuffer {} B, SharedData {} B, FeatureData {} B, Permutation {} B",
				state.buffers->bytes[kFrameBuffer], state.buffers->bytes[kSharedData], state.buffers->bytes[kFeatureData],
				state.buffers->bytes[kPermutation]);
		} catch (const std::exception& e) {
			RenderGraph::Fatal("shared constants", fmt::format("the buffers could not be made: {}", e.what()));
		}
	}

	bool Ready()
	{
		return static_cast<bool>(Shared().buffers);
	}

	std::uint64_t TagOf(RenderGraph::Frame::SegmentId a_segment, std::uint32_t a_point)
	{
		return std::uint64_t{ 1 } + static_cast<std::uint32_t>(a_segment) * kUploadPoints + a_point;
	}

	std::shared_ptr<org::RenderPass> MakeUploadPass(RenderGraph::Frame::SegmentId a_segment, std::uint64_t a_points)
	{
		return std::static_pointer_cast<org::RenderPass>(std::make_shared<UploadPass>(Shared().buffers, static_cast<std::uint32_t>(a_segment), a_points));
	}

	void Commit(RenderGraph::Frame::SegmentId a_segment, std::uint32_t a_point)
	{
		auto& state = Shared();
		const auto& buffers = *state.buffers;
		// This run's own region, which nothing else reads.
		const auto run = org::host::CurrentRun(*RenderGraphRuntime::Get().Host());
		const auto sources = Sources(a_segment);
		for (std::uint32_t i = 0; i < kBlocks; ++i) {
			// A block CS has not uploaded yet is left unwritten, so it reads zero: a stage's run starts zeroed. One that grew is cut to the buffer.
			const auto bytes = sources[i].first((std::min)(sources[i].size(), std::size_t{ buffers.bytes[i] }));
			if (!bytes.empty())
				buffers.latches[a_point]->Write(run, buffers.offsets[i], bytes);
		}
	}
}
