#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

/**
* @brief When the memory of an upscaler that was switched off can be freed: once the GPU has finished its last evaluate.
*
* The render thread holds a Use of the upscaler the frame runs, and every evaluate holds the same one until the GPU is done with its command
* list. So the last holder of a Use lets go only after the last evaluate. The upscaler can be chosen again before that, or while its memory is
* being freed, so Free looks at what was recorded since.
*
* It knows nothing of Streamline, so that the tests build it alone.
*/
class UpscalerMemory
{
public:
	enum class Kind : std::uint8_t
	{
		DLSS,
		FSR,
		XeSS,
		Count
	};

private:
	struct Slot
	{
		std::mutex recording;                   // held around an evaluate's recording and around the free
		std::uint64_t recorded = 0;             // the newest use that recorded an evaluate since the last free, under the mutex
		std::atomic<std::uint64_t> ended{ 0 };  // the newest use that ended since TakeEnded last looked
	};

public:
	/** @brief One stretch of frames that run an upscaler. */
	class Use
	{
	public:
		Use(Slot& a_slot, std::uint64_t a_serial) :
			slot(a_slot), serial(a_serial) {}
		~Use()
		{
			auto seen = slot.ended.load(std::memory_order_relaxed);
			while (seen < serial && !slot.ended.compare_exchange_weak(seen, serial, std::memory_order_acq_rel, std::memory_order_relaxed)) {}
		}
		Use(const Use&) = delete;
		Use& operator=(const Use&) = delete;

		/** @brief Records an evaluate with a_record and returns its result. Any thread that holds the use. */
		template <class F>
		auto Record(F&& a_record) const
		{
			const std::scoped_lock lock(slot.recording);
			slot.recorded = (std::max)(slot.recorded, serial);
			return std::forward<F>(a_record)();
		}

	private:
		Slot& slot;
		const std::uint64_t serial;
	};

	/** @brief Render thread. The use an evaluate made now belongs to. One that still has evaluates in flight goes on. */
	std::shared_ptr<const Use> Hold(Kind a_kind)
	{
		KeepOnly(a_kind);
		if (!current) {
			auto& last = lastUse[Index(a_kind)];
			current = last.lock();
			if (!current)
				last = current = std::make_shared<const Use>(slots[Index(a_kind)], ++serials);
			currentKind = a_kind;
		}
		return current;
	}

	/** @brief Render thread. The frame runs a_kind, or no upscaler: lets go of another one's use. */
	void KeepOnly(std::optional<Kind> a_kind)
	{
		if (current && currentKind != a_kind)
			current.reset();
	}

	/** @brief Render thread. Calls a_free(kind, use) for each upscaler with a use that ended since the last call, for Free. */
	template <class F>
	void TakeEnded(F&& a_free)
	{
		for (std::size_t i = 0; i < slots.size(); ++i)
			if (const auto use = slots[i].ended.exchange(0, std::memory_order_acq_rel))
				a_free(static_cast<Kind>(i), use);
	}

	/**
	* @brief Any thread. Runs a_release, unless a newer use has recorded an evaluate: the memory is that one's now. Waits for an evaluate of
	* the same upscaler that is being recorded. Returns whether it ran.
	*/
	template <class F>
	bool Free(Kind a_kind, std::uint64_t a_use, F&& a_release)
	{
		auto& slot = slots[Index(a_kind)];
		const std::scoped_lock lock(slot.recording);
		if (slot.recorded == 0 || slot.recorded > a_use)
			return false;
		slot.recorded = 0;
		std::forward<F>(a_release)();
		return true;
	}

private:
	static constexpr std::size_t Index(Kind a_kind) { return static_cast<std::size_t>(a_kind); }

	std::array<Slot, static_cast<std::size_t>(Kind::Count)> slots;
	// The render thread's alone.
	std::array<std::weak_ptr<const Use>, static_cast<std::size_t>(Kind::Count)> lastUse;
	std::shared_ptr<const Use> current;
	std::optional<Kind> currentKind;
	std::uint64_t serials = 0;
};
