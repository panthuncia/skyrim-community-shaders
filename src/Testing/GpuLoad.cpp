// volk must precede every Vulkan header in this translation unit.
#include <rhi_interop_vulkan.h>

#include "Testing/GpuLoad.h"

#include "Testing/Testing.h"

#include "Buffer.h"
#include "RenderGraph/ComputeProgram.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/Frame/Declare.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/GraphResources.h"
#include "RenderGraph/Native/NativeDeviceInternal.h"
#include "RenderGraph/ProgramService.h"
#include "RenderGraph/RunGate.h"
#include "RenderGraph/ShaderBindings.h"
#include "Utils/Switches.h"

#include <Render/LatchBlock.h>
#include <Render/PassBuilders.h>
#include <rhi_helpers.h>

#include <charconv>

namespace Testing::GpuLoad
{
	namespace
	{
		constexpr const char* kName = "GPU load";
		// Also named at the PostComposite step in RenderGraph/Frame/RecipeTable.h.
		constexpr const char* kClientId = "cs.test.gpu-load";
		constexpr double kMostMs = 30.0;
		// Many short dispatches rather than a long one: each stays far under what an operating system or a driver takes for a hang.
		constexpr std::uint32_t kDispatches = 120;
		constexpr std::uint32_t kGroups = 512;
		constexpr std::uint32_t kStartIterations = 32;
		constexpr std::uint32_t kMostIterations = 1u << 16;
		// The load is left alone while it is this close, so that it does not change from frame to frame.
		constexpr double kClose = 0.03;
		constexpr std::uint32_t kSamples = 32;

		// GpuLoadCS.hlsl's push block.
		struct LoadBlock
		{
			ShaderBindings::Handle results;
			ShaderBindings::Latch values;
		};

		// LoadValues in GpuLoadCS.hlsl.
		struct LoadValues
		{
			std::uint32_t iterations = 0;
		};

		// Render thread, except the timer's objects, which a recording reads.
		struct State
		{
			RenderGraph::Programs::Fixed<ComputeProgram> program;
			std::unique_ptr<GraphResources::StructuredBuffer> results;
			std::shared_ptr<org::LatchBlock> latch;
			RenderGraph::Frame::DeclaredClient client;
			rhi::QueryPoolPtr pool;
			rhi::ResourcePtr readback;
			std::uint32_t stride = 8;
			double msPerTick = 0.0;

			double targetMs = 0.0;
			std::uint32_t iterations = kStartIterations;
			std::uint32_t settle = 0;  // runs that still carry the iterations of before
			std::uint64_t lastBegin = 0;
			std::vector<double> samples;
		};
		// Never destroyed: the device is gone before static objects are.
		State& g = *new State;

		/** @brief The last finished run's time. A run that finishes during the read gives one wrong sample, which the median leaves out. */
		std::optional<double> NewSample()
		{
			void* mapped = nullptr;
			g.readback->Map(&mapped, 0, std::uint64_t(g.stride) * 2);
			if (!mapped)
				return std::nullopt;
			std::uint64_t begin = 0, end = 0;
			std::memcpy(&begin, mapped, sizeof(begin));
			std::memcpy(&end, static_cast<const std::byte*>(mapped) + g.stride, sizeof(end));
			g.readback->Unmap(0, 0);
			if (!begin || end <= begin || begin == std::exchange(g.lastBegin, begin))
				return std::nullopt;
			return static_cast<double>(end - begin) * g.msPerTick;
		}

		void Calibrate()
		{
			const auto sample = NewSample();
			if (!sample || g.targetMs <= 0.0)
				return;
			if (g.settle) {
				--g.settle;
				return;
			}
			g.samples.push_back(*sample);
			if (g.samples.size() < kSamples)
				return;
			const auto middle = g.samples.begin() + g.samples.size() / 2;
			std::nth_element(g.samples.begin(), middle, g.samples.end());
			const double ms = *middle;
			g.samples.clear();
			if (std::fabs(ms - g.targetMs) <= kClose * g.targetMs)
				return;
			// At most four times longer a step: the first runs are so short that the fixed cost of a dispatch counts.
			const double scale = std::clamp(g.targetMs / ms, 0.05, 4.0);
			const auto next = static_cast<std::uint32_t>(std::clamp(static_cast<double>(g.iterations) * scale, 1.0, static_cast<double>(kMostIterations)));
			logger::info("[TEST] GPU load: {:.2f} ms with {} iterations, asked for {:.2f} ms: {} iterations", ms, g.iterations, g.targetMs, next);
			if (std::exchange(g.iterations, next) != next)
				g.settle = 8;
		}

		struct LoadBindings
		{
			org::DeclaredViewToken results;
		};

		struct LoadFrame
		{
			std::shared_ptr<const ComputeProgram> program;
			bool operator==(const LoadFrame&) const = default;
		};

		class LoadPass final : public org::TypedRenderGraphPass<LoadPass, LoadFrame, LoadBindings>
		{
		public:
			explicit LoadPass(std::shared_ptr<const ComputeProgram> a_program) :
				program(std::move(a_program)) {}

			LoadBindings Declare(org::PassBuilder& a_builder)
			{
				a_builder.PreferQueue(org::QueueKind::Graphics);
				return { a_builder.UnorderedAccess(g.results->Graph(), org::UavView{}).View() };
			}

			void Revision(std::vector<std::uint64_t>& a_out) const { a_out.push_back(reinterpret_cast<std::uintptr_t>(program.get())); }

			LoadFrame Prepare(const LoadBindings&, const org::PassPrepareContext&) const { return { program }; }

			static void Record(const LoadBindings& a_bindings, const LoadFrame& a_frame, org::PassRecordContext& a_recording)
			{
				auto& commands = a_recording.Commands();
				commands.ResetQueries(g.pool->GetHandle(), 0, 2);
				commands.WriteTimestamp(g.pool->GetHandle(), 0, rhi::Stage::Bottom);
				const LoadBlock block{ .results = a_recording.Index(a_bindings.results), .values = ShaderBindings::LatchOf(*g.latch, a_recording.Run(), 0) };
				for (std::uint32_t i = 0; i < kDispatches; ++i) {
					// One after the other, so that the sum of their times is the load.
					if (i)
						a_recording.UavBarrier();
					a_frame.program->Dispatch(a_recording, ShaderBindings::Data(block), kGroups, 1, 1);
				}
				commands.WriteTimestamp(g.pool->GetHandle(), 1, rhi::Stage::Bottom);
				commands.ResolveQueryData(g.pool->GetHandle(), 0, 2, g.readback->GetHandle(), 0);
			}

		private:
			std::shared_ptr<const ComputeProgram> program;
		};

		bool MakeClient(FrameAnchors::ClientDesc& a_client)
		{
			a_client.id = kClientId;
			a_client.passes.push_back({ .name = std::string(kClientId) + ".burn",
				.anchor = FrameAnchors::Anchor::PostComposite,
				.kind = FrameAnchors::PassKind::Compute,
				.make = []() -> std::shared_ptr<org::RenderPass> { return std::make_shared<LoadPass>(g.program.Get()); } });
			a_client.registerResources = [](org::RenderGraph& a_graph) { g.results->Register(a_graph); };
			a_client.commit = [](const FrameAnchors::Point&) {
				Calibrate();
				g.latch->WriteValue(RenderGraph::RunGate::Current(), 0, LoadValues{ g.targetMs > 0.0 ? g.iterations : 0u });
			};
			return true;
		}

		void MakeTimer()
		{
			auto device = RenderGraph::Engine::Native::g_device->Rhi();
			rhi::QueryPoolDesc desc{};
			desc.type = rhi::QueryType::Timestamp;
			desc.count = 2;
			const auto ticks = device.GetTimestampCalibration(rhi::QueueKind::Graphics).ticksPerSecond;
			if (!ticks || device.CreateQueryPool(desc, g.pool) != rhi::Result::Ok || !g.pool)
				RenderGraph::Fatal(kName, "its timestamp queries could not be made");
			g.stride = (std::max)(g.pool->GetQueryResultInfo().elementSize, 8u);
			g.msPerTick = 1000.0 / static_cast<double>(ticks);
			const auto buffer = rhi::helpers::ResourceDesc::Buffer(rhi::ContentLifetime::Transient, std::uint64_t(g.stride) * 2, rhi::HeapType::Readback, {}, "GpuLoad::Timestamps");
			if (device.CreateCommittedResource(buffer, g.readback) != rhi::Result::Ok || !g.readback)
				RenderGraph::Fatal(kName, "its readback buffer could not be made");
			g.pool->SetName("GpuLoad::Timer");
		}

		bool SetTarget(const std::string& a_text, std::string& a_error)
		{
			double ms = 0.0;
			const auto [end, ec] = std::from_chars(a_text.data(), a_text.data() + a_text.size(), ms);
			if (ec != std::errc{} || end != a_text.data() + a_text.size() || !(ms >= 0.0))
				return Refuse(a_error, "gpuload.ms takes milliseconds");
			g.targetMs = (std::min)(ms, kMostMs);
			g.samples.clear();
			g.settle = 8;
			logger::info("[TEST] GPU load: {:.2f} ms a frame", g.targetMs);
			return true;
		}
	}

	void Setup()
	{
		if (!::Switches::IsSet("CS_GPU_LOAD_MS") || !RenderGraph::Engine::Native::g_device)
			return;
		std::string error;
		if (!SetTarget(::Switches::Value("CS_GPU_LOAD_MS"), error))
			RenderGraph::Fatal(kName, error);
		MakeTimer();
		g.program = RenderGraph::Programs::Queue(kName, ComputeProgram::Desc{ .source = "Testing/GpuLoadCS.hlsl", .constantWords = ShaderBindings::Words<LoadBlock>() });
		g.results = std::make_unique<GraphResources::StructuredBuffer>(StructuredBufferDesc<std::uint32_t>(64), 64, "GpuLoad::Results",
			GraphResources::Options{ .lifetime = GraphResources::Lifetime::Persistent });
		if (!*g.results)
			RenderGraph::Fatal(kName, "its buffer could not be made");
		g.latch = RenderGraph::MakeLatch("cs.test.gpu-load.latch", sizeof(LoadValues));
		g.client = RenderGraph::Frame::DeclareClient<bool>(
			kClientId, {}, [](const RenderGraph::Frame::Inputs&) -> std::optional<bool> { return true; }, [](const bool&, FrameAnchors::ClientDesc& a_client) { return MakeClient(a_client); });
		RegisterFeatureCommand("gpuload", "ms", &SetTarget);
	}
}
