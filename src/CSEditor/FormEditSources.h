#pragma once

#include <cstring>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

/** @brief Resolves CS Editor form edit files between the user's folders and the active preset pack; the user file wins. */
namespace FormEditSources
{
	/** @brief Pack subfolder mirroring the user's form edit folders. */
	constexpr const char* kFormsSubdir = "Forms";

	/** @brief A form edit's save folder and save key. */
	using FormKey = std::pair<std::string, std::string>;
	/** @brief Ignores case, as Windows does for the files. */
	struct FormKeyLess
	{
		bool operator()(const FormKey& a_left, const FormKey& a_right) const
		{
			const int folder = _stricmp(a_left.first.c_str(), a_right.first.c_str());
			return folder ? folder < 0 : _stricmp(a_left.second.c_str(), a_right.second.c_str()) < 0;
		}
	};
	using FormKeySet = std::set<FormKey, FormKeyLess>;

	struct Document
	{
		std::string path;                       ///< Empty when there is no file.
		std::optional<nlohmann::json> content;  ///< Empty when the file could not be read.
		std::string error;                      ///< Why a file that opened was refused.
	};

	/** @brief A parsed form edit, ready to be written into a pack. */
	struct FormEdit
	{
		FormKey key;
		nlohmann::json content;
	};

	/** @brief A pack's Forms folder. */
	std::filesystem::path GetPackFormsRoot(const std::filesystem::path& packRoot);
	/** @brief A form edit file under a forms root: the user's CommunityShaders folder or a pack's Forms folder. */
	std::filesystem::path GetFilePath(const std::filesystem::path& formsRoot, const FormKey& key);

	/** @brief The keys of every form edit file under a forms root. */
	FormKeySet ScanKeys(const std::filesystem::path& formsRoot);
	/** @brief Every form edit file a pack ships. */
	std::vector<std::filesystem::path> ListPackFormFiles(const std::filesystem::path& packRoot);
	/** @brief Whether a pack ships any form edit file. */
	bool HasPackFormFiles(const std::filesystem::path& packRoot);

	// The editor's files are read together on a worker. Everything below is the render side's.

	/** @brief Starts a read. The last files stay until TakeFiles finds the new ones. */
	void RequestFiles();
	/** @brief Takes over a finished read, or asks for the first.
	 *  @return Every form whose source may have changed, or nothing while there is no news. */
	std::optional<FormKeySet> TakeFiles();
	bool HoldsDocuments();
	/** @brief For an editor that opens before a worker is done. */
	void ReadFilesNow();
	/** @brief Once the widgets have loaded them. The files' names stay. */
	void DropDocuments();
	void Reset();

	/** @brief A form's effective edit: the user's file, else the active pack's. From the held documents, else the disk. */
	Document Read(const FormKey& key);
	/** @brief From the held documents, else the disk. */
	Document ReadEditorSettings();
	/** @brief The user saved or deleted a form's file, or the editor's settings. */
	void NoteUserFile(const FormKey& key, bool exists);
	void NoteEditorSettingsSaved();

	const FormKeySet& GetPackFormKeys();
	bool HasUserFile(const FormKey& key);
	/** @brief The user's or the active pack's. */
	bool HasFormEdits();
	/** @brief The active pack's display name, falling back to its id before the catalog has discovered it. */
	std::string GetActivePackName();

	/** @brief The user's form edit keys plus the active pack's. */
	FormKeySet GetEffectiveKeys();
	/** @brief Finds and parses every effective form edit on the disk.
	 *  @return False when any source could not be read; the readable ones are still appended to @p out. */
	bool ReadEffectiveFormEdits(std::vector<FormEdit>& out);
}
