#pragma once

// Every switch the game knows: one table (SwitchTable.h), plus the switches DCLF's features register. Every read through
// Switches is checked against it, so a switch no one listed shows up in the log, and Release builds ignore the rows that are
// lab tests.

#include <cstdint>
#include <string_view>

namespace SwitchRegistry
{
	/** @brief What a switch is for. DCLF's startup summary groups its switches by this. DCLF's Api::SwitchKind has the same order. */
	enum class Kind : std::uint8_t
	{
		Feature,     ///< changes how the game runs or draws
		Parity,      ///< checks CS's data against the engine's
		Diagnostic,  ///< a log, a measurement, or a changed setting that narrows a fault down
		Test,        ///< for the lab: Release builds ignore it
		Other,       ///< none given; a row of the table needs one of the others
	};

	/** @brief One switch of the table. */
	struct Row
	{
		std::string_view name;
		Kind kind = Kind::Other;
		std::string_view description;
	};

	/** @brief The table's row for a_name, or null. DCLF's features' switches are not in it. */
	const Row* Find(std::string_view a_name);

	/** @brief A kind's name in lower case: feature, parity, diagnostic, test or other. */
	std::string_view KindName(Kind a_kind);

	/** @brief What the registry says about a name. */
	enum class Known
	{
		Yes,
		No,
		Unchecked,  ///< a CS_DCLF_ name that may be a DCLF feature's switch, which is not registered (yet, or DCLF did not install)
	};

	/** @brief Whether a_name is a known switch. Families read by a computed name (DXVK_, VK_, CS_GPU_COUNTERS_, CS_NVPERF_) are known by their prefix. */
	Known Check(std::string_view a_name);

	/** @brief Any thread: a switch was read by name. A name the registry does not know is logged once, so the table cannot drift unseen. */
	void NoteRead(std::string_view a_name);

	/** @brief kDataLoaded: checks the names read before DCLF's registry was complete. With DCLF off, its feature names stay unchecked. */
	void CheckPendingReads();
}
