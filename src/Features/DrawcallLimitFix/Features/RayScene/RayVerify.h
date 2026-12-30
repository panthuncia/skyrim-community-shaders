#pragma once

// The ray scene's checks (CS_DCLF_RAY_SCENE_VERIFY=1).

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"
#include "SceneRenderer/Extensions/Commits.h"

#include <cstdint>
#include <string>

namespace DCLF::Features::RayScene
{
	/** @brief Install. The census logs what the scene would put in the acceleration structures. */
	void RegisterCensus(Api::InstallContext& a_context);
	/** @brief Render thread. Asks the next depth commit to log a census of its tables. */
	void AskCensus();
	bool CensusAnswered();

	/** @brief Install. Only with the checks on. */
	void RegisterAgreement(Api::InstallContext& a_context);
	/** @brief Render thread. A test command's kind of check, with an optional ":<least share in percent>". */
	bool AskVerify(const std::string& a_arg, std::string& a_error);
	bool VerifyAnswered();

	/** @brief The rays through the 8x8 tiles' centres in the last agreement run. Render thread. */
	struct TileHits
	{
		std::uint32_t rays = 0, hits = 0;
	};
	TileHits LastTileHits();
}
