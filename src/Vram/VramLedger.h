#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

/** @brief VRAM attribution: every byte of the process's device memory by owner path, reconciled against what the driver reports per heap, so
*  that unclaimed memory shows up as a residual. */
namespace Vram
{
	enum RowFlags : std::uint32_t
	{
		kRowAliased = 1u << 0,       // placed in an aliasing pool, whose own row counts the bytes
		kRowNotCounted = 1u << 1,    // shown, but counted elsewhere: left out of totals
		kRowUnattributed = 1u << 3,
		kRowInternal = 1u << 4,  // ORG's alias pools
	};

	struct Row
	{
		std::string name;
		std::string owner;     // '/' nests: "CS/ScreenSpaceGI"
		std::string type;      // "Texture", "Buffer"
		std::string source;
		std::string category;  // the widget's category view
		std::string detail;
		std::uint64_t bytes = 0;
		std::uint64_t uid = 0;  // ORG resource ID
		std::uint32_t flags = 0;
		bool deviceLocal = true;
		std::uint32_t heapIndex = ~0u;  // ~0u where unknown
	};

	struct Heap
	{
		std::uint32_t index = 0;
		bool deviceLocal = false;
		bool hasBudget = false;
		std::uint64_t size = 0;
		std::uint64_t usage = 0;  // process-wide
		std::uint64_t budget = 0;
		std::uint64_t attributed = 0;  // ORG's device rows go to the largest device-local heap, its others to system memory
		bool usageAtBudget = false;    // AMD clamps it there: the real usage may be higher
	};

	enum class Kind : std::uint8_t
	{
		Total,
		Attributed,
		Residual,
		Opaque
	};

	struct Line
	{
		std::string label;
		std::uint64_t bytes = 0;
		Kind kind = Kind::Attributed;
		int depth = 0;
		std::string note;
	};

	struct Snapshot
	{
		std::vector<Row> rows;
		std::vector<Heap> heaps;
		std::vector<Line> reconciliation;          // device-local heaps
		std::vector<Line> nonLocalReconciliation;  // the others
	};

	/** @brief Refreshed when older than a_maxAgeSeconds. Render thread. */
	Snapshot Current(double a_maxAgeSeconds = 0.5);

	/** @brief The snapshot, plus what keeps memory alive: every engine texture with its age and holder counts, a histogram of those counts,
	*  and the replaced graph versions something still holds. Render thread. */
	std::string JsonText();

	/** @brief Writes CommunityShaders-VRAM-<ms>.json under a_directory. Empty on failure. Render thread. */
	std::filesystem::path WriteJson(const std::filesystem::path& a_directory);

	/** @brief The process's device-local usage as the driver reports it. 0 when unknown. Any thread. */
	std::uint64_t DeviceLocalUsage();
}
