// The pre-depth stage's water effects as CS passes. The number of simulation steps and flow copies differs from frame to frame. The k-th flow copy is
// instance k of a fixed set. The simulation is a sequence in which each step reads what the one before it wrote, so its passes are a row of slots
// (DisplacementSlotTarget) that NativeStart.cpp fills in order. Unused passes stay closed in the run gate.

#include "EnginePorts/ImageSpace/StartSteps.h"
#include "EnginePorts/ImageSpace/ChainSteps.h"
#include "EnginePorts/ImageSpace/Core.h"
#include "EnginePorts/ImageSpace/FlowMap.h"
#include "EnginePorts/ImageSpace/NativePost.h"
#include "EnginePorts/ImageSpace/NativeSteps.h"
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

#include <array>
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
		static_assert(2 + 3 * kDisplacementSlots + kFlowInstances <= kGateEntries);

		/** @brief None while the engine has no displacement pair. */
		template <class Values>
		std::optional<StartKey> StartKeyOf(const Values& a_values)
		{
			const auto shape = ReadyShape(a_values);
			if (!shape || !shape->displacementSize)
				return std::nullopt;
			return StartKey{ shape->displacementSize, shape->flowCopySize, shape->flowMap, shape->effects, shape->states,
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
			if (a_key.flowCopySize && a_key.flowMap != reinterpret_cast<std::uint64_t>(PublishedFlowMap()))
				RenderGraph::Fatal("ImageSpace",
					PublishedFlowMap() ? "another texture with a UAV took the flow map's slot after it was published" :
										 "the flow map's slot holds a texture with a UAV, but no flow map was published");
			const auto engine = [](std::int32_t a_target) { return StepTexture::Engine(a_target); };
			constexpr StepSampler kPoint{ 0, 0 }, kLinear{ 0, 1 };
			std::vector<KeyedStep> steps;
			const auto add = [&](WorldScope a_scope, E::ImageSpaceEffectEnum a_effect, std::uint16_t a_variant, StepDesc a_desc) {
				a_desc.effect = a_effect;
				steps.push_back({ { a_scope, a_effect, a_variant }, std::move(a_desc) });
			};
			// The restart (Native/WaterEffects.h): the engine clears kWATER_DISPLACEMENT to 0.5. Before every slot, since the passes run in the order
			// they are added.
			add(WorldScope::WaterDisplacement, E::ISWaterDisplacementClearSimulation, 0,
				StepDesc{ .name = "water.clear", .output = engine(static_cast<std::int32_t>(T::kWATER_DISPLACEMENT)) });
			for (std::uint32_t s = 0; s < kDisplacementSlots; ++s) {
				const auto out = DisplacementSlotTarget(s), in = DisplacementSlotTarget(s + 1);
				StepDesc offset{ .name = fmt::format("water.texoffset.{}", s), .output = engine(out) };
				offset.Read(0, engine(in), kPoint);
				add(WorldScope::WaterDisplacement, E::ISWaterDisplacementTexOffset, Variant::Displacement(s), std::move(offset));
				add(WorldScope::WaterDisplacement, E::ISWaterDisplacementWadingRipple, Variant::Displacement(s),
					StepDesc{ .name = fmt::format("water.ripple.{}", s), .output = engine(out) });
				StepDesc heightmap{ .name = fmt::format("water.heightmap.{}", s), .output = engine(out) };
				heightmap.Read(0, engine(in), kLinear);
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
			// Recorded at execution, so unused instances skip and fold their barriers.
			for (const auto& step : steps)
				if (auto pass = AddStepPass(table, 0, step, client, "start"))
					passes.push_back(std::move(*pass));
			auto desc = PartClientDesc(static_cast<std::size_t>(PostPart::Start), std::move(passes));
			desc.rows = [rows = std::shared_ptr<const StepTable<1>>(table)](std::array<std::uint64_t, 4>& a_rows) { AllRows(rows->parts[0], a_rows); };
			// Each water update and flow copy taps its own instances.
			desc.repeats = true;
			if (!desc.passes.empty())
				a_build.descs[0] = std::move(desc);
			logger::info(
				"[ORG] ImageSpace: the water effects are pre-depth stage passes: {} passes ({} displacement slots, {} flow copies, "
				"the underwater mask), displacement {}x{}, flow map {}x{}, built for the revision starting now",
				part.count, kDisplacementSlots, a_key.flowCopySize ? kFlowInstances : 0, a_key.displacementSize, a_key.displacementSize,
				a_key.flowCopySize, a_key.flowCopySize);
		}

		/** @brief Writes a geometry step's buffer refs into the PerFrame words for its vertex stage. Returns why not, or empty. */
		std::string StageGeometry(const NativeSteps::Sprite& a_sprite, Pending& a_pending)
		{
			SceneRenderer::Family::Geometry geometry;
			auto owners = std::make_shared<SceneRenderer::Family::Owners>();
			if (auto why = LatchShape(a_sprite, geometry, *owners); !why.empty())
				return why;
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

	StartSteps& Start()
	{
		static StartSteps start;
		return start;
	}

	void DeclareStartSteps()
	{
		Start().group.Declare({ PostPart::Start }, Frame::DependsOn(Frame::Vars::EngineImageSpace(), Frame::Vars::EngineTargetShapes(), Frame::Vars::DisplaySize()), [](const Frame::Inputs& a_in) { return StartKeyOf(a_in); }, [](StartBuild& a_build) { BuildStartSteps(a_build); });
	}

	StartOutcome TakeStartStep(const StepKey& a_key, const StepInput& a_input, std::uint32_t a_quads)
	{
		using E = Effects;
		const auto& group = Start().group;
		const auto id = a_key.effect;
		const auto effect = NativePost::EffectIndex(id);
		constexpr auto segment = Frame::SegmentId::PreDepth;
		auto& client = IS().post[static_cast<std::size_t>(PostPart::Start)];
		const auto what = [&] { return fmt::format("water step {} (variant {:#x})", kEffects[effect].effectName, a_key.variant); };
		const auto find = group.Find(a_key);
		if (!group.Draws(find, segment, what, "in the water effects"))
			return StartOutcome::Waits;
		const auto entry = find.at.entry;
		const auto& part = find.Part();
		// Every row is on, so a build without its row or pass lags.
		if (!RowOn(segment, part.RowOf(entry)) || !part.Made(entry)) {
			Frame::Driver::NoteStepLag(segment, client.id, what());
			return StartOutcome::Waits;
		}
		StageStep(client, entry, part.SpecOf(entry), effect, a_input);
		auto& pending = client.batch.back();
		if (id == E::ISWaterDisplacementWadingRipple || id == E::ISUnderwaterMask) {
			auto why = StageGeometry(a_input.sprite, pending);
			if (id == E::ISWaterDisplacementWadingRipple) {
				// ISWaterDisplacement.hlsl draws the quad's six indices once a ripple.
				if (why.empty() && pending.vertices != 6)
					why = fmt::format("a ripple's quad has {} indices, not 6", pending.vertices);
				pending.vertices *= a_quads;
			}
			if (!why.empty()) {
				client.batch.pop_back();
				Frame::Driver::NoteTapError(Frame::Driver::TapError::NoPass, segment, fmt::format("{}'s geometry could not be staged: {}", kEffects[effect].effectName, why));
				return StartOutcome::Dropped;
			}
		} else if (id == E::ISCopySubRegionCS) {
			// BGSAutoWater loads these and never writes them, so the graph needs no declaration.
			auto* view = a_input.flowSource;
			::DCLF::GpuTextures::Binding binding;
			auto& textures = ::DCLF::GpuTextures::Get();
			if (const auto outcome = textures.ResolveBinding(view, kImageSpaceTag).Take(binding); !outcome.Ready()) {
				client.batch.pop_back();
				if (outcome.Waits())
					return StartOutcome::Waits;
				Frame::Driver::NoteTapError(Frame::Driver::TapError::NoPass, segment,
					fmt::format("a flow copy's source texture has no heap index: {}", ::DCLF::GpuTextures::DescribeFailure(view, 0, outcome)));
				return StartOutcome::Dropped;
			}
			binding = textures.OfKind(std::move(binding), ::DCLF::GpuTextures::ViewKind::Texture2D);
			pending.at.source = binding.index;
			pending.source = std::move(binding.owner);
		}
		return StartOutcome::Staged;
	}
}
