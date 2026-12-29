#pragma once

#include "SceneRenderer/Api/LatePoses.h"

#include <span>
#include <string>
#include <vector>

namespace SceneRenderer::Extensions
{

	std::span<const Api::LatePoseContribution> LatePoses();
}
