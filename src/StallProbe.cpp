#include "StallProbe.h"

#include "RenderGraph/Switches.h"
#include "Snapshot/Publication.h"
#include "Testing/Testing.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace StallProbe
{
	namespace
	{
		constexpr auto kParts = static_cast<std::size_t>(CsPart::kCount);
		constexpr const char* kPartNames[kParts] = { "cs.capture", "cs.game_frame", "cs.pace_wait", "cs.main_tick" };
		constexpr auto kRenderParts = static_cast<std::size_t>(RenderPart::kCount);
		constexpr const char* kRenderPartNames[kRenderParts] = { "park", "reflex", "adopt", "begin", "record", "pace", "interface", "end" };
		constexpr auto kRenderMarks = static_cast<std::size_t>(RenderMark::kCount);
		constexpr const char* kRenderMarkNames[kRenderMarks] = { "adopted", "camera", "recorded" };
		// About nine minutes of updates at 60 per second, and of renders at 240 per second.
		constexpr std::size_t kUpdateRecords = 1 << 15;
		constexpr std::size_t kRenderRecords = 1 << 17;
		// A gap at least this long between two updates' starts is logged as it happens.
		constexpr std::int64_t kLiveLogNs = 100'000'000;

		struct UpdateRecord
		{
			std::int64_t endNs = 0;
			std::uint32_t durUs = 0;
			std::uint32_t loadEpoch = 0;
			std::uint8_t kind = 0;
			bool paused = false;
			bool interior = false;
			float x = 0.0f, y = 0.0f;
			std::array<std::uint32_t, kParts> partUs{};
			std::array<std::uint32_t, kMaxSlots> siteUs{};
			std::array<std::uint16_t, kMaxSlots> siteCalls{};
			std::string slow;  // CS's steps of 4 ms or more (SlowScope)
			std::string mark;  // the test marks given since the last update
		};

		struct RenderRecord
		{
			std::int64_t presentNs = 0;
			std::int64_t publishedNs = 0;
			std::uint64_t snapshot = 0;
			std::array<std::uint32_t, kRenderParts> partUs{};
			// The latency chain: the render's marks, the newest published snapshot at its camera and at its Present, and the drawn
			// snapshot's chain (its poll, Main::UpdatePlayer, capture, camera angles). steady_clock ns; 0 when unknown.
			std::array<std::int64_t, kRenderMarks> markNs{};
			std::int64_t newestAtCameraNs = 0, newestAtPresentNs = 0;
			std::int64_t pollNs = 0, updatePlayerStartNs = 0, updatePlayerEndNs = 0, captureNs = 0;
			float yaw = 0.0f, pitch = 0.0f;
		};

		/** @brief One game update's latency chain, by snapshot id in a ring. Written on the game thread, read at Present. */
		struct Chain
		{
			std::atomic<std::uint64_t> id{ 0 };
			std::int64_t pollNs = 0, updatePlayerStartNs = 0, updatePlayerEndNs = 0, captureNs = 0;
			float yaw = 0.0f, pitch = 0.0f;
		};
		constexpr std::size_t kChains = 1024;

		/** @brief One look hop (LookHop): when, on which thread, the player's yaw then and the hop's value. */
		struct Hop
		{
			std::int64_t ns = 0;
			std::uint32_t thread = 0;
			LookHop hop = LookHop::kCount;
			float yaw = 0.0f, value = 0.0f, value2 = 0.0f, camera = 0.0f, target = 0.0f, node = 0.0f;
		};
		// About nine minutes at 60 updates a second with ten hops an update.
		constexpr std::size_t kHops = 1 << 19;
		constexpr const char* kHopNames[static_cast<std::size_t>(LookHop::kCount)] = { "poll", "agent_in", "agent_out", "delta_in",
			"delta_out", "player_in", "player_out", "camera_state", "capture", "camera_out" };
		constexpr const char* kUpdatePlayerSite = "Main::UpdatePlayer (in Main::Update)";

		struct State
		{
			std::array<std::atomic<std::int64_t>, kMaxSlots> siteTicks{};
			std::array<std::atomic<std::uint32_t>, kMaxSlots> siteThread{};
			std::array<std::atomic<std::uint32_t>, kMaxSlots> siteCalls{};
			std::array<bool, kMaxSlots> siteCounted{};
			std::array<const char*, kMaxSlots> siteNames{};
			std::array<std::int64_t, kParts> partTicks{};  // game thread
			std::string slow;							  // game thread: this update's SlowScope steps of 4 ms or more
			std::mutex markMutex;
			std::string mark;  // under markMutex
			std::unique_ptr<UpdateRecord[]> updates = std::make_unique<UpdateRecord[]>(kUpdateRecords);
			std::size_t updateCount = 0;  // main thread
			std::unique_ptr<RenderRecord[]> renders = std::make_unique<RenderRecord[]>(kRenderRecords);
			std::atomic<std::size_t> renderCount{ 0 };
			std::uint32_t mainThread = 0;
			std::int64_t lastStartNs = 0;
			std::uint32_t loadEpoch = 0;  // one more for each update that ends with the loading menu open
			// The latency chain. The poll is any thread's; the rest the game thread's.
			std::atomic<std::int64_t> lastPollNs{ 0 };
			std::uint32_t updatePlayerSlot = kMaxSlots;
			std::int64_t updatePlayerPollNs = 0, updatePlayerStartNs = 0, updatePlayerEndNs = 0;  // game thread: the latest call
			std::unique_ptr<Chain[]> chains = std::make_unique<Chain[]>(kChains);
			std::atomic<std::int64_t> newestNs{ 0 };
			std::mutex lookMutex;
			std::vector<std::pair<std::int64_t, std::int32_t>> looks;  // under lookMutex: the look steps' poll times and counts
			std::unique_ptr<Hop[]> hops = std::make_unique<Hop[]>(kHops);
			std::atomic<std::size_t> hopCount{ 0 };
		};

		State* g_state = nullptr;
		// The render parts of the thread that renders: the time since the last Present, and each open part's start.
		thread_local std::array<std::int64_t, kRenderParts> t_renderTicks{};
		thread_local std::array<std::int64_t, kRenderParts> t_renderOpen{};
		thread_local std::array<std::int64_t, kRenderMarks> t_renderMarks{};
		thread_local std::int64_t t_newestAtCamera = 0;

		std::int64_t SteadyNs() noexcept
		{
			return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
		}

		std::int64_t Frequency() noexcept
		{
			static const std::int64_t frequency = [] {
				LARGE_INTEGER f{};
				::QueryPerformanceFrequency(&f);
				return f.QuadPart;
			}();
			return frequency;
		}

		/** @brief QPC ticks to nanoseconds, as MSVC's steady_clock counts them, so the two clocks compare. */
		std::int64_t ToNs(std::int64_t a_ticks) noexcept
		{
			const auto f = Frequency();
			return (a_ticks / f) * 1'000'000'000 + (a_ticks % f) * 1'000'000'000 / f;
		}

		std::uint32_t ToUs(std::int64_t a_ticks) noexcept
		{
			return static_cast<std::uint32_t>(std::clamp<std::int64_t>(ToNs(a_ticks) / 1000, 0, UINT32_MAX));
		}

		/** @brief The nearest-rank percentile of sorted values. */
		double Percentile(const std::vector<double>& a_sorted, double a_p)
		{
			if (a_sorted.empty())
				return 0.0;
			const auto rank = static_cast<std::size_t>(std::ceil(a_p * static_cast<double>(a_sorted.size())));
			return a_sorted[std::clamp<std::size_t>(rank, 1, a_sorted.size()) - 1];
		}

		nlohmann::json GapSummary(std::vector<double> a_gaps, std::string& a_line)
		{
			std::sort(a_gaps.begin(), a_gaps.end());
			const auto over = [&a_gaps](double a_ms) { return static_cast<std::size_t>(a_gaps.end() - std::upper_bound(a_gaps.begin(), a_gaps.end(), a_ms)); };
			const double maxMs = a_gaps.empty() ? 0.0 : a_gaps.back();
			a_line = fmt::format("{} gaps, p50 {:.1f} ms, p99 {:.1f}, p99.9 {:.1f}, max {:.1f}; over 50 ms {}, over 100 {}, over 250 {}", a_gaps.size(),
				Percentile(a_gaps, 0.5), Percentile(a_gaps, 0.99), Percentile(a_gaps, 0.999), maxMs, over(50), over(100), over(250));
			return { { "count", a_gaps.size() }, { "p50", Percentile(a_gaps, 0.5) }, { "p99", Percentile(a_gaps, 0.99) }, { "p999", Percentile(a_gaps, 0.999) },
				{ "max", maxMs }, { "over50", over(50) }, { "over100", over(100) }, { "over250", over(250) } };
		}

		/** @brief Writes both tables and the summary. At exit, on the exit step's thread; the threads that record may still run. */
		void Report()
		{
			auto& s = *g_state;
			auto directory = Testing::RunDirectory();
			if (directory.empty())
				directory = logger::log_directory().value_or(std::filesystem::path{});
			std::uint32_t slots = 0;
			while (slots < kMaxSlots && s.siteNames[slots])
				++slots;
			const auto updates = s.updateCount;
			const auto renders = std::min(s.renderCount.load(std::memory_order_acquire), kRenderRecords);
			{
				std::ofstream out(directory / "stall-updates.csv");
				out << "end_ns,dur_us,load_epoch,kind,paused,interior,x,y";
				for (const auto* name : kPartNames)
					out << ',' << name;
				for (std::uint32_t k = 0; k < slots; ++k)
					out << ",\"" << s.siteNames[k] << '"';
				for (std::uint32_t k = 0; k < slots; ++k)
					if (s.siteCounted[k])
						out << ",\"#" << s.siteNames[k] << '"';
				out << ",cs_slow,mark\n";
				for (std::size_t i = 0; i < updates; ++i) {
					const auto& r = s.updates[i];
					out << r.endNs << ',' << r.durUs << ',' << r.loadEpoch << ',' << int(r.kind) << ',' << int(r.paused) << ',' << int(r.interior) << ','
						<< r.x << ',' << r.y;
					for (const auto us : r.partUs)
						out << ',' << us;
					for (std::uint32_t k = 0; k < slots; ++k)
						out << ',' << r.siteUs[k];
					for (std::uint32_t k = 0; k < slots; ++k)
						if (s.siteCounted[k])
							out << ',' << r.siteCalls[k];
					out << ",\"" << r.slow << "\",\"" << r.mark << "\"\n";
				}
			}
			{
				std::ofstream out(directory / "stall-renders.csv");
				out << "present_ns,published_ns,snapshot";
				for (const auto* name : kRenderPartNames)
					out << ",r." << name;
				for (const auto* name : kRenderMarkNames)
					out << ",m." << name;
				out << ",newest_camera_ns,newest_present_ns,poll_ns,up_start_ns,up_end_ns,capture_ns,yaw,pitch\n";
				for (std::size_t i = 0; i < renders; ++i) {
					const auto& r = s.renders[i];
					out << r.presentNs << ',' << r.publishedNs << ',' << r.snapshot;
					for (const auto us : r.partUs)
						out << ',' << us;
					for (const auto ns : r.markNs)
						out << ',' << ns;
					out << ',' << r.newestAtCameraNs << ',' << r.newestAtPresentNs << ',' << r.pollNs << ',' << r.updatePlayerStartNs << ','
						<< r.updatePlayerEndNs << ',' << r.captureNs << ',' << r.yaw << ',' << r.pitch << '\n';
				}
			}
			{
				std::ofstream out(directory / "stall-hops.csv");
				out << "ns,thread,hop,yaw,value,value2,camera,target,node\n";
				const auto hops = std::min(s.hopCount.load(std::memory_order_acquire), kHops);
				for (std::size_t i = 0; i < hops; ++i) {
					const auto& h = s.hops[i];
					out << h.ns << ',' << h.thread << ',' << kHopNames[static_cast<std::size_t>(h.hop)] << ',' << h.yaw << ',' << h.value << ',' << h.value2 << ',' << h.camera << ',' << h.target << ',' << h.node << '\n';
				}
			}
			{
				std::ofstream out(directory / "stall-looks.csv");
				out << "poll_ns,counts\n";
				std::scoped_lock lock(s.lookMutex);
				for (const auto& [ns, counts] : s.looks)
					out << ns << ',' << counts << '\n';
			}
			// Gaps between update starts and between Presents, leaving out any that spans a load.
			std::vector<double> updateGaps, renderGaps;
			for (std::size_t i = 1; i < updates; ++i) {
				const auto& a = s.updates[i - 1];
				const auto& b = s.updates[i];
				if (a.loadEpoch == b.loadEpoch && !a.paused && !b.paused)
					updateGaps.push_back(static_cast<double>((b.endNs - b.durUs * 1000ll) - (a.endNs - a.durUs * 1000ll)) / 1e6);
			}
			for (std::size_t i = 1; i < renders; ++i)
				renderGaps.push_back(static_cast<double>(s.renders[i].presentNs - s.renders[i - 1].presentNs) / 1e6);
			std::string updateLine, renderLine;
			auto updateJson = GapSummary(std::move(updateGaps), updateLine);
			auto renderJson = GapSummary(std::move(renderGaps), renderLine);
			logger::info("[StallProbe] updates: {}", updateLine);
			logger::info("[StallProbe] renders: {}", renderLine);
			for (std::uint32_t k = 0; k < slots; ++k) {
				const auto thread = s.siteThread[k].load(std::memory_order_relaxed);
				logger::info("[StallProbe] site {}: {} ({})", k, s.siteNames[k], !thread ? "never ran" : thread == s.mainThread ? "main thread" : fmt::format("thread {}", thread));
			}
			logger::info("[StallProbe] wrote {} updates and {} renders to {}", updates, renders, directory.string());
			Testing::SetReport("stall", { { "updates", std::move(updateJson) }, { "renders", std::move(renderJson) } });
		}

		/** @brief Logs one long gap with its update's biggest parts. */
		void LogGap(const UpdateRecord& a_record, double a_gapMs)
		{
			auto& s = *g_state;
			std::vector<std::pair<std::uint32_t, const char*>> parts;
			for (std::size_t p = 0; p < kParts; ++p)
				parts.emplace_back(a_record.partUs[p], kPartNames[p]);
			for (std::uint32_t k = 0; k < kMaxSlots && s.siteNames[k]; ++k)
				parts.emplace_back(a_record.siteUs[k], s.siteNames[k]);
			std::sort(parts.begin(), parts.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
			std::string top;
			for (std::size_t i = 0; i < std::min<std::size_t>(parts.size(), 6) && parts[i].first; ++i)
				top += fmt::format("{}{} {:.1f}", top.empty() ? "" : ", ", parts[i].second, parts[i].first / 1000.0);
			logger::info("[StallProbe] update gap {:.1f} ms (update {:.1f} ms) at ({:.0f}, {:.0f}): {}", a_gapMs, a_record.durUs / 1000.0, a_record.x, a_record.y, top);
		}
	}

	bool On() noexcept
	{
		static const bool on = [] {
			if (!Switches::On("CS_STALL_PROBE"))
				return false;
			g_state = new State();
			Testing::RegisterExitReport(&Report);
			logger::info("[StallProbe] on: game updates, their parts and Presents are timed (stall-updates.csv, stall-renders.csv at exit)");
			return true;
		}();
		return on;
	}

	std::int64_t Now() noexcept
	{
		LARGE_INTEGER t{};
		::QueryPerformanceCounter(&t);
		return t.QuadPart;
	}

	Scope::Scope(CsPart a_part) noexcept :
		start(On() ? Now() : 0), part(a_part)
	{
	}

	Scope::~Scope()
	{
		if (start)
			g_state->partTicks[static_cast<std::size_t>(part)] += Now() - start;
	}

	RenderScope::RenderScope(RenderPart a_part) noexcept :
		on(On()), part(a_part)
	{
		if (on)
			t_renderOpen[static_cast<std::size_t>(part)] = Now();
	}

	RenderScope::~RenderScope()
	{
		if (!on)
			return;
		auto& open = t_renderOpen[static_cast<std::size_t>(part)];
		t_renderTicks[static_cast<std::size_t>(part)] += Now() - open;
		open = 0;
	}

	SlowScope::SlowScope(const char* a_what, const void* a_fn, std::uint32_t a_minUs) noexcept :
		start(On() ? Now() : 0), what(a_what), fn(a_fn), minUs(a_minUs)
	{
	}

	void NoteSlow(std::string_view a_text)
	{
		if (!On())
			return;
		std::string text(a_text);
		std::replace_if(text.begin(), text.end(), [](char a_c) { return a_c == '"' || a_c == ',' || a_c == ';'; }, ' ');
		if (g_state->slow.size() < 1600)
			g_state->slow += fmt::format("{}{}", g_state->slow.empty() ? "" : "; ", text);
	}

	SlowScope::~SlowScope()
	{
		if (!start)
			return;
		const auto us = ToUs(Now() - start);
		if (us < minUs)
			return;
		// Quotes and commas would break the table's cell.
		std::string name = what;
		std::replace_if(name.begin(), name.end(), [](char a_c) { return a_c == '"' || a_c == ',' || a_c == ';'; }, ' ');
		if (g_state->slow.size() < 1600)
			g_state->slow += fmt::format("{}{} {:.1f}", g_state->slow.empty() ? "" : "; ", name, us / 1000.0);
		if (us < 8000)
			return;
		static const auto base = reinterpret_cast<std::uintptr_t>(::GetModuleHandleW(L"CommunityShaders.dll"));
		if (fn)
			logger::info("[StallProbe] slow {}: CommunityShaders.dll+{:#x} {:.1f} ms", what, reinterpret_cast<std::uintptr_t>(fn) - base, us / 1000.0);
		else
			logger::info("[StallProbe] slow {}: {:.1f} ms", what, us / 1000.0);
	}

	void NameSlot(std::uint32_t a_slot, const char* a_name, bool a_counted) noexcept
	{
		if (On() && a_slot < kMaxSlots) {
			g_state->siteNames[a_slot] = a_name;
			g_state->siteCounted[a_slot] = a_counted;
			if (std::string_view(a_name) == kUpdatePlayerSite)
				g_state->updatePlayerSlot = a_slot;
		}
	}

	void SiteTime(std::uint32_t a_slot, std::int64_t a_ticks) noexcept
	{
		auto& s = *g_state;
		s.siteTicks[a_slot].fetch_add(a_ticks, std::memory_order_relaxed);
		s.siteCalls[a_slot].fetch_add(1, std::memory_order_relaxed);
		// Main::UpdatePlayer (main thread): the poll it consumed is the newest one before it started.
		if (a_slot == s.updatePlayerSlot) {
			s.updatePlayerEndNs = SteadyNs();
			s.updatePlayerStartNs = s.updatePlayerEndNs - ToNs(a_ticks);
			s.updatePlayerPollNs = s.lastPollNs.load(std::memory_order_acquire);
		}
		// The first call names the site's thread, so a sampler can be pointed at the serving thread.
		if (!s.siteThread[a_slot].exchange(::GetCurrentThreadId(), std::memory_order_relaxed))
			logger::info("[StallProbe] site {} first ran on thread {}", s.siteNames[a_slot], ::GetCurrentThreadId());
	}

	void UpdateEnd(std::int64_t a_end, std::int64_t a_ticks) noexcept
	{
		auto& s = *g_state;
		s.mainThread = ::GetCurrentThreadId();
		UpdateRecord record;
		record.endNs = ToNs(a_end);
		record.durUs = ToUs(a_ticks);
		for (std::size_t p = 0; p < kParts; ++p)
			record.partUs[p] = ToUs(std::exchange(s.partTicks[p], 0));
		for (std::uint32_t k = 0; k < kMaxSlots; ++k) {
			record.siteUs[k] = ToUs(s.siteTicks[k].exchange(0, std::memory_order_relaxed));
			record.siteCalls[k] = static_cast<std::uint16_t>(std::min<std::uint32_t>(s.siteCalls[k].exchange(0, std::memory_order_relaxed), UINT16_MAX));
		}
		// Plain D3D11 builds no snapshots, so loads are told by the loading menu in every mode.
		if (const auto& snapshot = Snapshot::Building()) {
			record.kind = static_cast<std::uint8_t>(snapshot->kind);
			record.interior = snapshot->interior;
		}
		if (auto* ui = RE::UI::GetSingleton()) {
			record.paused = ui->GameIsPaused();
			s.loadEpoch += ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME) ? 1 : 0;
		}
		record.loadEpoch = s.loadEpoch;
		if (const auto* player = RE::PlayerCharacter::GetSingleton()) {
			const auto position = player->GetPosition();
			record.x = position.x;
			record.y = position.y;
		}
		const auto startNs = record.endNs - static_cast<std::int64_t>(record.durUs) * 1000;
		const auto gapNs = s.lastStartNs ? startNs - s.lastStartNs : 0;
		s.lastStartNs = startNs;
		if (gapNs >= kLiveLogNs && !record.paused)
			LogGap(record, static_cast<double>(gapNs) / 1e6);
		record.slow = std::move(s.slow);
		s.slow.clear();
		{
			std::scoped_lock lock(s.markMutex);
			record.mark = std::move(s.mark);
			s.mark.clear();
		}
		if (s.updateCount < kUpdateRecords)
			s.updates[s.updateCount++] = std::move(record);
	}

	void Mark(const std::string& a_name)
	{
		if (!On())
			return;
		std::scoped_lock lock(g_state->markMutex);
		g_state->mark += g_state->mark.empty() ? a_name : " " + a_name;
	}

	void OnPresent() noexcept
	{
		if (!On())
			return;
		auto& s = *g_state;
		const auto at = s.renderCount.fetch_add(1, std::memory_order_acq_rel);
		if (at >= kRenderRecords)
			return;
		RenderRecord record;
		record.presentNs = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
		// This render's parts, with the open ones (End's) up to now.
		const auto now = Now();
		for (std::size_t p = 0; p < kRenderParts; ++p) {
			if (t_renderOpen[p]) {
				t_renderTicks[p] += now - t_renderOpen[p];
				t_renderOpen[p] = now;
			}
			record.partUs[p] = ToUs(std::exchange(t_renderTicks[p], 0));
		}
		record.markNs = std::exchange(t_renderMarks, {});
		record.newestAtCameraNs = std::exchange(t_newestAtCamera, 0);
		record.newestAtPresentNs = s.newestNs.load(std::memory_order_acquire);
		if (const auto& snapshot = Snapshot::Current()) {
			record.snapshot = snapshot->id;
			record.publishedNs = std::chrono::duration_cast<std::chrono::nanoseconds>(snapshot->published.time_since_epoch()).count();
			const auto& chain = s.chains[snapshot->id % kChains];
			if (chain.id.load(std::memory_order_acquire) == snapshot->id) {
				record.pollNs = chain.pollNs;
				record.updatePlayerStartNs = chain.updatePlayerStartNs;
				record.updatePlayerEndNs = chain.updatePlayerEndNs;
				record.captureNs = chain.captureNs;
				record.yaw = chain.yaw;
				record.pitch = chain.pitch;
			}
		}
		s.renders[at] = record;
	}

	void OnInputPoll() noexcept
	{
		if (On())
			g_state->lastPollNs.store(SteadyNs(), std::memory_order_release);
	}

	void OnCapture(std::uint64_t a_snapshot, float a_yaw, float a_pitch) noexcept
	{
		if (!On())
			return;
		auto& s = *g_state;
		auto& chain = s.chains[a_snapshot % kChains];
		chain.id.store(0, std::memory_order_relaxed);
		std::atomic_thread_fence(std::memory_order_release);
		chain.pollNs = s.updatePlayerPollNs;
		chain.updatePlayerStartNs = s.updatePlayerStartNs;
		chain.updatePlayerEndNs = s.updatePlayerEndNs;
		chain.captureNs = SteadyNs();
		chain.yaw = a_yaw;
		chain.pitch = a_pitch;
		chain.id.store(a_snapshot, std::memory_order_release);
		OnLookHop(LookHop::Capture, a_yaw);
	}

	void OnPublish(std::int64_t a_publishedNs) noexcept
	{
		if (On())
			g_state->newestNs.store(a_publishedNs, std::memory_order_release);
	}

	void MarkRender(RenderMark a_mark) noexcept
	{
		if (!On())
			return;
		t_renderMarks[static_cast<std::size_t>(a_mark)] = SteadyNs();
		if (a_mark == RenderMark::Camera)
			t_newestAtCamera = g_state->newestNs.load(std::memory_order_acquire);
	}

	void OnLookStep(std::int32_t a_counts) noexcept
	{
		if (!On())
			return;
		std::scoped_lock lock(g_state->lookMutex);
		g_state->looks.emplace_back(SteadyNs(), a_counts);
	}

	void OnLookHop(LookHop a_hop, float a_value, float a_value2) noexcept
	{
		if (!On())
			return;
		auto& s = *g_state;
		const auto at = s.hopCount.fetch_add(1, std::memory_order_relaxed);
		if (at >= kHops)
			return;
		const auto* player = RE::PlayerCharacter::GetSingleton();
		// The world camera's yaw as CS's capture computes it (the rotation's first column).
		float camera = 0.0f;
		if (const auto* worldCamera = RE::Main::WorldRootCamera()) {
			const auto& rotation = worldCamera->world.rotate;
			camera = std::atan2(rotation.entry[0][0], rotation.entry[1][0]);
		}
		// The third-person state's targetYaw when it is the current state, and the yaw of the player's current 3D root (first person:
		// the first-person skeleton) as the world rotation's first column.
		float target = 0.0f, node = 0.0f;
		if (auto* playerCamera = RE::PlayerCamera::GetSingleton()) {
			if (playerCamera->IsInThirdPerson())
				target = static_cast<const RE::ThirdPersonState*>(playerCamera->currentState.get())->targetYaw;
			if (player)
				if (const auto* root = const_cast<RE::PlayerCharacter*>(player)->Get3D(playerCamera->IsInFirstPerson())) {
					const auto& rotation = root->world.rotate;
					node = std::atan2(rotation.entry[0][0], rotation.entry[1][0]);
				}
		}
		s.hops[at] = { SteadyNs(), ::GetCurrentThreadId(), a_hop, player ? player->data.angle.z : 0.0f, a_value, a_value2, camera, target, node };
	}

	namespace
	{
		/** @brief CS_LOOK_SAME_UPDATE's bits: 1 polls input at PlayerCharacter::Update's start, 2 runs the camera again before capture. */
		std::uint64_t LookSameUpdate()
		{
			static const auto mode = Switches::Number("CS_LOOK_SAME_UPDATE");
			return mode;
		}

		using PollInputDevices_t = void(RE::BSInputDeviceManager*, float);

		void PollInputDevices(RE::BSInputDeviceManager* a_manager, float a_delta)
		{
			static REL::Relocation<PollInputDevices_t> poll{ REL::RelocationID(67315, 68617) };
			poll(a_manager, a_delta);
		}

		// The serving thread's "Poll controls" job body (SE 35575, AE 36578) ends in a tail jump to PollInputDevices at +0x23.
		// With CS_LOOK_SAME_UPDATE bit 1 the poll moved to PlayerCharacter::Update's start, so the job skips it.
		struct PollControlsJob
		{
			static void thunk(RE::BSInputDeviceManager* a_manager, float a_delta)
			{
				if (!(LookSameUpdate() & 1))
					PollInputDevices(a_manager, a_delta);
			}
		};

		// The look hops' hooks (with the stall probe) and CS_LOOK_SAME_UPDATE's early poll.
		struct PlayerUpdate
		{
			static void thunk(RE::PlayerCharacter* a_player, float a_delta)
			{
				// The experiment: this update's input, polled on the main thread before the player's update reads it. The job's
				// frame delta (SE 523661, AE 410200), as the job passes it.
				if (LookSameUpdate() & 1) {
					static REL::Relocation<float*> pollDelta{ REL::RelocationID(523661, 410200) };
					if (auto* manager = RE::BSInputDeviceManager::GetSingleton())
						PollInputDevices(manager, *pollDelta);
				}
				// The "look" command's angle step: straight into the player's yaw, before this update reads it.
				if (const auto counts = Testing::TakeLookAngle()) {
					OnLookStep(counts);
					a_player->data.angle.z += static_cast<float>(counts) * 0.00025f;
				}
				OnLookHop(LookHop::PlayerIn, a_delta);
				func(a_player, a_delta);
				OnLookHop(LookHop::PlayerOut, 0.0f);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		// MovementHandlerAgentPlayerControls (SE 0x1406fba80, AE 0x140791120): reads the look vector's x and writes the rotation
		// speed into the movement data (a_data[1] + 0x18).
		struct PlayerControlsAgent
		{
			static void thunk(void* a_agent, std::uintptr_t* a_data)
			{
				const auto* controls = RE::PlayerControls::GetSingleton();
				OnLookHop(LookHop::AgentIn, controls ? controls->data.lookInputVec.x : 0.0f);
				func(a_agent, a_data);
				OnLookHop(LookHop::AgentOut, *reinterpret_cast<const float*>(a_data[1] + 0x18));
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		// The player's BSTEventSink<BSTransformDeltaEvent> (SE 0x14060afa0, AE 0x14069ef20): the animation's root motion.
		struct TransformDelta
		{
			static std::uint64_t thunk(void* a_sink, void* a_event, void* a_source)
			{
				OnLookHop(LookHop::DeltaIn, 0.0f);
				const auto result = func(a_sink, a_event, a_source);
				OnLookHop(LookHop::DeltaOut, 0.0f);
				return result;
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		template <int Kind>
		struct CameraStateUpdate
		{
			static void thunk(RE::TESCameraState* a_state, RE::BSTSmartPointer<RE::TESCameraState>& a_next)
			{
				OnLookHop(LookHop::CameraState, static_cast<float>(Kind));
				func(a_state, a_next);
				if constexpr (Kind == 1) {
					const auto* third = static_cast<const RE::ThirdPersonState*>(a_state);
					OnLookHop(LookHop::CameraOut, third->currentYaw, third->targetYaw);
				} else {
					OnLookHop(LookHop::CameraOut, 0.0f);
				}
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};
	}

	void BeforeCapture()
	{
		if (LookSameUpdate() & 2)
			if (auto* camera = RE::PlayerCamera::GetSingleton())
				camera->Update();
	}

	void InstallLookHops()
	{
		if (REL::Module::IsVR())
			return;
		const auto mode = LookSameUpdate();
		if (mode)
			logger::info("[StallProbe] CS_LOOK_SAME_UPDATE={}: early poll {}, camera again before capture {}", mode, (mode & 1) != 0, (mode & 2) != 0);
		if (mode & 1) {
			const auto jump = REL::RelocationID(35575, 36578).address() + 0x23;
			if (*reinterpret_cast<const std::uint8_t*>(jump) != 0xE9)
				SKSE::stl::report_and_fail("CS_LOOK_SAME_UPDATE: the Poll controls job has no tail jump at +0x23");
			SKSE::GetTrampoline().write_branch<5>(jump, PollControlsJob::thunk);
		}
		if (!On()) {
			if (mode & 1)
				stl::write_vfunc<0xAD, PlayerUpdate>(RE::VTABLE_PlayerCharacter[0]);
			return;
		}
		logger::info(
			"[StallProbe] look hops: hooking PlayerCharacter::Update, the player-controls movement agent, the player's transform "
			"delta sink and the camera states' Update");
		stl::write_vfunc<0xAD, PlayerUpdate>(RE::VTABLE_PlayerCharacter[0]);
		stl::write_vfunc<0x2, PlayerControlsAgent>(RE::VTABLE_MovementHandlerAgentPlayerControls[1]);
		stl::write_vfunc<0x1, TransformDelta>(RE::VTABLE_PlayerCharacter[7]);
		stl::write_vfunc<0x3, CameraStateUpdate<1>>(RE::VTABLE_ThirdPersonState[0]);
		stl::write_vfunc<0x3, CameraStateUpdate<2>>(RE::VTABLE_FirstPersonState[0]);
	}
}
