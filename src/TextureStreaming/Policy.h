#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>

// What decides a texture's window, as pure functions (Streamer's worker calls them; nothing here touches the engine or the GPU).
namespace TextureStreaming::Policy
{
	inline constexpr std::uint32_t kNoWindow = ~0u;
	inline constexpr std::uint32_t kAbsentSide = 32;  // Lighting takes a texture with a side of this or less as absent (skin extras, hair flow)

	/** @brief Whether a window may start at a mip: a block-compressed texture's top level has sides of whole blocks. */
	inline bool TopAllowed(std::uint32_t a_width, std::uint32_t a_height, std::uint32_t a_mip)
	{
		return std::max(a_width >> a_mip, 1u) % 4 == 0 && std::max(a_height >> a_mip, 1u) % 4 == 0;
	}

	/**
	 * @brief The base window's top: the first mip whose largest side is within a_baseSize, or the coarsest the texture allows. No side
	 * may shrink to kAbsentSide.
	 */
	inline std::uint32_t BaseTop(std::uint32_t a_width, std::uint32_t a_height, std::uint32_t a_mips, std::uint32_t a_baseSize)
	{
		std::uint32_t top = 0;
		for (std::uint32_t mip = 0; mip < a_mips; ++mip) {
			const std::uint32_t width = std::max(a_width >> mip, 1u), height = std::max(a_height >> mip, 1u);
			if (!TopAllowed(a_width, a_height, mip) || (std::min(width, height) <= kAbsentSide && std::min(a_width, a_height) > kAbsentSide))
				break;
			top = mip;
			if (std::max(width, height) <= a_baseSize)
				break;
		}
		return top;
	}

	/**
	 * @brief The window top a footprint asks for. A footprint is log2 of the UV one screen pixel covers, so it needs no texture's size: the
	 * mip that gives one texel per pixel is log2(largest side) + footprint. Rounded to the finer mip, and never coarser than a_baseTop.
	 */
	inline std::uint32_t TopForFootprint(std::uint32_t a_largestSide, float a_footprintLog2, std::uint32_t a_baseTop)
	{
		const float mip = std::log2(static_cast<float>(std::max(a_largestSide, 1u))) + a_footprintLog2;
		if (!(mip > 0.0f))
			return 0;
		return std::min(static_cast<std::uint32_t>(mip), a_baseTop);
	}

	/**
	 * @brief The footprint a distance gives an object without chunks (MeshChunks.h), assuming one UV repeat across its diameter.
	 * a_pixelsPerRadian is screen height / (2 tan(vertical fov / 2)). The object's near side counts, never closer than a tenth of its radius.
	 * a_scale above 1 asks for finer mips.
	 */
	inline float FootprintForDistance(float a_distance, float a_radius, float a_pixelsPerRadian, float a_scale)
	{
		const float radius = std::max(a_radius, 1.0f);
		const float nearSide = std::max(a_distance - radius, radius * 0.1f);
		return std::log2(nearSide / (a_pixelsPerRadian * 2.0f * radius * std::max(a_scale, 0.01f)));
	}

	/** @brief The footprint of an object seen from a_radii of its bounding radii away, with one UV repeat across its diameter. */
	inline float FootprintAtRadii(float a_radii, float a_pixelsPerRadian, float a_scale)
	{
		return std::log2(a_radii / (a_pixelsPerRadian * 2.0f * std::max(a_scale, 0.01f)));
	}

	/** @brief Whether the camera is inside a bounding sphere. The sphere then says nothing of how far the surface is. */
	inline bool InsideSphere(float a_distance, float a_radius) { return a_distance < a_radius; }

	inline constexpr std::uint32_t kSettleTicks = 1;         // an upgrade's demand holds this long first
	inline constexpr std::uint32_t kUrgentMips = 3;          // this far short of what is wanted: at once
	inline constexpr std::uint32_t kDowngradeSlackMips = 2;  // this much finer than wanted before a downgrade is considered
	inline constexpr std::uint32_t kDowngradeTicks = 20;     // and for this long (about 5 s at 4 Hz)

	// The controller. Everything else in the process comes off the shared target (Vram/Target.h) first, and what is left is the windows' allowance.
	inline constexpr float kQualityFloor = 0.10f;       // share of the budget the windows keep when the rest alone is at the target
	inline constexpr float kPullbackStep = 0.25f;       // in mips: a texture crosses a whole mip at its own point, so small steps change the total smoothly
	inline constexpr std::uint32_t kPullbackSteps = 4;  // steps a tick while over the allowance (a mip a tick)
	inline constexpr float kMaxVisibleOffset = 6.0f;    // the setting's limit: about 1/4096 of a texture's bytes
	inline constexpr float kMaxPullback = 12.0f;        // more than any texture's chain: everything at its base
	inline constexpr float kRelaxMargin = 0.95f;        // a step back must fit this share of the allowance, or it would be taken again at once
	inline constexpr std::uint32_t kRelaxTicks = 20;    // and fit for this long (about 5 s) before the first step back

	/** @brief The shared target as the windows see it, in bytes (Vram/Target.h). */
	struct Room
	{
		std::uint64_t budget = 0;   // the driver's, or a test's
		std::uint64_t aim = 0;      // where use settles
		std::uint64_t highest = 0;  // the most use may reach for the quality floor's sake
		std::uint64_t cap = 0;      // the setting's own limit, 0 without one
	};

	/**
	 * @brief What the windows may take, when everything else takes a_other. Up to the aim, and never less than the quality floor as long as
	 * that still fits under the highest share: with a scene whose render targets and geometry alone are at the target, giving up every
	 * texture would not bring use under it. The cap only lowers both.
	 */
	inline std::uint64_t Allowance(const Room& a_room, std::uint64_t a_other)
	{
		const auto left = [&](std::uint64_t a_limit) {
			const auto limit = a_room.cap ? std::min(a_room.cap, a_limit) : a_limit;
			return limit > a_other ? limit - a_other : 0;
		};
		const auto floor = static_cast<std::uint64_t>(static_cast<double>(a_room.budget) * kQualityFloor);
		return std::max(left(a_room.aim), std::min(left(a_room.highest), floor));
	}

	/** @brief How far demand is pulled back, in mips. Added to the footprint, so coarser. */
	struct Pullback
	{
		float distance = 0.0f;  // of what only distance asks for: surfaces out of view
		float visible = 0.0f;   // of what is on screen: only once every distance demand is at its base, and within the setting's offset
		std::uint32_t relaxTicks = 0;
	};

	/**
	 * @brief One tick of the controller. a_cost(distance, visible) is the bytes the windows take at that pull-back, which never rises as either
	 * does. Over a_allowance, it steps until the windows fit: distance first. Once no distance demand is left to give, what is on screen goes,
	 * by a_maxVisible mips at most: 0 loads what it asks for, however far over that is. Under the allowance, it steps back after a wait, as long
	 * as the step would still fit with a margin. The windows follow at their own pace, so it reads what they would take rather than measured
	 * VRAM, and does not wind up while they catch up.
	 */
	template <class Cost>
	void StepPullback(Pullback& a_pullback, std::uint64_t a_allowance, float a_maxVisible, const Cost& a_cost)
	{
		a_pullback.visible = std::min(a_pullback.visible, a_maxVisible);
		if (a_cost(a_pullback.distance, a_pullback.visible) > a_allowance) {
			a_pullback.relaxTicks = 0;
			// No distance demand can make it fit: no need to walk through the steps that change nothing.
			if (a_cost(kMaxPullback, a_pullback.visible) > a_allowance)
				a_pullback.distance = kMaxPullback;
			for (std::uint32_t step = 0; step < kPullbackSteps && a_cost(a_pullback.distance, a_pullback.visible) > a_allowance; ++step) {
				if (a_pullback.distance < kMaxPullback)
					a_pullback.distance += kPullbackStep;
				else if (a_pullback.visible < a_maxVisible)
					a_pullback.visible = std::min(a_pullback.visible + kPullbackStep, a_maxVisible);
				else
					break;
			}
			return;
		}
		auto next = a_pullback;
		if (next.visible > 0.0f)
			next.visible = std::max(next.visible - kPullbackStep, 0.0f);
		else if (next.distance > 0.0f)
			next.distance -= kPullbackStep;
		else
			return;
		if (static_cast<float>(a_cost(next.distance, next.visible)) > static_cast<float>(a_allowance) * kRelaxMargin) {
			a_pullback.relaxTicks = 0;
			return;
		}
		// After the wait, a step a tick: most steps back through a large pull-back change nothing.
		if (++a_pullback.relaxTicks > kRelaxTicks) {
			next.relaxTicks = a_pullback.relaxTicks;
			a_pullback = next;
		}
	}

	/**
	 * @brief Whether a window that arrives is shown. A pinned texture never goes back to a coarser one: its holders draw only with the full
	 * window, and a coarser one may have been asked for before the pin.
	 */
	inline bool Shows(bool a_pinned, std::uint32_t a_residentTop, std::uint32_t a_top)
	{
		return !a_pinned || a_residentTop == kNoWindow || a_top < a_residentTop;
	}

	enum class Action : std::uint8_t
	{
		None,
		Upgrade,
		Downgrade
	};

	/** @brief One texture's counters between ticks. */
	struct Pace
	{
		std::uint32_t upgradeTicks = 0;    // ticks the wanted window has been finer than the resident one
		std::uint32_t downgradeTicks = 0;  // ticks the resident window has been finer than wanted by the slack
	};

	/**
	 * @brief What to do this tick, given the resident top (kNoWindow before the first window) and the wanted one. Advances a_pace. A texture
	 * without a window waits for a base request: only a window's upgrade or downgrade is decided here.
	 */
	inline Action Decide(std::uint32_t a_residentTop, std::uint32_t a_wantedTop, Pace& a_pace)
	{
		if (a_residentTop == kNoWindow)
			return Action::None;
		if (a_wantedTop < a_residentTop) {
			a_pace.downgradeTicks = 0;
			const bool urgent = a_residentTop - a_wantedTop >= kUrgentMips;
			if (urgent || a_pace.upgradeTicks >= kSettleTicks) {
				a_pace.upgradeTicks = 0;
				return Action::Upgrade;
			}
			++a_pace.upgradeTicks;
			return Action::None;
		}
		a_pace.upgradeTicks = 0;
		if (a_wantedTop >= a_residentTop + kDowngradeSlackMips) {
			if (++a_pace.downgradeTicks >= kDowngradeTicks) {
				a_pace.downgradeTicks = 0;
				return Action::Downgrade;
			}
			return Action::None;
		}
		a_pace.downgradeTicks = 0;
		return Action::None;
	}

	/** @brief What failed when no window came of a load. */
	enum class LoadFailure : std::uint8_t
	{
		File,   // it could not be read. That can pass (a file another process holds), or the file is broken for good
		Window  // it was read, and the window could not be made: no memory or no descriptor slot, which come back as others let go
	};

	// The tries after which a file counts as broken, and after which nobody waits for a texture's full window any longer.
	inline constexpr std::uint32_t kMaxLoadTries = 8;
	// The ticks before the first further try of a file that counts as broken: about 8 s. The wait doubles with each try, up to kBrokenDoublings
	// times (about 4 minutes), since each try costs a read.
	inline constexpr std::uint32_t kBrokenAskAgainTicks = 32;
	inline constexpr std::uint32_t kBrokenDoublings = 5;

	/** @brief A texture's loads that failed in a row. Any thread. */
	class FailedLoads
	{
	public:
		/** @return How many there are now. */
		std::uint32_t Add(LoadFailure a_failure)
		{
			if (a_failure == LoadFailure::File)
				unreadable.fetch_add(1, std::memory_order_relaxed);
			return count.fetch_add(1, std::memory_order_acq_rel) + 1;
		}
		/** @brief A window is shown, which ends the row. Returns whether there was one. */
		bool End()
		{
			unreadable.store(0, std::memory_order_relaxed);
			return count.exchange(0, std::memory_order_acq_rel) != 0;
		}
		std::uint32_t Count() const { return count.load(std::memory_order_relaxed); }
		/** @brief The file is taken as broken, so the texture stays as it is until a try after BrokenWait works. A lack of room never comes to this. */
		bool GaveUp() const { return unreadable.load(std::memory_order_relaxed) >= kMaxLoadTries; }
		/** @brief While GaveUp: the ticks between the last try and the next. A sync tool or a scanner can hold a file longer than the quick tries last. */
		std::uint32_t BrokenWait() const
		{
			const auto tries = unreadable.load(std::memory_order_relaxed);
			return kBrokenAskAgainTicks << (std::min)(tries > kMaxLoadTries ? tries - kMaxLoadTries : 0u, kBrokenDoublings);
		}
		/** @brief Whoever waits for a window should go on with what there is. The load may still be tried again. */
		bool StopWaiting() const { return Count() >= kMaxLoadTries; }

	private:
		std::atomic<std::uint32_t> count{ 0 }, unreadable{ 0 };
	};
}
