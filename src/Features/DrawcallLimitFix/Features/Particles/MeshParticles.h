#pragma once

// Mesh particle systems (NiMeshParticleSystem): each particle is a mesh, a child of one node that the system's data holds. The node has no
// parent. The system's update puts its own placement on it, and its modifiers place, add and remove the meshes. DCLF draws the meshes as
// the objects they are, under that node (GeometryRootContribution). The system itself has nothing to draw.

namespace SceneRenderer::Api
{
	class InstallContext;
}

namespace DCLF::Features::Particles::MeshParticles
{
	/** @brief Registers the node of the systems' meshes and hooks the systems' updates. */
	void Install(Api::InstallContext& a_context);
}
