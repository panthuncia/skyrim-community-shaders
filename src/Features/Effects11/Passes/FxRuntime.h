#pragma once

#include "RenderGraph/Port.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace RenderGraph::Engine
{
	struct TonemapTargets;
}

/**
* @brief Effects11's ORG FX runtime. The preset's .fx passes run as graph passes at the Tonemap anchor in place of the game's
* tonemap. See docs/development/org-fx-runtime.md.
*
* Prepare observes what the chain is planned from. The chain is one declared program on that: the programs lane plans it and builds
* every program the plan names. The client's key is the built plan, and its make only looks up the images' textures, so a plan and
* its programs cannot disagree and the render thread never compiles.
* A .fx file the graph cannot run is skipped, and GraphSkips lists it. Any other plan or build failure is fatal.
* Render thread, except the program builds.
*/
class FxRuntime : public RenderGraph::Port<FxRuntime>
{
public:
	static constexpr std::string_view kName = "Effects11";

	/** @brief Call before Effects11 reloads the effects. The next revision plans again. */
	void Invalidate();

	/** @brief At the tonemap hook, before the anchor runs. IsActive is true from the first call on. */
	void Prepare(const RenderGraph::Engine::TonemapTargets& a_targets);

	/** @brief Whether the chain drew this frame's tonemap. */
	bool RanThisFrame() const;

	/** @brief The .fx files that do not run: file name, then reason. */
	std::vector<std::pair<std::string, std::string>> GraphSkips() const;
	~FxRuntime();

	struct Impl;

private:
	friend class RenderGraph::Port<FxRuntime>;
	FxRuntime();

	std::unique_ptr<Impl> impl;
};
