#pragma once

#include <atomic>
#include <cstdint>

namespace RenderGraph::Frame
{
	/**
	 * @brief The hand-over of three slots between one writer and one reader, neither of which waits: the writer owns one, the reader
	 * owns one, and the third holds the newest value. The values are the user's, in an array of three. A newer value replaces one
	 * the reader has not taken.
	 */
	class TripleSlots
	{
	public:
		enum class Taken : std::uint8_t
		{
			Nothing,  // the reader already has the newest value
			Newest,
			Refused  // the newest value stays for a later take
		};

		/** @brief The slot the writer fills. Writer. */
		std::uint32_t WriteSlot() const { return writeSlot; }
		/** @brief The slot the reader reads. Its value was never written until a take returned Newest. Reader. */
		std::uint32_t ReadSlot() const { return readSlot; }

		/** @brief Hands over the write slot. a_note goes with it, for TakeIf (at most 29 bits). Writer. */
		void Publish(std::uint32_t a_note = 0) { writeSlot = latest.exchange(writeSlot | kFresh | (a_note << kNoteShift), std::memory_order_acq_rel) & kSlotMask; }

		/** @brief Moves the read slot to the newest value. Reader. */
		Taken Take()
		{
			return TakeIf([](std::uint32_t) { return true; });
		}

		/**
		 * @brief Take, when a_fits accepts the newest value's note. The writer may publish again between the test and the take, so only
		 * the tested word is taken, and the reader never looks into a slot the writer may take back. Reader.
		 */
		template <class Fits>
		Taken TakeIf(Fits&& a_fits)
		{
			std::uint32_t word = latest.load(std::memory_order_acquire);
			while (word & kFresh) {
				if (!a_fits(word >> kNoteShift))
					return Taken::Refused;
				if (latest.compare_exchange_weak(word, readSlot, std::memory_order_acq_rel, std::memory_order_acquire)) {
					readSlot = word & kSlotMask;
					return Taken::Newest;
				}
			}
			return Taken::Nothing;
		}

	private:
		// latest: a slot in bits 0-1, whether the reader has not taken it, and its note from bit 3.
		static constexpr std::uint32_t kSlotMask = 3;
		static constexpr std::uint32_t kFresh = 4;
		static constexpr std::uint32_t kNoteShift = 3;

		std::atomic<std::uint32_t> latest{ 1 };
		std::uint32_t writeSlot = 0;
		std::uint32_t readSlot = 2;
	};
}
