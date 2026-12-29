
#include "SceneRenderer/Extensions/LatePoses.h"

namespace SceneRenderer::Extensions
{
	namespace
	{
		// Written only during InstallFeatures.
		std::vector<LatePoseEntry> resolvedPoses;
	}

	void ResolveLatePoses(std::span<const Api::LatePoseContribution> a_registered)
	{
		resolvedPoses.clear();
		for (const auto& contribution : a_registered)
			resolvedPoses.push_back({ std::string(contribution.name), contribution.root });
	}

	std::span<const LatePoseEntry> LatePoses() { return resolvedPoses; }
}
