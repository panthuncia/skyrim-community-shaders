#pragma once

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include <cstdint>

namespace DCLF::RoomVisibility
{
	/**
	 * @brief Main::IsRoomVisible (AE 36618) answered from DCLF's VisibleSet. Its three callers run on job threads. While DCLF runs and a set is
	 * published, the engine's function is skipped.
	 */
	void Install();
	bool Installed();
	/** @brief Before any hook is written. DCLF answers in the engine's place, so each call must be the engine's own. */
	void Preflight();
	/** @brief Main thread, at Main::Update's entry. DCLF answers from the first one on. */
	void SetLive();
	/** @brief The calls answered since the last Take, by DCLF and by the engine. */
	struct Answers
	{
		std::uint64_t dclf = 0, engine = 0;
	};
	Answers Take();
}
