#pragma once

#include "SceneRenderer/Api/LatePoses.h"

#include <span>
#include <string>
#include <vector>

namespace SceneRenderer::Extensions
{
	struct LatePoseEntry
	{
		std::string name;
		decltype(Api::LatePoseContribution::root) root = nullptr;
	};

	void ResolveLatePoses(std::span<const Api::LatePoseContribution> a_registered);
	std::span<const LatePoseEntry> LatePoses();
}
