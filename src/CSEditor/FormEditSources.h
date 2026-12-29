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
	/** @brief Orders keys without regard to case, as Windows finds their files. */
	struct FormKeyLess
	{
		bool operator()(const FormKey& a_left, const FormKey& a_right) const
		{
			const int folder = _stricmp(a_left.first.c_str(), a_right.first.c_str());
			return folder ? folder < 0 : _stricmp(a_left.second.c_str(), a_right.second.c_str()) < 0;
		}
	};
	using FormKeySet = std::set<FormKey, FormKeyLess>;

	/** @brief One file as it was read. */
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

	// The editor's files are read together on a worker. The render side asks for them, takes them over once a frame, and keeps their
	// names. What is below belongs to the render side.

	/** @brief Reads every effective form edit and the editor's settings again. The last ones stay until TakeFiles finds the new ones. */
	void RequestFiles();
	/** @brief Takes over what a worker read. Asks for the first read.
	 *  @return The previous and new pack keys combined, every form whose source may have changed, or nothing while there is no news. */
	std::optional<FormKeySet> TakeFiles();
	/** @brief Whether the documents of a finished read are held. */
	bool HoldsDocuments();
	/** @brief Reads the files here and now, for an editor that opens before a worker is done. */
	void ReadFilesNow();
	/** @brief Lets the documents go once the widgets have loaded them. Their names stay. */
	void DropDocuments();
	/** @brief Forgets everything read. */
	void Reset();

	/** @brief A form's effective edit: the user's file, else the active pack's. From the held documents, or else from the disk. */
	Document Read(const FormKey& key);
	/** @brief The editor's settings file. From the held documents, or else from the disk. */
	Document ReadEditorSettings();
	/** @brief The user saved or deleted a form's file, or the editor's settings. */
	void NoteUserFile(const FormKey& key, bool exists);
	void NoteEditorSettingsSaved();

	/** @brief The active pack's form edit keys. */
	const FormKeySet& GetPackFormKeys();
	/** @brief Whether the user has a file for the form. */
	bool HasUserFile(const FormKey& key);
	/** @brief Whether the user or the active pack has any form edit. */
	bool HasFormEdits();
	/** @brief The active pack's display name, falling back to its id before the catalog has discovered it. */
	std::string GetActivePackName();

	/** @brief The user's form edit keys plus the active pack's. */
	FormKeySet GetEffectiveKeys();
	/** @brief Finds and parses every effective form edit on the disk.
	 *  @return False when any source could not be read; the readable ones are still appended to @p out. */
	bool ReadEffectiveFormEdits(std::vector<FormEdit>& out);
}
