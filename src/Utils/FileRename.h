#pragma once

#include <filesystem>
#include <system_error>

namespace Util
{
	/**
	 * @brief Renames a_from onto a_to (replacing it), one rename at a time. Every rename the plugin makes goes through here.
	 *
	 * Mod Organizer's usvfs, which redirects Data/, sometimes faults in its MoveFileExW hook. So under it the target is opened through usvfs,
	 * which records it and gives its real path, and a_from is renamed onto that path by handle. Between the two a new target is an empty
	 * file, which every cache's load rejects.
	 */
	void RenameSerialized(const std::filesystem::path& a_from, const std::filesystem::path& a_to, std::error_code& a_ec);

	/** @brief True when Mod Organizer's usvfs is loaded in the process, so file access under Data/ is redirected. */
	bool UnderUsvfs();
}
