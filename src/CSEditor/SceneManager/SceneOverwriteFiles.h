#pragma once

#include <filesystem>
#include <map>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

/**
 * @brief The folders and files under the preset packs' scene folders, read at once. Nothing changes after Read, so a worker can make it
 * for the render side. The entries come out of it later, as they need the game's forms.
 */
class SceneOverwriteFiles
{
public:
	/** @brief Any thread. */
	static std::shared_ptr<const SceneOverwriteFiles> Read(const std::vector<std::filesystem::path>& a_roots);

	bool Contains(const std::filesystem::path& a_directory) const { return Find(a_directory) != nullptr; }
	/** @brief The folders in a_directory, in path order. */
	const std::vector<std::filesystem::path>& Directories(const std::filesystem::path& a_directory) const;
	/** @brief The .json files in a_directory, in path order. */
	const std::vector<std::filesystem::path>& Files(const std::filesystem::path& a_directory) const;
	/** @brief The file's document. Null when it is too large or not a JSON object. */
	const nlohmann::json* Document(const std::filesystem::path& a_file) const;

private:
	struct Directory
	{
		std::vector<std::filesystem::path> directories, files;
	};

	void Add(const std::filesystem::path& a_directory);
	const Directory* Find(const std::filesystem::path& a_directory) const;

	// By Util::FileSystemPathKey, as a pack may spell a folder in another case.
	std::map<std::wstring, Directory> directories;
	std::map<std::wstring, nlohmann::json> documents;
};
