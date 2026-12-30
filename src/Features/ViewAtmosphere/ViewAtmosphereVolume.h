#pragma once

#include "Features/ScreenSpaceShadows/PrepassDepth.h"
#include "Features/ViewAtmosphere.h"
#include "RenderGraph/Frame/Declare.h"
#include "RenderGraph/FrameAnchors.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace org
{
	class LatchBlock;
	class RenderGraph;
}

namespace RenderGraph
{
	class RunGate;
}

namespace RenderGraph::AnchorPasses
{
	class Builder;
}

/**
 * @brief The shared atmosphere and fog volume, whose passes ViewAtmospherePasses' medium client adds while it is on. Per grid, the inject
 * pass writes the source volume from the history, then the integrate pass writes the medium. A pyramid of the farthest depth comes first,
 * since cells hidden behind it are lit less often.
 * The source and the history are a pair of textures. Both directions are registered, and the commit opens one, so no pointer is swapped.
 * Render thread. Setup failures are fatal.
 */
class ViewAtmosphereVolume
{
public:
	/** @brief What the inject pass reads: part of the medium client's key. Null or empty for what the frame does not have. */
	struct Inputs
	{
		FrameAnchors::Texture shadowMap;
		FrameAnchors::Texture engineShadows;
		ScreenSpaceShadowsDetail::DepthSource depth;  // the farthest-depth pyramid's source
		RenderGraph::Frame::DeclaredTransient2D::Extent depthPyramid{};
		std::string terrain;        // Terrain Shadows' heights, by published id
		std::string cloudLayer;     // Cloud Shadows' last layer, by published id
		bool clouds = false;        // Physical Sky's cloud shadow volume and mean
		bool localShadows = false;  // Light Limit Fix's data and cache
		bool lights = false;
		bool ibl = false;
		bool probes = false;
		bool environment = false;                                        // Dynamic Cubemaps' environment

		bool operator==(const Inputs&) const = default;

		/** @brief The flags.z bits whose inputs this registration binds. */
		std::uint32_t Bound() const;
	};

	struct AtlasDeclaration
	{
		RenderGraph::Frame::Dependencies dependencies;
		RenderGraph::Frame::Texture3DDescFn desc;
		RenderGraph::Frame::Existence exists;
	};

	ViewAtmosphereVolume();
	~ViewAtmosphereVolume();

	void Setup(const AtlasDeclaration& a_atlas);

	/** @brief What KeyAt reads. */
	RenderGraph::Frame::Dependencies Dependencies() const;

	Inputs KeyAt(const RenderGraph::Frame::Inputs& a_in) const;

	/** @brief Returns the registration's depth pyramid, for RegisterResources. a_builder has this class's latch and gate. */
	std::shared_ptr<GraphResources::Texture2D> AddPasses(const Inputs& a_inputs, RenderGraph::AnchorPasses::Builder& a_builder, const GraphResources::Resource& a_luminance,
		const GraphResources::Resource& a_transmittance, const GraphResources::Resource& a_parameters);

	std::shared_ptr<const org::LatchBlock> Latch() const;

	std::shared_ptr<RenderGraph::RunGate> Gate() const;

	void RegisterResources(org::RenderGraph& a_graph, const GraphResources::Texture2D* a_depthPyramid) const;

	/** @brief At every Prepass. A change registers the client again with the next revision. */
	void Observe();

	/** @brief At the Prepass of a frame whose adopted revision runs the shared volume. */
	ViewAtmosphere::Parameters Stage();

	/** @brief In the medium client's commit. a_held is the executed registration's volume, or null. Without it or Stage, a_parameters become no medium. */
	void Commit(const Inputs* a_held, ViewAtmosphere::Parameters& a_parameters);

	/** @brief After a submitted run: the source it wrote is the next frame's history. */
	void Executed();

private:
	struct Impl;
	std::unique_ptr<Impl> impl;
};
