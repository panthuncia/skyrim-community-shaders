#include "FormEditSources.h"

#include "EditorWindow.h"
#include "Presets/UnifiedPresetCatalog.h"
#include "SceneManager/SceneSettingsInternal.h"
#include "Utils/FileLane.h"
#include "Utils/FileSystem.h"
#include "Widget.h"

#include <functional>
#include <map>
#include <optional>

namespace FormEditSources
{
	namespace
	{
		/** @brief Everything one read finds. */
		struct Files
		{
			FormKeySet userKeys, packKeys;
			std::map<FormKey, Document, FormKeyLess> documents;  // the effective edits
			Document editorSettings;
		};

		/** @brief Where the files are, copied for the worker. */
		struct Paths
		{
			std::filesystem::path userRoot;
			std::vector<std::filesystem::path> packRoots;
			std::filesystem::path editorSettings;
		};

		// Render side.
		Files files;
		Util::FileRead<Files> pending;
		bool requested = false;
		bool documentsHeld = false;

		/** @brief Visits each .json file in every save folder under @p formsRoot. */
		void ForEachFormFile(const std::filesystem::path& formsRoot,
			const std::function<void(std::string_view folder, const std::filesystem::path& file)>& visit)
		{
			for (const auto folder : Widget::kSaveFolderNames) {
				const auto directory = formsRoot / std::filesystem::path(folder);
				std::error_code ec;
				if (!std::filesystem::is_directory(directory, ec))
					continue;
				for (const auto& file : SceneSettingsInternal::GetSortedJsonFiles(directory, "form edit files"))
					visit(folder, file);
			}
		}

		Paths CurrentPaths()
		{
			return { Util::PathHelpers::GetCommunityShaderPath(), UnifiedPresetCatalog::GetSingleton().GetActivePackRoots(), EditorWindow::GetSettingsPath() };
		}

		FormKeySet ScanPacks(const Paths& a_paths)
		{
			FormKeySet keys;
			for (const auto& root : a_paths.packRoots)
				keys.merge(ScanKeys(GetPackFormsRoot(root)));
			return keys;
		}

		/** @brief The user file when it exists, else the first active pack's file, else an empty path. */
		std::filesystem::path ResolveFile(const Paths& a_paths, const FormKey& a_key)
		{
			std::error_code ec;
			if (auto userFile = GetFilePath(a_paths.userRoot, a_key); std::filesystem::exists(userFile, ec))
				return userFile;
			for (const auto& root : a_paths.packRoots) {
				auto path = GetFilePath(GetPackFormsRoot(root), a_key);
				if (std::filesystem::is_regular_file(path, ec))
					return path;
			}
			return {};
		}

		/** @brief a_path's document. An empty path or a missing file gives an empty one. */
		Document ReadDocument(const std::filesystem::path& a_path, std::string_view a_context)
		{
			Document document;
			std::error_code ec;
			if (a_path.empty() || !std::filesystem::exists(a_path, ec))
				return document;
			document.path = Util::PathHelpers::ToUtf8(a_path);
			document.content = Util::FileHelpers::ReadJsonFile(a_path, a_context, 0, &document.error);
			return document;
		}

		/** @brief Worker, or the render side when it cannot wait. */
		Files ReadAll(const Paths& a_paths)
		{
			Files read;
			read.userKeys = ScanKeys(a_paths.userRoot);
			read.packKeys = ScanPacks(a_paths);
			for (const auto* keys : { &read.userKeys, &read.packKeys })
				for (const auto& key : *keys)
					if (!read.documents.contains(key))
						read.documents.emplace(key, ReadDocument(ResolveFile(a_paths, key), "editor widget settings"));
			read.editorSettings = ReadDocument(a_paths.editorSettings, "editor settings");
			return read;
		}

		FormKeySet Adopt(Files&& a_read)
		{
			auto changed = files.packKeys;
			files = std::move(a_read);
			documentsHeld = true;
			changed.insert(files.packKeys.begin(), files.packKeys.end());
			return changed;
		}
	}

	std::filesystem::path GetPackFormsRoot(const std::filesystem::path& packRoot)
	{
		return packRoot / kFormsSubdir;
	}

	std::filesystem::path GetFilePath(const std::filesystem::path& formsRoot, const FormKey& key)
	{
		return formsRoot / key.first / (key.second + ".json");
	}

	FormKeySet ScanKeys(const std::filesystem::path& formsRoot)
	{
		FormKeySet keys;
		ForEachFormFile(formsRoot, [&](std::string_view folder, const std::filesystem::path& file) {
			keys.emplace(std::string(folder), Util::PathHelpers::ToUtf8(file.stem()));
		});
		return keys;
	}

	std::vector<std::filesystem::path> ListPackFormFiles(const std::filesystem::path& packRoot)
	{
		std::vector<std::filesystem::path> files;
		ForEachFormFile(GetPackFormsRoot(packRoot), [&](std::string_view, const std::filesystem::path& file) {
			files.push_back(file);
		});
		return files;
	}

	bool HasPackFormFiles(const std::filesystem::path& packRoot)
	{
		return !ScanKeys(GetPackFormsRoot(packRoot)).empty();
	}

	void RequestFiles()
	{
		static auto* lane = new Util::FileLane("CS Editor files");
		requested = true;
		pending.Start(*lane, [paths = CurrentPaths()] { return ReadAll(paths); });
	}

	std::optional<FormKeySet> TakeFiles()
	{
		if (!requested)
			RequestFiles();
		auto read = pending.Take();
		if (!read)
			return std::nullopt;
		return Adopt(std::move(*read));
	}

	bool HoldsDocuments() { return documentsHeld; }

	void ReadFilesNow()
	{
		requested = true;
		pending.Cancel();
		Adopt(ReadAll(CurrentPaths()));
	}

	void DropDocuments()
	{
		files.documents.clear();
		files.editorSettings = {};
		documentsHeld = false;
	}

	void Reset()
	{
		pending.Cancel();
		files = {};
		documentsHeld = false;
		requested = false;
	}

	Document Read(const FormKey& key)
	{
		if (documentsHeld) {
			const auto found = files.documents.find(key);
			return found != files.documents.end() ? found->second : Document{};
		}
		return ReadDocument(ResolveFile(CurrentPaths(), key), "editor widget settings");
	}

	Document ReadEditorSettings()
	{
		return documentsHeld ? files.editorSettings : ReadDocument(EditorWindow::GetSettingsPath(), "editor settings");
	}

	void NoteUserFile(const FormKey& key, bool exists)
	{
		if (exists)
			files.userKeys.insert(key);
		else
			files.userKeys.erase(key);
		NoteEditorSettingsSaved();
	}

	void NoteEditorSettingsSaved()
	{
		// What a worker read, or is reading, may be older than the file.
		if (pending.Pending() || documentsHeld) {
			DropDocuments();
			RequestFiles();
		}
	}

	const FormKeySet& GetPackFormKeys() { return files.packKeys; }

	bool HasUserFile(const FormKey& key) { return files.userKeys.contains(key); }

	bool HasFormEdits() { return !files.userKeys.empty() || !files.packKeys.empty(); }

	std::string GetActivePackName()
	{
		const auto& catalog = UnifiedPresetCatalog::GetSingleton();
		const auto* pack = catalog.FindPack(catalog.GetActivePackId());
		return pack ? pack->name : catalog.GetActivePackId();
	}

	FormKeySet GetEffectiveKeys()
	{
		auto keys = files.userKeys;
		keys.insert(files.packKeys.begin(), files.packKeys.end());
		return keys;
	}

	bool ReadEffectiveFormEdits(std::vector<FormEdit>& out)
	{
		bool readAll = true;
		const auto paths = CurrentPaths();
		auto keys = ScanKeys(paths.userRoot);
		keys.merge(ScanPacks(paths));
		for (const auto& key : keys) {
			const auto path = ResolveFile(paths, key);
			if (auto edit = Util::FileHelpers::ReadJsonFile(path, "form edit"))
				out.push_back({ key, std::move(*edit) });
			else
				readAll = false;
		}
		return readAll;
	}
}
