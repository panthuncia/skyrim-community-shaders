#pragma once

// The startup step's pipeline keys: the local manifest of keys that sessions built, and a shipped copy.
//
// A line is <tag>\t<identity words> | <input words>, in decimal. The pipeline lane decodes the words (DrawPipelines::Impl), and lines that
// don't parse are skipped. The first line names the version the file was written for: PipelineKeyLayout() for a manifest, plus the
// shader sources and the driver for the unbuildable list. A file of another version is ignored and written anew.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace SceneRenderer
{
	using PipelineWords = std::vector<std::uint32_t>;

	/** @brief Inputs by tag and identity. */
	using PipelineManifestLines = std::map<std::string, std::map<PipelineWords, PipelineWords>>;

	// The tags. A main key's is "lighting" or its program family's key name.
	inline constexpr std::string_view kShadowPipelineTag = "shadow";
	inline constexpr std::string_view kForwardPipelineTag = "forward";
	inline constexpr std::string_view kRefractionPipelineTag = "refraction";
	inline constexpr std::string_view kDrawFamilyPipelineTagPrefix = "draw-family-";
	inline constexpr std::string_view kDeferredPipelineTagPrefix = "deferred-";

	/** @brief Lighting or a program family. */
	inline bool IsMainPipelineTag(std::string_view a_tag)
	{
		return a_tag != kShadowPipelineTag && a_tag != kForwardPipelineTag && a_tag != kRefractionPipelineTag && !a_tag.starts_with(kDrawFamilyPipelineTagPrefix) &&
		       !a_tag.starts_with(kDeferredPipelineTagPrefix);
	}

	// The key (VS, PS, raster, pass, layout low and high, runtime VS and PS), the main targets (count, 8 formats, depth) and the winding.
	inline constexpr std::size_t kMainManifestKeyWords = 8;
	inline constexpr std::size_t kMainManifestIdentityWords = kMainManifestKeyWords + 10 + 1;
	// The state bits, depth bias (3), alpha to coverage, independent blend, attachments, then 8 per attachment.
	inline constexpr std::size_t kManifestAttachmentWords = 8;
	inline constexpr std::size_t kManifestStateWords = 1 + 6 + 8 * kManifestAttachmentWords;
	// The key without its view state (technique, raster, layout low and high), the shadow map format and the rasterizer state (6).
	inline constexpr std::size_t kShadowManifestIdentityWords = 4 + 1 + 6;
	// The key (VS, PS, flags, runtime VS and PS), its view's targets (colour, depth, colour 2) and the winding.
	inline constexpr std::size_t kForwardManifestIdentityWords = 5 + 3 + 1;

	/** @brief A hash of what the words of every line mean, so a file written with other meanings is not read. */
	std::uint64_t PipelineKeyLayout();

	/** @brief So a broken file cannot make startup build without bound. */
	inline constexpr std::size_t kMaxPipelineKeysPerTag = 4096;

	/** @brief The keys of every source. The first source to give a key supplies its inputs. */
	class PipelineKeySet
	{
	public:
		/** @brief False when the identity is already in or its tag is full. */
		bool Add(const std::string& a_tag, const PipelineWords& a_identity, const PipelineWords& a_inputs);
		/** @brief Adds a guess. If its build fails it is listed as unbuildable instead of logged. If not, it joins the manifest once play asks for it. */
		bool AddExpanded(const std::string& a_tag, const PipelineWords& a_identity, const PipelineWords& a_inputs);
		bool IsExpanded(const std::string& a_tag, const PipelineWords& a_identity) const { return expanded.contains({ a_tag, a_identity }); }
		bool Contains(const std::string& a_tag, const PipelineWords& a_identity) const;

		const PipelineManifestLines& Lines() const { return lines; }
		std::size_t Size() const { return size; }

		/** @brief Each source's name and the lines it added. */
		const std::vector<std::pair<std::string, std::size_t>>& Sources() const { return sources; }
		void NoteSource(std::string_view a_name, std::size_t a_added) { sources.emplace_back(std::string(a_name), a_added); }

	private:
		PipelineManifestLines lines;
		std::size_t size = 0;
		std::vector<std::pair<std::string, std::size_t>> sources;
		std::set<std::pair<std::string, PipelineWords>> expanded;
	};

	/** @brief Sources run in order, and each sees what the earlier ones added. */
	class PipelineKeySource
	{
	public:
		virtual ~PipelineKeySource() = default;
		virtual std::string_view Name() const = 0;
		virtual void Collect(PipelineKeySet& a_set) = 0;
	};

	/** @brief Also counts the lines it added under its name. */
	void CollectPipelineKeys(PipelineKeySource& a_source, PipelineKeySet& a_set);

	/** @brief Data/ShaderCacheORG/v3/dclf-pipelines-<backend>.txt. Any thread. Holds the keys whose last build succeeded. */
	class PipelineManifest
	{
	public:
		static PipelineManifest& Get();
		/** @brief The keys whose startup build failed, so they are not tried at each start. Other shader sources or another driver try them again. */
		static PipelineManifest& Unbuildable();

		/** @brief Lists a line, or replaces its inputs. Changes are saved soon after, on the streaming lane. */
		void Record(const std::string& a_tag, const PipelineWords& a_identity, const PipelineWords& a_inputs);
		void Forget(const std::string& a_tag, const PipelineWords& a_identity);
		PipelineManifestLines Lines();

	private:
		PipelineManifest(std::wstring a_suffix, std::string a_label, std::string (*a_makeVersion)()) :
			suffix(std::move(a_suffix)), label(std::move(a_label)), makeVersion(a_makeVersion)
		{}
		void LoadOnce();
		void SaveSoon();
		void Save();

		std::mutex mutex;
		std::mutex saveMutex;
		std::atomic<bool> saveQueued{ false };
		bool loaded = false;
		PipelineManifestLines lines;
		std::wstring suffix;  // after the backend in the file name
		std::string label;    // for the log
		std::string (*makeVersion)();
		std::string version;  // the file's first line
	};

	/** @brief The local manifest as a key source. */
	class LocalPipelineManifestSource final : public PipelineKeySource
	{
	public:
		std::string_view Name() const override { return "local"; }
		void Collect(PipelineKeySet& a_set) override;
	};

	/** @brief The shipped manifest, Data/ShaderCacheORG/pack/dclf-pipelines-<backend>.txt, read-only. Nothing when absent. */
	class ShippedPipelineManifestSource final : public PipelineKeySource
	{
	public:
		std::string_view Name() const override { return "shipped"; }
		void Collect(PipelineKeySet& a_set) override;
	};
}
