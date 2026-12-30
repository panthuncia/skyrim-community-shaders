#include "SceneDepth.h"

#include "Deferred.h"
#include "Features/TerrainBlending.h"
#include "Globals.h"

namespace SceneDepth
{
	namespace
	{
		std::string_view noted;
	}

	std::string_view Id()
	{
		const bool finished = globals::deferred && globals::deferred->sceneDepthFinal;
		return !finished && globals::features::terrainBlending.BlendsDepth() && TerrainBlendingPasses::Get().Holds() ? TerrainBlendingPasses::kBlendedDepth16Id : kDepthCopyId;
	}

	void Note()
	{
		noted = Id();
	}

	std::string_view NotedId()
	{
		return noted;
	}
}
