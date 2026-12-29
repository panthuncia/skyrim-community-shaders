#pragma once

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"

#include <span>

namespace DCLF::Features
{
	/** @brief DCLF's features in the order they install and run. Any thread; built on first call. */
	std::span<const Api::Feature> List();

	// The features that offer nothing else.
	namespace Billboards
	{
		Api::Feature Feature();
	}
	namespace GpuOcclusion
	{
		Api::Feature Feature();
	}
	namespace SwitchNodes
	{
		Api::Feature Feature();
	}
}
