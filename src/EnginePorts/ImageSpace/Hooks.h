#pragma once

namespace RenderGraph::Engine::ImageSpace
{
	/**
	* @brief Logs the hooks other plugins have on ImageSpace effects, which CS's versions replace, and puts CS's own back where the engine still
	* calls it. Render owner, at the first world frame's post chain, when every plugin has installed its hooks.
	*/
	void CheckOtherPluginsHooksOnce();
}
