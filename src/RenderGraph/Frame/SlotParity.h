#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <utility>

namespace RenderGraph::Frame
{
	/**
	* @brief The parity of every frame that runs on a_slot. A frame's slot is its number modulo the slot count, which is even, so a slot
	* always has the parity of its frames. Both count Renderer::Begin, never presents.
	*/
	constexpr std::uint32_t ParityOfSlot(std::uint32_t a_slot)
	{
		return a_slot & 1u;
	}

	/**
	* @brief One frame's description of a stage for each frame slot. Rows that pick a history follow the parity, so the slots of the two
	* parities take different descriptions. Each parity is described when a slot of it first asks. a_describe takes the parity.
	*/
	template <class Fields, class Describe>
	class SlotDescriptions
	{
	public:
		explicit SlotDescriptions(Describe a_describe) :
			describe(std::move(a_describe)) {}

		/** @brief Takes a description already made for a_slot's parity. */
		void Set(std::uint32_t a_slot, const Fields& a_fields) { made[ParityOfSlot(a_slot)] = a_fields; }

		const Fields& Of(std::uint32_t a_slot)
		{
			auto& fields = made[ParityOfSlot(a_slot)];
			if (!fields)
				fields = describe(ParityOfSlot(a_slot));
			return *fields;
		}

	private:
		Describe describe;
		std::array<std::optional<Fields>, 2> made;
	};
}
