#pragma once

// The local shadow lights' casters across view batch sets: which objects' shadow draws changed from one set to the next. For
// Gpu/ShadowEvents.h, and nothing without it. Builder thread only.

#include "SceneRenderer/Gpu/ShadowEvents.h"
#include "SceneRenderer/Render/Snapshot/ViewBatches.h"

#include <cstdint>
#include <memory>

namespace SceneRenderer::Draws::detail
{
	class ShadowCasters
	{
	public:
		ShadowCasters();
		~ShadowCasters();
		ShadowCasters(const ShadowCasters&) = delete;
		ShadowCasters& operator=(const ShadowCasters&) = delete;

		/** @brief Posts what a_in changed, and returns the serial of its casters. Two sets with the same casters have the same serial. */
		std::uint64_t Update(const ViewBatchInputs& a_in);

	private:
		struct State;
		std::unique_ptr<State> state;
	};
}
