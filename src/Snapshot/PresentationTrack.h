#pragma once

#include "Snapshot/PresentationClock.h"
#include "Snapshot/Presented.h"

#include <cstdint>
#include <span>
#include <vector>

namespace Snapshot
{
	/**
	* @brief Keyed values blended to presentation time on the render side: Light Limit Fix's captured lights, Grass Collision's bodies.
	* Each key is a Snapshot::Presented. The rules are those of DCLF's rows (FrameValues' BlendDrawn), so a light or a body and the row it
	* rides on blend with the same pair and alpha. Render owner.
	* - A point that moved more than 1024 units between two samples, a changed width or clock, or a time going back starts the key again
	*   from the new sample.
	* - An epoch change (a cut, a teleport, a load, a pause) keeps only each key's newest sample.
	* - With Motion Interpolation off (Frame::enabled false) nothing is held.
	*/
	class PresentationTrack
	{
	public:
		using Clock = PresentationClock::Clock;

		/** @brief Once a render or more, before Evaluate and after the frame camera's take. */
		void BeginRender(const PresentationClock::Frame& a_frame);

		/** @brief Starts the samples of capture a_id. False when they were fed already or interpolation is off: the caller skips feeding. */
		bool BeginFeed(std::uint64_t a_id);
		/**
		* @brief A sample at a_time (source seconds; 0 means unknown, and the key leaves). a_stride is the floats a point: each point's first
		* three are a position, for the jump test.
		*/
		void Feed(std::uint64_t a_key, Clock a_clock, double a_time, std::span<const float> a_value, std::uint32_t a_stride = 3);
		/** @brief Keys not fed since BeginFeed leave. */
		void EndFeed();

		/** @brief a_key's value at this render's presentation time. False when nothing is blended: the caller keeps its newest value. */
		bool Evaluate(std::uint64_t a_key, std::span<float> a_out);

		void Clear();

		/** @brief For a stats line. */
		std::size_t Size() const { return entries.size(); }

	private:
		struct Traits
		{
			std::uint32_t stride = 3;
			static void Lerp(const std::vector<float>& a_a, const std::vector<float>& a_b, float a_t, std::vector<float>& a_out);
			bool Discontinuous(const std::vector<float>& a_a, const std::vector<float>& a_b) const;
		};
		struct Entry
		{
			Clock clock = Clock::Main;
			std::uint32_t width = 0;
			std::uint64_t fed = 0;  // the sample set that last fed it
			Presented<std::vector<float>, Traits> samples;
		};

		ankerl::unordered_dense::map<std::uint64_t, Entry> entries;
		PresentationClock::Frame frame{};
		std::uint64_t epoch = 0;
		std::uint64_t lastSet = 0, sets = 0;
		bool feeding = false;
		std::vector<float> scratch;
	};
}
