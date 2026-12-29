#pragma once

// The engine point whose DCLF work the render thread is in. Each point wraps that work in a TriggerScope, and revision submission
// compares it with its epoch's trigger. Render thread only.

#include "SceneRenderer/Api/Epochs.h"

#include <cstdint>
#include <utility>

namespace SceneRenderer::Extensions
{
	inline constexpr std::uint32_t kNoTrigger = ~0u;

	namespace Detail
	{
		inline std::uint32_t activeTrigger = kNoTrigger;
	}

	inline std::uint32_t ActiveTrigger() { return Detail::activeTrigger; }

	class TriggerScope
	{
	public:
		explicit TriggerScope(Api::TriggerId a_trigger) :
			saved(std::exchange(Detail::activeTrigger, a_trigger.index)) {}
		~TriggerScope() { Detail::activeTrigger = saved; }
		TriggerScope(const TriggerScope&) = delete;
		TriggerScope& operator=(const TriggerScope&) = delete;

	private:
		std::uint32_t saved;
	};
}
