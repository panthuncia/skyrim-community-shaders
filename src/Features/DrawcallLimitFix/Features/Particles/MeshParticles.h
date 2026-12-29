#pragma once

// Mesh particle systems (NiMeshParticleSystem): each particle is a mesh, a child of one parentless node that the system's data holds. DCLF draws
// the meshes as the objects they are, under that node (GeometryRootContribution).

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"

namespace DCLF::Features::Particles::MeshParticles
{
	void Install(Api::InstallContext& a_context);
}
