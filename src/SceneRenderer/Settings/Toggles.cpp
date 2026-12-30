// Toggles: the seeds, the packed active set, and its writes through a frame variable.
#include "SceneRenderer/Settings/Toggles.h"

#include "RenderGraph/Frame/Variables.h"
#include "SceneRenderer/Extensions/Views.h"
#include "SceneRenderer/Render/Direct/Direct.h"
#include "SceneRenderer/Scene/FrameView/FrameView.h"

#include <algorithm>
#include <atomic>
#include <functional>

namespace SceneRenderer
{
	namespace
	{
		// The packed word's low 32 bits: cullMode in the low two, then plainSnowSparkle.
		constexpr std::uint32_t kPlainSnowSparkleBit = 2;
		// The high word holds the pipeline, in two bits.
		constexpr std::uint32_t kPipelineBit = 32;
		constexpr std::string_view kPipelineNames[] = { "auto", "gpu", "cpu" };

		// The fixed lists' names. A view set's list takes its set's name.
		constexpr std::string_view kCpuViewNames[] = { "main", "decal", "forward", "refraction", "sun", "spot", "point", "sky", "precipitation" };
		static_assert(std::size(kCpuViewNames) == static_cast<std::size_t>(Direct::ViewType::ViewSetFirst));

		ToggleSet FromSwitches()
		{
			ToggleSet set;
			const auto& cull = SwitchValue(Switch::Cull);
			set.cullMode = cull == "occlusion" ? CullMode::Occlusion :
			               cull == "frustum"   ? CullMode::Frustum :
			               cull == "off"       ? CullMode::Off :
			                                     set.cullMode;
			if (!cull.empty() && cull != "occlusion" && cull != "frustum" && cull != "off")
				logger::warn("[DCLF] CS_DCLF_CULL={}: not a cull mode (occlusion, frustum, off); the default", cull);
			if (const auto& name = SwitchValue(Switch::CpuPipeline); !name.empty()) {
				const auto pipeline = PipelineOf(name);
				if (!pipeline)
					logger::warn("[DCLF] CS_DCLF_PIPELINE={}: not a pipeline (auto, gpu, cpu); auto", name);
				set.pipeline = pipeline.value_or(set.pipeline);
			}
			if (const auto& value = SwitchValue(Switch::PlainSnowSparkle); !value.empty())
				set.plainSnowSparkle = value == "1";
			return set;
		}
	}

	std::string_view PipelineName(Pipeline a_pipeline)
	{
		return kPipelineNames[static_cast<std::size_t>(a_pipeline)];
	}

	std::optional<Pipeline> PipelineOf(std::string_view a_name)
	{
		const auto found = std::ranges::find(kPipelineNames, a_name);
		return found != std::end(kPipelineNames) ? std::optional(static_cast<Pipeline>(found - std::begin(kPipelineNames))) : std::nullopt;
	}

	std::string_view CpuViewName(std::size_t a_view)
	{
		const auto type = static_cast<Direct::ViewType>(a_view);
		if (a_view < std::size(kCpuViewNames))
			return kCpuViewNames[a_view];
		if (Direct::IsViewSetType(type))
			return Extensions::ViewRegistered(Direct::SetOfViewType(type)) ? std::string_view(Extensions::ViewEntryOf(Direct::SetOfViewType(type)).shape.name) : std::string_view{};
		return a_view == static_cast<std::size_t>(Direct::ViewType::Water) ? "water" : std::string_view{};
	}

	Toggles& Toggles::Get()
	{
		static Toggles toggles;
		return toggles;
	}

	Toggles::Toggles() :
		seeded(FromSwitches())
	{
		namespace Vars = RenderGraph::Frame::Vars;
		Vars::Set(Vars::SceneToggles(), Pack(seeded), "the switches");
		active.store(Pack(seeded), std::memory_order_relaxed);
		frame.store(active.load(std::memory_order_relaxed), std::memory_order_relaxed);
		gameFrame.store(active.load(std::memory_order_relaxed), std::memory_order_relaxed);
		// The revision that carries a new requested set makes it the active one at its adoption.
		Vars::OnAdopted(Vars::SceneToggles(), std::function<void(const std::uint64_t&, const std::uint64_t&)>(
												  [this](const std::uint64_t&, const std::uint64_t& a_now) { ApplyAdopted(a_now); }));
	}

	std::uint64_t Toggles::Pack(const ToggleSet& a_set)
	{
		std::uint64_t word = std::to_underlying(a_set.cullMode) & 3u;
		word |= (a_set.plainSnowSparkle ? 1u : 0u) << kPlainSnowSparkleBit;
		word |= static_cast<std::uint64_t>(a_set.pipeline) << kPipelineBit;
		return word;
	}

	ToggleSet Toggles::Unpack(std::uint64_t a_word)
	{
		ToggleSet set;
		set.cullMode = static_cast<CullMode>(a_word & 3u);
		set.plainSnowSparkle = ((a_word >> kPlainSnowSparkleBit) & 1u) != 0;
		set.pipeline = static_cast<Pipeline>((a_word >> kPipelineBit) & 3u);
		return set;
	}

	ToggleSet Toggles::Requested() const
	{
		return Unpack(RenderGraph::Frame::Vars::Written(RenderGraph::Frame::Vars::SceneToggles()));
	}

	void Toggles::Commit(const ToggleSet& a_set, std::string_view a_writer)
	{
		const auto word = Pack(a_set);
		if (RenderGraph::Frame::Vars::Set(RenderGraph::Frame::Vars::SceneToggles(), word, a_writer))
			logger::info("[DCLF] toggles: {} asked for {:#x}; they apply with the frame revision that carries them", a_writer, word);
	}

	ToggleSet Toggles::Frame() const
	{
		return Unpack((Scene::FrameView::InGameHalf() ? gameFrame : frame).load(std::memory_order_relaxed));
	}

	void Toggles::InstallFrame(const ToggleSet& a_set)
	{
		(Scene::FrameView::InGameHalf() ? gameFrame : frame).store(Pack(a_set), std::memory_order_relaxed);
	}

	void Toggles::ApplyAdopted(std::uint64_t a_word)
	{
		const auto next = Unpack(a_word);
		const auto current = Active();
		if (next == current)
			return;
		active.store(Pack(next), std::memory_order_relaxed);
		generation.fetch_add(1, std::memory_order_relaxed);
	}
}
