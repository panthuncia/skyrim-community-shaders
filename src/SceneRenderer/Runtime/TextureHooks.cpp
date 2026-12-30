// Gives the game texture registry the scene graph's texture gates at static initialisation, before any texture is imported.
#include "EnginePorts/Textures/GpuTextures.h"
#include "SceneRenderer/Runtime/SceneGraph.h"

namespace SceneRenderer
{
	namespace
	{
		[[maybe_unused]] const bool textureHooksSet = [] {
			DCLF::GpuTextures::postGate = [](std::uint64_t a_texture, std::uint64_t a_revision, std::function<void()> a_run) {
				return Runtime::SceneGraph::Shared().PostTextureGate(a_texture, a_revision, std::move(a_run));
			};
			return true;
		}();
	}
}
