#pragma once

#include "RenderGraph/Port.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>

/**
* @brief The deferred composite as a compute pass at its anchor. Other features' outputs are read by their published ids, so the read is
* ordered after the writes; one that is not published reads the null descriptor. Render thread.
*/
class DeferredComposite : public RenderGraph::Port<DeferredComposite>
{
public:
	static constexpr std::string_view kName = "Deferred composite";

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

	/** @brief After the anchor ran. The client or the schedule doesn't hold the composite yet, so nothing composites this frame. */
	bool Lagged() const;

	/** @brief After the anchor ran. Why the graph could not composite this frame, which is a tap error. Empty when it composited or lagged. */
	std::string_view Refusal() const;

	struct GraphFrame
	{
		std::uint32_t main = 0;
		bool interior = false;
	};

	/** @brief After SetFrame, before the anchor's commit. Set when the graph composites this frame, so a pass after it reads its output. */
	std::optional<GraphFrame> GraphComposite() const;
	~DeferredComposite();

private:
	friend class RenderGraph::Port<DeferredComposite>;
	DeferredComposite();

	struct Impl;
	std::unique_ptr<Impl> impl;
};
