#include "TextureStreaming/Report.h"

#include "EnginePorts/Textures/EngineTextures.h"
#include "TextureStreaming/GraphWindows.h"
#include "Vram/GraphMemory.h"


#include <algorithm>
#include <functional>
#include <iterator>
#include <map>
#include <mutex>
#include <unordered_map>

namespace TextureStreaming::Report
{
	namespace
	{
		constexpr std::size_t kLargest = 10;
		// A replaced window is held for a few frames by the draws that still name it. Longer than this, something keeps it.
		constexpr double kLeftBehindSeconds = 10.0;

		struct Sum
		{
			std::uint64_t count = 0;
			std::uint64_t bytes = 0;
			void Add(std::uint64_t a_bytes, std::uint64_t a_count = 1)
			{
				count += a_count;
				bytes += a_bytes;
			}
		};
		using Sums = std::map<std::string, Sum, std::less<>>;

		double MiB(std::uint64_t a_bytes) { return static_cast<double>(a_bytes) / (1024.0 * 1024.0); }

		// Largest first.
		std::string Text(const Sums& a_sums)
		{
			std::vector<std::pair<std::string_view, Sum>> sorted(a_sums.begin(), a_sums.end());
			std::ranges::sort(sorted, [](const auto& a_a, const auto& a_b) { return a_a.second.bytes > a_b.second.bytes; });
			std::string text;
			for (const auto& [name, sum] : sorted)
				fmt::format_to(std::back_inserter(text), "{}{}: {} ({:.0f} MiB)", text.empty() ? "" : "; ", name, sum.count, MiB(sum.bytes));
			return text.empty() ? "none" : text;
		}

		struct Named
		{
			std::string text;
			std::uint64_t bytes = 0;
		};
		std::string Largest(std::vector<Named>& a_all)
		{
			const auto count = std::min(a_all.size(), kLargest);
			std::ranges::partial_sort(a_all, a_all.begin() + static_cast<std::ptrdiff_t>(count), [](const Named& a_a, const Named& a_b) { return a_a.bytes > a_b.bytes; });
			std::string text;
			for (std::size_t i = 0; i < count; ++i)
				fmt::format_to(std::back_inserter(text), "{}{:.1f} MiB {}", i ? "; " : "", MiB(a_all[i].bytes), a_all[i].text);
			return text.empty() ? "none" : text;
		}

		// The copies beyond the first of a file that is loaded more than once at a time.
		Sum Copies(const Sums& a_byFile)
		{
			Sum extra;
			for (const auto& [name, sum] : a_byFile) {
				if (sum.count > 1)
					extra.Add(sum.bytes / sum.count * (sum.count - 1), sum.count - 1);
			}
			return extra;
		}

		// Why the engine loaded a file, by the stream's name. One entry a file, so it is bounded by the files the game has.
		std::mutex g_leftMutex;
		std::unordered_map<std::string, const char*> g_left;

		constexpr const char* kNoFile = "made without a file";

		const char* ReasonOf(std::string_view a_name)
		{
			constexpr std::string_view kPrefix = "Engine::";
			if (a_name.starts_with(kPrefix))
				a_name.remove_prefix(kPrefix.size());
			if (a_name.starts_with("Texture2D ") || a_name.starts_with("Texture "))
				return kNoFile;
			std::scoped_lock lock(g_leftMutex);
			const auto found = g_left.find(std::string(a_name));
			return found == g_left.end() ? "a file texture streaming never saw" : found->second;
		}
	}

	void NoteLeft(std::string_view a_name, const char* a_reason)
	{
		std::scoped_lock lock(g_leftMutex);
		g_left.insert_or_assign(std::string(a_name), a_reason);
	}

	void Write(std::string_view a_why, const Stats& a_stats, const std::vector<Streamed>& a_streamed)
	{
		const auto settings = GetSettings();
		const auto heaps = Vram::GraphMemory::ReadHeaps();
		logger::info("[TextureReport] {}: video memory {:.0f} MiB by the driver, {:.0f} by the controller, of a {:.0f} MiB budget (target {:.0f}); windows may take {:.0f}", a_why,
			MiB(heaps.local.usage), MiB(a_stats.usedBytes), MiB(a_stats.budgetBytes), MiB(a_stats.targetBytes), MiB(a_stats.allowanceBytes));
		logger::info("[TextureReport] settings: smallest size {}, limit {} MiB, rate {} MiB/s, distance {} at sharpness {:.2f}, feedback {}, on-screen offset {:.2f}; pulled back {:.2f} mips by distance and {:.2f} on screen",
			settings.baseSize, settings.budgetMB, settings.rateMB, settings.distance, settings.distanceScale, settings.feedback, settings.visibleOffset, a_stats.distancePullback,
			a_stats.visiblePullback);

		Sums causes, pins, streamedFiles;
		Sum streamed;
		std::uint64_t wanted = 0, full = 0;
		std::vector<Named> largest;
		for (const auto& texture : a_streamed) {
			streamed.Add(texture.bytes);
			wanted += texture.wantedBytes;
			full += texture.fullBytes;
			causes[texture.cause].Add(texture.bytes);
			streamedFiles[texture.path].Add(texture.bytes);
			if (*texture.pinnedBy) {
				const std::string_view file(texture.pinnedBy);
				const auto slash = file.find_last_of("/\\");
				pins[std::string(slash == std::string_view::npos ? file : file.substr(slash + 1))].Add(texture.bytes);
			}
			largest.push_back({ fmt::format("{} ({})", texture.path, texture.cause), texture.bytes });
		}
		const auto streamedCopies = Copies(streamedFiles);
		logger::info("[TextureReport] streamed: {} textures, {:.0f} MiB loaded, {:.0f} wanted, {:.0f} in full; {} are further copies of a file ({:.0f} MiB); {} loads failed",
			streamed.count, MiB(streamed.bytes), MiB(wanted), MiB(full), streamedCopies.count, MiB(streamedCopies.bytes), a_stats.loadFailures);
		logger::info("[TextureReport] streamed, why at this size: {}", Text(causes));
		if (!pins.empty())
			logger::info("[TextureReport] streamed, pinned to full size by: {}", Text(pins));
		logger::info("[TextureReport] streamed, largest: {}", Largest(largest));

		// Windows no texture shows are still alive after being replaced or let go.
		Sum shown, waiting, leaving, leftBehind;
		Sums holders;
		largest.clear();
		for (const auto& window : GraphWindows::LiveWindows()) {
			if (window.shown) {
				shown.Add(window.bytes);
			} else if (window.hiddenSeconds < 0.0) {
				waiting.Add(window.bytes);
			} else if (window.hiddenSeconds < kLeftBehindSeconds) {
				leaving.Add(window.bytes);
			} else {
				leftBehind.Add(window.bytes);
				holders[fmt::format("{} holders", window.holders)].Add(window.bytes);
				largest.push_back({ fmt::format("{} (for {:.0f} s, {} holders)", window.path, window.hiddenSeconds, window.holders), window.bytes });
			}
		}
		const auto released = GraphWindows::WaitingForRelease();
		logger::info("[TextureReport] windows alive: {} shown ({:.0f} MiB), {} waiting to be shown ({:.0f} MiB), {} replaced within {:.0f} s ({:.0f} MiB), {} LEFT BEHIND for longer ({:.0f} MiB), {} let go and not yet released ({:.0f} MiB)",
			shown.count, MiB(shown.bytes), waiting.count, MiB(waiting.bytes), leaving.count, kLeftBehindSeconds, MiB(leaving.bytes), leftBehind.count, MiB(leftBehind.bytes),
			released.count, MiB(released.bytes));
		if (leftBehind.count)
			logger::info("[TextureReport] windows left behind, by holders: {}; largest: {}", Text(holders), Largest(largest));

		Sums reasons, engineFiles;
		Sum engine, wholeFiles;
		largest.clear();
		for (const auto& texture : RenderGraph::Engine::Textures::Live()) {
			const char* reason = ReasonOf(texture.name);
			engine.Add(texture.bytes);
			if (reason != kNoFile)
				wholeFiles.Add(texture.bytes);
			reasons[reason].Add(texture.bytes);
			// Those made without a file share names.
			if (texture.name.find('.') != std::string::npos)
				engineFiles[texture.name].Add(texture.bytes);
			largest.push_back({ fmt::format("{} {}x{} format {} ({}, {:.0f} s old)", texture.name, texture.desc.Width, texture.desc.Height,
									static_cast<std::uint32_t>(texture.desc.Format), reason, texture.ageSeconds),
				texture.bytes });
		}
		const auto engineCopies = Copies(engineFiles);
		logger::info("[TextureReport] loaded whole: {} textures, {:.0f} MiB; {} are further copies of a file ({:.0f} MiB); {} loads left to the engine since the start, {} of them failed",
			engine.count, MiB(engine.bytes), engineCopies.count, MiB(engineCopies.bytes), a_stats.passedThrough, a_stats.engineFailures);
		logger::info("[TextureReport] loaded whole, why not streamed: {}", Text(reasons));
		logger::info("[TextureReport] loaded whole, largest: {}", Largest(largest));

		// Windows and the files loaded whole carry an owner label under this path.
		Sum labelled;
		std::uint64_t spilled = 0;
		for (const auto& owner : Vram::GraphMemory::ReadOwners()) {
			if (!owner.label.starts_with("Game/Textures"))
				continue;
			const auto bytes = owner.videoBytes + owner.systemBytes;
			labelled.Add(bytes, owner.count);
			spilled += owner.spilledBytes;
		}
		const auto windows = shown.bytes + waiting.bytes + leaving.bytes + leftBehind.bytes + released.bytes;
		logger::info("[TextureReport] the allocator holds {} windows and files loaded whole, {:.0f} MiB ({:.0f} in system memory), {:.0f} of it UNEXPLAINED by the lists above (let go, not yet freed)", labelled.count,
			MiB(labelled.bytes), MiB(spilled), MiB(labelled.bytes) - MiB(windows) - MiB(wholeFiles.bytes));
	}
}
