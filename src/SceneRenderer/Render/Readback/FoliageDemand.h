#pragma once

// Features include this header directly, so it must stay self-contained.

#include "SceneRenderer/Render/Readback/Readbacks.h"
#include "SceneRenderer/Render/Resources/FoliageLayout.h"
#include "SceneRenderer/Render/Resources/TableSizes.h"

#include <Render/RunReadback.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>

namespace org
{
	class Buffer;
	class RenderPass;
}

namespace SceneRenderer::Draws
{
	/**
	 * @brief The pose groups the scene's set must hold, read back without a wait. The depth phases also count the groups that found no room,
	 * so one frame's count gives the whole demand.
	 */
	class FoliageDemand
	{
	public:
		FoliageDemand();

		/** @brief Runs after the depth phases counted. */
		static std::shared_ptr<org::RenderPass> MakePass(const std::shared_ptr<FoliageDemand>& a_demand, const std::shared_ptr<org::Buffer>& a_counts);

		/**
		 * @brief Render thread, in the colour epoch's commit. Takes the count of the run's last execution, which has retired, then notes this
		 * one's stamp. A run that copied nothing leaves another stamp in its region and is not read.
		 */
		void Commit(const org::RunRef& a_run, std::uint32_t a_stamp);

		/** @brief Any thread. The snapshot builder looks again when they move (VolatileInputs). */
		std::uint32_t Groups() const { return groups.load(std::memory_order_relaxed); }

	private:
		std::shared_ptr<org::RunReadback> readback;
		// Render thread.
		std::array<std::uint32_t, kReadbackRanges> stamps{};
		std::array<bool, kReadbackRanges> stamped{};
		TableSizes::PoseDemand demand;
		std::atomic<std::uint32_t> groups{ TableSizes::kPoseGroupStep };
	};
}
