#pragma once

// The one report of engine objects left undrawn: a family that refuses an object, a cap that drops geometry, a scene part nobody draws.
// Every note is counted by family and reason. The first names of each pair are logged as warnings, and under
// CS_DCLF_COVERAGE_STRICT each note is a tap error, fatal where tap errors are (CS_ORG_MISMATCH_FATAL).

#include <cstdint>
#include <string_view>

namespace SceneRenderer
{
	/**
	 * @brief Any thread. Notes that a_name, an engine object (or a part of one), is not drawn by a_family for a_reason.
	 * a_reason must be a fixed phrase without the name in it, since the counters key on it.
	 */
	void NoteDropped(std::string_view a_family, std::string_view a_reason, std::string_view a_name);

	/**
	 * @brief What came of an object that a path was given to draw. A path that returns this cannot leave an object out in silence, since
	 * the only ways to make one are to have drawn it, to say what tries it again, to say why nothing misses it, or to report it.
	 */
	class [[nodiscard]] Placement
	{
	public:
		/** @brief The path's record of it is written. */
		static Placement Drawn() { return Placement(Kind::Drawn); }
		/** @brief Not yet: a_wake, an event or a completion, brings it to the path again. */
		static Placement Waits([[maybe_unused]] std::string_view a_wake) { return Placement(Kind::Waits); }
		/** @brief Nothing misses it: a_why is that it is hidden, or that another family draws it. */
		static Placement NotMissed([[maybe_unused]] std::string_view a_why) { return Placement(Kind::NotMissed); }
		/** @brief Left out, which this reports (NoteDropped). */
		static Placement Dropped(std::string_view a_family, std::string_view a_reason, std::string_view a_name)
		{
			NoteDropped(a_family, a_reason, a_name);
			return Placement(Kind::Dropped);
		}

		bool IsDrawn() const { return kind == Kind::Drawn; }
		bool IsNotMissed() const { return kind == Kind::NotMissed; }

	private:
		enum class Kind : std::uint8_t
		{
			Drawn,
			Waits,
			NotMissed,
			Dropped
		};
		explicit Placement(Kind a_kind) :
			kind(a_kind) {}
		Kind kind;
	};

	/** @brief What becomes of objects DCLF does not take, for a log line: "is not drawn", or "are not drawn" for a_plural. */
	constexpr const char* LeftOutPhrase(bool a_plural) { return a_plural ? "are not drawn" : "is not drawn"; }

	/** @brief Any thread. Whether CS_DCLF_COVERAGE_STRICT is on. */
	bool CoverageStrict();

}
