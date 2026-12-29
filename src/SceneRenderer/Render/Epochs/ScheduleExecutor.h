#pragma once

// The schedule's executor. It holds the registered passes, resolves the schedule against them once at install, runs their setups and adds
// each extension's epoch passes at the graph's build.

#include "RenderGraph/RenderGraphRuntime.h"
#include "SceneRenderer/Api/Epochs.h"
#include "SceneRenderer/Api/Passes.h"
#include "SceneRenderer/Api/Views.h"

#include <Render/RenderGraph/RenderGraphExtension.h>
#include <rhi.h>

#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace SceneRenderer::Draws
{
	struct SceneBuffers;

	/** @brief Main thread, during InstallFeatures. Fails the install on a missing or duplicate key or a bad shape. */
	void RegisterPassDef(const Api::PassDef& a_pass, std::string_view a_who);
	/** @brief Main thread, before the features install. */
	void RegisterCorePasses();
	/** @brief Main thread, once at the end of InstallFeatures. Fails the install on any inconsistency, naming the key or epoch at fault. */
	void ResolveSchedule(const Api::FrameSchedule& a_schedule);
	/** @brief Main thread, during InstallFeatures. Fails the install, naming a_who, for an unknown id. */
	Api::TriggerId FindTrigger(const Api::FrameSchedule& a_schedule, std::string_view a_id, std::string_view a_who);

	/** @brief Core's trigger points. A schedule without one fails the install. */
	enum class CoreTrigger : std::uint32_t
	{
		DepthCommitted,
		Count,
	};
	// Any thread, after InstallFeatures.
	Api::TriggerId CoreTriggerOf(CoreTrigger a_trigger);
	std::uint32_t EpochTrigger(std::uint32_t a_epoch);
	/** @brief "none" for Extensions::kNoTrigger. */
	std::string_view TriggerName(std::uint32_t a_trigger);

	/** @brief Render thread, after every table. Runs each pass's setup in registration order. Null where a pass has none. */
	std::vector<std::shared_ptr<const void>> SetUpPassStates(rhi::Device a_device, const SceneBuffers& a_scene);
	/** @brief Render thread. The depth segment's latch stage word, 0 for none. */
	std::uint32_t PassLatchWord();
	/** @brief Render thread. The frame's copy of the animated material rows, 0 for none. */
	Api::FrameRows PassAnimatedRows();
	/** @brief Render thread. 0 for none. */
	Api::FrameRows PassFrameRows();
	/**
	 * @brief Render thread, at the graph's build. Makes a_shape's epoch passes in schedule order, and for a Main epoch its hosted views'
	 * passes. Only a_graphEpoch's are made, UINT32_MAX for every epoch.
	 */
	void GatherScheduled(Api::EpochShape a_shape, Api::ViewSetId a_view, const Api::PassContext& a_base, std::uint32_t a_graphEpoch,
		std::vector<org::ExternalPassDesc>& a_out);
	/** @brief Render thread. The graph epochs an extension gathering a_shape is made into, with the Main epochs hosting a view. */
	std::vector<std::uint32_t> ExtensionEpochs(Api::EpochShape a_shape, Api::ViewSetId a_view = {});
	/** @brief Any thread, after InstallFeatures. Whether a_epoch has CPU pipeline passes, which its site then executes. */
	bool CpuPipelineRecords(std::uint32_t a_epoch);
	/** @brief Any thread, after InstallFeatures. */
	bool CpuPipelineSegmentRecords(RenderGraphRuntime::Segment a_segment);
}
