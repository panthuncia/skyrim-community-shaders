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

	/** @brief What becomes of objects DCLF does not take, for a log line: "is not drawn", or "are not drawn" for a_plural. */
	constexpr const char* LeftOutPhrase(bool a_plural) { return a_plural ? "are not drawn" : "is not drawn"; }

	/** @brief Any thread. Whether CS_DCLF_COVERAGE_STRICT is on. */
	bool CoverageStrict();

}
