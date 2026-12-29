#pragma once

/**
* @brief The engine's own clears and main depth copies as graph passes. Each view the engine clears is one pass, declared at Setup. The
* engine's call only opens the pass's run gate and stages its colour, and the clear runs in the graph that writes the target first after it.
*
* Unknown views, integer formats and clear values other than depth 1 and stencil 0 go to the native context or are tap errors.
*/
namespace RenderGraph::Engine::Skeleton
{
	void Install();

	/** @brief At State::Setup, once the graph is up and the engine's targets moved. */
	void Setup();

	/** @brief At each Renderer::Begin. A clear or copy still waiting for its host from the last frame is a tap error and is dropped. */
	void BeginFrame();

	/** @brief Main::RenderShadowMaps returned this frame. A main depth copy before it is the reflection cubemap's render's. Render owner. */
	void ShadowMapsReturned();

	/** @brief Deferred::DeferredPasses: the finished opaque depth into kPOST_ZPREPASS_COPY. False when the skeleton could not take it. */
	bool CopyPostZPrepassDepth();

	/** @brief Open while Main::RenderDepth runs. A menu's 3D scene clears the main depth too, and only the clear made in this scope is the Z-prepass's. */
	class DepthPassScope
	{
	public:
		DepthPassScope();
		~DepthPassScope();
		DepthPassScope(const DepthPassScope&) = delete;
		DepthPassScope& operator=(const DepthPassScope&) = delete;
	};

	// For CS's RenderWorld driver: each goes where the engine's call would have gone. False when the skeleton could not take it. Render owner.

	/** @brief A colour target's clear, as a state flush clears a target bound with SRTM_CLEAR. */
	bool ClearColour(RE::RENDER_TARGET a_target, const float a_colour[4]);

	/** @brief Clears to depth 1 and stencil 0 with D3D11 clear flags, as Renderer::ClearDepthStencil does. */
	bool ClearDepth(RE::RENDER_TARGET_DEPTHSTENCIL a_target, std::uint32_t a_flags);

	/** @brief kMAIN into its copy, as SetRenderTarget's force-copy restore (SRTM_FORCE_COPY_RESTORE) of kMAIN makes it. */
	bool CopyMain();

	/** @brief CS's RenderDepth driver: the main depth into kPOST_ZPREPASS_COPY, as Main::RenderDepth's last act copies it. */
	bool CopyDepthPassDepth();
}
