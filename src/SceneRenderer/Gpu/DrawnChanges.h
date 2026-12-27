#pragma once

#include "SceneRenderer/Runtime/KeptState.h"

#include <cstdint>
#include <vector>

namespace SceneRenderer
{
	struct BindlessPlacement;

	/**
	 * @brief Which of the placements that the draws read an upload changed last, for who keeps something made from them.
	 *
	 * It is filled from the journal the uploads send the rows by, so no writer can be missing: a row that is not marked there does not
	 * reach the GPU either. A row past the end of the GPU's buffer counts as changed until a larger buffer holds it.
	 */
	class DrawnChanges
	{
	public:
		/** @brief The upload these are of. They count up from 1. */
		std::uint64_t Upload() const { return upload; }

		/** @brief Whether an upload after a_upload changed the slot's placement. */
		bool PlacementSince(std::uint32_t a_slot, std::uint64_t a_upload) const;
		/** @brief A slot's placement as the render draws it, but for late poses. Null when there is none. */
		const BindlessPlacement* Placement(std::uint32_t a_slot) const;

	private:
		friend class FrameValues;
		void Mark(std::uint64_t a_first, std::uint64_t a_count);

		std::uint64_t upload = 0;
		std::vector<std::uint32_t> changed;  // by slot: the last upload that changed it
		std::uint64_t held = 0;              // rows the GPU's buffers have
		std::uint64_t all = ~0ull;           // the last upload that may have changed any
		std::uint64_t journal = 0;           // the content epoch the last upload saw. 0: none
		org::async::KeptElements<BindlessPlacement> rows;
	};
}
