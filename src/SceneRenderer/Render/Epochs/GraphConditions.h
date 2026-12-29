#pragma once

// The frame facts that decide which passes the graph has. A pass with nothing to do still costs its dispatch and barriers, so it is left
// out.

#include <memory>
#include <string>
#include <string_view>

namespace SceneRenderer
{
	struct ToggleSet;
}

namespace SceneRenderer::Draws
{
	struct Resources;
	struct PassFrame;

	struct GraphConditions
	{
		bool interior = false;         // no grass and no tree LOD
		bool twoPassOcclusion = true;  // cull mode 2, which needs the HZB and depth phase 2
		// DCLF epochs keep only their CPU-pipeline passes, and the direct sites do the draws. The GPU-driven graph also draws the forward
		// families, first person's included, on the CPU pipeline's forward sites.
		bool cpuPipeline = false;
		// A capture takes its object picture (Diagnostics::ObjectPicture).
		bool objectPicture = false;
		bool operator==(const GraphConditions&) const = default;
	};

	enum class GpuPipelineSupport : std::uint8_t
	{
		Unknown,  // the device or the draw pipelines do not exist yet
		Full,
		// The legacy binding model (D3D12 heap tier 1, or Vulkan without bindless descriptors: Pascal and older). Culling and bindless draws
		// cost more there than the CPU pipeline, and the build pass can lose the device.
		Poor,
		None,  // no counted indirect draws
	};

	/** @brief Any thread. */
	GpuPipelineSupport GpuPipelineSupported();

	/** @brief Any thread. Whether a_set draws a cell of a_interior CPU-driven on this device. */
	bool CpuPipelineForCell(const ToggleSet& a_set, bool a_interior);

	/**
	 * @brief The thread at the adoption point, after the scene step. A change requests a rebuild of DCLF's epochs. Frames keep the attached
	 * conditions until a scene recorded on those builds is adopted.
	 */
	void UpdateGraphConditions();

	/** @brief Render thread, at DCLF's build point. The first one makes the first conditions, at the next Begin if outside adoption. */
	void FirstGraphConditions();

	/** @brief Render thread. The conditions the next builds are for. */
	std::shared_ptr<const GraphConditions> RequestedGraphConditions();

	/** @brief Render thread. */
	void AttachGraphConditions(std::shared_ptr<const GraphConditions> a_conditions);

	/** @brief Any thread. Whether direct sites draw the attached graph, not epochs. */
	bool GraphBuiltForCpu();

	/**
	 * @brief Any thread. For frame code only, such as the direct sites, coverage and diagnostics. A pass reads the conditions of the build
	 * that made it (Api::PassContext::Conditions), so a staged build never mixes two sets. The reference stays valid.
	 */
	const GraphConditions& AttachedGraphConditions();

	/** @brief Whether a phase 1 cull tests occlusion. Without the HZB pass in the graph the pyramid holds an old frame's depth. */
	bool OcclusionTested(const GraphConditions& a_conditions, const Resources& a_resources, const PassFrame& a_frame);
}
