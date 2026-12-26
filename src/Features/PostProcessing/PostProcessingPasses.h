#pragma once

#include "RenderGraph/Port.h"

#include <memory>

namespace RenderGraph::Engine
{
	struct TonemapTargets;
}
namespace RenderGraph::Frame
{
	class Inputs;
	struct Dependency;
}

/**
* @brief Post Processing's tonemap chain on the render graph at the Tonemap anchor.
* Every sub-effect has an ORG port. A frame without a build that holds it draws no
* chain, and an effect that cannot read its inputs is fatal. See PostEffect.h.
* Render thread. Free of ORG/Vulkan includes.
*/
class PostProcessingPasses : public RenderGraph::Port<PostProcessingPasses>
{
public:
	static constexpr std::string_view kName = "Post Processing";

	/** @brief PostProcessing::SetupResources. A failure is fatal. */
	void Setup();

	/**
	* @brief Before the anchor runs. Decides whether the graph runs the chain, rebuilds when its shape changed, and leaves the values for the commit.
	*/
	void BeforeTonemap(const RenderGraph::Engine::TonemapTargets& a_targets);

	/** @brief After the anchor ran: the graph ran the chain this frame. */
	bool Ran() const;

	/** @brief After the anchor ran: the chain left its result in ImageSpace::PostedScene, not in the display colour. */
	bool Posted() const;

	/**
	* @brief Whether the chain of a_values' revision writes ImageSpace::PostedScene, in every build of it. The chain's client and the
	* tonemap that reads the texture both key on this, so a revision holds the reader only with the writer. False before the chain was
	* first observed, and without the feature. Render thread.
	*/
	static bool PostsScene(const RenderGraph::Frame::Inputs& a_values);

	/** @brief What PostsScene reads, for a declaration. Usable before Setup. */
	static RenderGraph::Frame::Dependency PostsSceneDependency();

	/** @brief A new shader generation: the next revision builds the chain's programs and client again. */
	void ClearShaderCache();
	~PostProcessingPasses();

private:
	friend class RenderGraph::Port<PostProcessingPasses>;
	PostProcessingPasses();

	struct Impl;
	std::unique_ptr<Impl> impl;
};
