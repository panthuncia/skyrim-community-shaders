// The pre-depth stage's water effects as CS passes. The number of simulation steps and flow copies differs from frame to frame. The k-th flow copy is
// instance k of a fixed set. The simulation is a sequence in which each step reads what the one before it wrote, so its passes are a row of slots
// (DisplacementSlotTarget) that NativeStart.cpp fills in order. Unused passes stay closed in the run gate.

#include "EnginePorts/ImageSpace/StartSteps.h"
#include "EnginePorts/ImageSpace/ChainSteps.h"
#include "EnginePorts/ImageSpace/Core.h"
#include "EnginePorts/ImageSpace/Draws.h"
#include "EnginePorts/ImageSpace/MenuSteps.h"
#include "EnginePorts/ImageSpace/NativePost.h"
#include "EnginePorts/ImageSpace/NativeSteps.h"
#include "EnginePorts/ImageSpace/StepSource.h"
#include "EnginePorts/ImageSpace/Steps.h"
#include "EnginePorts/ImageSpace/WorldSteps.h"
#include "EnginePorts/Textures/GpuTextures.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/Frame/Declare.h"
#include "RenderGraph/Frame/FrameDriver.h"
#include "RenderGraph/Frame/Variables.h"
#include "RenderGraph/FrameAnchors.h"
#include "SceneRenderer/EngineAccess/Family/EngineDrawFamily.h"
#include "State.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace RenderGraph::Engine::ImageSpace
{
	namespace
	{
		constexpr std::uint16_t kFlowInstances = 32;  // a frame's flow copies; more wait for the next

		/** @brief Seconds (0x3ccccccd, set by ImageSpaceEffectWaterDisplacement's Render). */
		constexpr double kHeightmapStep = 0.025;

		/**
		* @brief Slots for a_heightmaps, the most heightmap steps of one update: these, its texture offset, one more when the pair's newest state is
		* in the first slot's texture, and room for updates no render drew. What does not fit waits for the next render.
		*/
		std::uint32_t DisplacementSlots(std::uint32_t a_heightmaps)
		{
			constexpr std::uint32_t kMost = 64;
			static_assert(2 + 3 * kMost + kFlowInstances <= kGateEntries);
			return std::min(a_heightmaps + 4, kMost);
		}

		/** @brief None while the engine has no displacement pair. */
		template <class Values>
		std::optional<StartKey> StartKeyOf(const Values& a_values)
		{
			const auto shape = ReadyShape(a_values);
			if (!shape || !IS().on || !shape->displacementSize)
				return std::nullopt;
			return StartKey{ shape->displacementSize, shape->flowCopySize, shape->flowMap, shape->effects, shape->states, DisplacementSlots(shape->heightmapSteps),
				a_values.Get(Frame::Vars::DisplaySize()) };
		}

		void BuildStartSteps(StartBuild& a_build)
		{
			auto& state = IS();
			const auto& a_key = a_build.key;
			const auto& table = a_build.table;
			auto& part = table->parts[0];
			using E = Effects;
			using T = RE::RENDER_TARGET;
			// The published id, which orders the water draws after the copies, names the map made at setup.
			if (a_key.flowCopySize && a_key.flowMap != reinterpret_cast<std::uint64_t>(state.publishedFlowMap))
				RenderGraph::Fatal("ImageSpace",
					state.publishedFlowMap ? "another texture with a UAV took the flow map's slot after it was published" :
											 "the flow map's slot holds a texture with a UAV, but no flow map was published");
			const auto engine = [](std::int32_t a_target) { return StepTexture::Engine(a_target); };
			constexpr StepSampler kPoint{ 0, 0 }, kLinear{ 0, 1 };
			struct Pending
			{
				StepKey key;
				StepDesc desc;
			};
			std::vector<Pending> steps;
			const auto add = [&](WorldScope a_scope, E::ImageSpaceEffectEnum a_effect, std::uint16_t a_variant, StepDesc a_desc) {
				a_desc.effect = a_effect;
				steps.push_back({ { a_scope, a_effect, a_variant }, std::move(a_desc) });
			};
			// The restart (Native/WaterEffects.h): the engine clears kWATER_DISPLACEMENT to 0.5. Before every slot, since the passes run in the order
			// they are added.
			add(WorldScope::WaterDisplacement, E::ISWaterDisplacementClearSimulation, 0,
				StepDesc{ .name = "water.clear", .output = engine(static_cast<std::int32_t>(T::kWATER_DISPLACEMENT)) });
			for (std::uint32_t s = 0; s < a_key.slots; ++s) {
				const auto out = DisplacementSlotTarget(s), in = DisplacementSlotTarget(s + 1);
				StepDesc offset{ .name = fmt::format("water.texoffset.{}", s), .output = engine(out) };
				offset.inputs[0] = engine(in);
				offset.samplers[0] = kPoint;
				add(WorldScope::WaterDisplacement, E::ISWaterDisplacementTexOffset, Variant::Displacement(s), std::move(offset));
				add(WorldScope::WaterDisplacement, E::ISWaterDisplacementWadingRipple, Variant::Displacement(s),
					StepDesc{ .name = fmt::format("water.ripple.{}", s), .output = engine(out) });
				StepDesc heightmap{ .name = fmt::format("water.heightmap.{}", s), .output = engine(out) };
				heightmap.inputs[0] = engine(in);
				heightmap.samplers[0] = kLinear;
				add(WorldScope::WaterDisplacement, E::ISWaterWadingHeightmap, Variant::Displacement(s), std::move(heightmap));
			}
			if (a_key.flowCopySize)
				for (std::uint16_t k = 0; k < kFlowInstances; ++k)
					add(WorldScope::FlowCopy, E::ISCopySubRegionCS, k, StepDesc{ .name = fmt::format("flow.copy.{}", k), .output = engine(kFlowMapOutput) });
			// One draw of the game half's quad (StageGeometry), reading nothing.
			add(WorldScope::UnderwaterMask, E::ISUnderwaterMask, 0,
				StepDesc{ .name = "water.underwater-mask", .output = engine(static_cast<std::int32_t>(T::kUNDERWATER_MASK)) });

			auto& client = state.post[static_cast<std::size_t>(PostPart::Start)];
			client.batch.clear();
			std::vector<FrameAnchors::PassDesc> passes;
			for (auto& step : steps) {
				std::string error;
				auto spec = MakeStepSpec(step.desc, part.count, error);
				if (!spec) {
					logger::info("[ORG] ImageSpace: start step {} has no pass in this setup ({})", step.desc.name, error);
					continue;
				}
				// Recorded at execution, so unused instances skip and fold their barriers.
				const auto entry = AddStep(*table, 0, step.key, spec);
				passes.push_back(StepPassDesc(table, 0, entry, client, spec));
			}
			auto desc = PartClientDesc(static_cast<std::size_t>(PostPart::Start), std::move(passes));
			desc.rows = [rows = std::shared_ptr<const StepTable<1>>(table)](std::array<std::uint64_t, 4>& a_rows) { AllRows(rows->parts[0], a_rows); };
			// Each water update and flow copy taps its own instances.
			desc.repeats = true;
			desc.segmentOnly = true;
			if (!desc.passes.empty())
				a_build.descs[0] = std::move(desc);
			logger::info(
				"[ORG] ImageSpace: the water effects are pre-depth stage passes: {} passes ({} displacement slots, {} flow copies, "
				"the underwater mask), displacement {}x{}, flow map {}x{}, built for the revision starting now",
				part.count, a_key.slots, a_key.flowCopySize ? kFlowInstances : 0, a_key.displacementSize, a_key.displacementSize,
				a_key.flowCopySize, a_key.flowCopySize);
		}

		/** @brief Writes a geometry step's buffer refs into the PerFrame words for its vertex stage. Returns why not, or empty. */
		std::string StageGeometry(Pending& a_pending)
		{
			const auto draw = StepSource::DrawGeometry();
			const auto* shape = static_cast<const SceneRenderer::Family::TriShape*>(draw.shape);
			SceneRenderer::Family::Geometry geometry;
			auto owners = std::make_shared<SceneRenderer::Family::Owners>();
			std::string detail;
			const auto result = SceneRenderer::Family::LatchGeometry(shape, 0, draw.triangles, SceneRenderer::Family::kEveryAttribute, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST, geometry, *owners, &detail);
			if (result != SceneRenderer::Family::GeometryResult::Ok)
				return fmt::format("{} ({})", SceneRenderer::Family::ReasonOf(result), detail);
			if (geometry.firstIndex > 0xFFFF || geometry.stride > 0xFFFF)
				return "its first index or stride does not fit the latch's 16-bit fields";
			a_pending.at.frameSrv = geometry.vertexRef.viewSlot;
			a_pending.at.frameOffset = geometry.vertexRef.byteOffset;
			a_pending.at.frameSize = geometry.indexRef.viewSlot;
			a_pending.at.source = geometry.indexRef.byteOffset;
			a_pending.at.padding = geometry.stride | (geometry.firstIndex << 16);
			a_pending.vertices = geometry.indexCount;
			a_pending.source = std::move(owners);
			return {};
		}
	}

	std::uint32_t HeightmapStepBound()
	{
		const auto* timer = RE::BSTimer::GetSingleton();
		const double sample = timer->clamp > 0.0f ? static_cast<double>(timer->clamp) * 0.001 : 1.0 / 6.0;
		double delta = sample;
		const std::uint32_t history = timer->smoothingSampleCount;
		if (history >= 3)
			delta = ((history - 1) * sample - std::min(sample, 0.05)) / (history - 2);
		// The game only slows time. A faster multiplier counts as its next whole multiple, so ramps do not move the bound.
		const float multiplier = std::max({ 1.0f, RE::BSTimer::QGlobalTimeMultiplier(), RE::BSTimer::QGlobalTimeMultiplierTarget() });
		delta *= std::ceil(static_cast<double>(multiplier));
		// The clamp only keeps the cast defined.
		const auto steps = static_cast<std::uint32_t>(std::min(std::ceil(delta / kHeightmapStep) + 1.0, static_cast<double>(kGateEntries)));
		// The largest bound so far: menus change the timer's smoothing, which moves the bound between 8 and 9, and following it down would rebuild a
		// graph at every menu.
		static std::uint32_t most = 9;
		most = (std::max)(most, steps);
		return most;
	}

	StartSteps& Start()
	{
		static StartSteps start;
		return start;
	}

	void DeclareStartSteps()
	{
		Start().group.Declare({ PostPart::Start }, Frame::DependsOn(Frame::Vars::EngineImageSpace(), Frame::Vars::EngineTargetShapes(), Frame::Vars::DisplaySize()), [](const Frame::Inputs& a_in) { return StartKeyOf(a_in); }, [](StartBuild& a_build) { BuildStartSteps(a_build); });
	}

	void TakeStartStep(std::size_t a_effect, std::array<std::uint32_t, 3> a_groups)
	{
		auto& state = IS();
		auto& start = Start();
		const auto id = kEffects[a_effect].id;
		using E = Effects;
		const auto segment = Frame::SegmentId::PreDepth;
		const auto frame = Frame::Driver::Current().frame;
		if (start.frame != frame) {
			start.frame = frame;
			start.flows = 0;
		}
		const auto scope = start.scope;
		start.outcome = StartOutcome::Waits;
		std::uint16_t variant = 0;
		if (scope == WorldScope::WaterDisplacement) {
			if (id != E::ISWaterDisplacementClearSimulation)
				variant = Variant::Displacement(start.slot);
		} else if (scope == WorldScope::FlowCopy) {
			variant = start.flows++;
		}
		auto& client = state.post[static_cast<std::size_t>(PostPart::Start)];
		const auto what = [&] { return fmt::format("water step {} (variant {:#x})", kEffects[a_effect].effectName, variant); };
		if (scope == WorldScope::FlowCopy && variant >= kFlowInstances) {
			// More flow copies than passes: the rest go to the next frames.
			if (!start.group.Held(0))
				Frame::Driver::NoteStepLag(segment, client.id, what());
			return;
		}
		const StepKey key{ scope, id, variant };
		const auto find = start.group.Find(key);
		if (!start.group.Draws(find, segment, what, "in the water effects"))
			return;
		const auto entry = find.at.entry;
		const auto& part = find.Part();
		// Every row is on, so a build without its row or pass lags.
		if (!RowOn(segment, part.RowOf(entry)) || !part.Made(entry)) {
			Frame::Driver::NoteStepLag(segment, client.id, what());
			return;
		}
		start.outcome = StartOutcome::Dropped;
		StageStep(client, entry, part.SpecOf(entry), a_effect, a_groups);
		auto& pending = client.batch.back();
		if (id == E::ISWaterDisplacementWadingRipple || id == E::ISUnderwaterMask) {
			auto why = StageGeometry(pending);
			if (id == E::ISWaterDisplacementWadingRipple) {
				// ISWaterDisplacement.hlsl draws the quad's six indices once a ripple.
				if (why.empty() && pending.vertices != 6)
					why = fmt::format("a ripple's quad has {} indices, not 6", pending.vertices);
				pending.vertices *= start.quads;
			}
			if (!why.empty()) {
				client.batch.pop_back();
				Frame::Driver::NoteTapError(Frame::Driver::TapError::NoPass, segment, fmt::format("{}'s geometry could not be staged: {}", kEffects[a_effect].effectName, why));
				return;
			}
		} else if (id == E::ISCopySubRegionCS) {
			// BGSAutoWater loads these and never writes them, so the graph needs no declaration.
			auto* view = NativeSteps::Get().flowSource;
			::DCLF::GpuTextures::Binding binding;
			if (const auto outcome = ::DCLF::GpuTextures::Get().ResolveBinding(view, kImageSpaceTag).Take(binding); !outcome.Ready()) {
				client.batch.pop_back();
				if (outcome.Waits()) {
					// Its pass goes to the next copy, whose texture may be there.
					--start.flows;
					start.outcome = StartOutcome::Waits;
					return;
				}
				Frame::Driver::NoteTapError(Frame::Driver::TapError::NoPass, segment,
					fmt::format("a flow copy's source texture has no heap index: {}", ::DCLF::GpuTextures::DescribeFailure(view, 0, outcome)));
				return;
			}
			pending.at.source = binding.index;
			pending.source = std::move(binding.owner);
		}
		start.outcome = StartOutcome::Staged;
	}
}
