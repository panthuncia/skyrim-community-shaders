#pragma once

#include "RenderGraph/Port.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>

/**
* @brief The deferred composite as a compute pass at the DeferredComposite anchor.
*
* Engine targets are imported once. Other features' outputs are read by their published ids, so the read is ordered after
* the writes. A slot whose id is not published, as a feature that is not loaded leaves it, reads the null descriptor.
* A frame the graph cannot composite is a tap error.
* Render thread. Free of ORG/Vulkan includes.
*/
class ORGDeferredComposite : public RenderGraph::Port<ORGDeferredComposite>
{
public:
	static constexpr std::string_view kName = "Deferred composite";

	/** @brief What Deferred::DeferredPasses gathers for the frame. */
	struct Frame
	{
		bool interior = false;
		bool ssgiSpecular = false;  // Screen Space GI wrote its specular this frame
		std::uint32_t main = 0;     // forwardRenderTargets[0]
		std::uint32_t normals = 0;  // forwardRenderTargets[2]
		std::uint32_t groupsX = 0, groupsY = 0;
	};

	/** @brief At Deferred::SetupResources. A failure is fatal. */
	void Setup();

	/** @brief Before the anchor runs. */
	void SetFrame(const Frame& a_frame);

	/** @brief After the anchor ran. */
	bool Composited() const;

	/**
	* @brief After the anchor ran. The client is not registered yet, or the schedule does not hold the composite yet. Nothing
	* composites this frame.
	*/
	bool Lagged() const;

	/** @brief After the anchor ran. Why the graph could not composite this frame. Empty when it composited or lagged; otherwise it is a tap error. */
	std::string_view Refusal() const;

	/** @brief The frame the graph composite takes, as SetFrame gave it. */
	struct GraphFrame
	{
		std::uint32_t main = 0;
		bool interior = false;
	};

	/**
	* @brief After SetFrame, before the anchor's commit. Set when the graph composites this frame, so a pass after it reads its output.
	* Render thread.
	*/
	std::optional<GraphFrame> GraphComposite() const;
	~ORGDeferredComposite();

private:
	friend class RenderGraph::Port<ORGDeferredComposite>;
	ORGDeferredComposite();

	struct Impl;
	std::unique_ptr<Impl> impl;
};
