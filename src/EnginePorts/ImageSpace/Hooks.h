#pragma once

namespace RenderGraph::Engine::ImageSpace
{
	/**
	* @brief Logs the hooks other plugins have on ImageSpace effects, which CS's versions replace, and puts CS's own back where the engine still
	* calls it. Game thread, at the first update with a loaded world, when every plugin has installed its hooks and before the world is drawn.
	*/
	void CheckOtherPluginsHooksOnce();
}
