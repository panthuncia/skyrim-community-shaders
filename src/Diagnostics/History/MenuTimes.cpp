#include "Diagnostics/History/MenuTimes.h"

#include "Diagnostics/History/History.h"
#include "Diagnostics/History/MemoryHistory.h"
#include "RenderGraph/BuildManager.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "Utils/Clocks.h"

#include <OpenRenderGraph/Host/GraphHostClass.h>
#include <Render/Capture/RunRing.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <string>
#include <utility>
#include <vector>

namespace Diagnostics::History::MenuTimes
{
	namespace
	{
		struct Change
		{
			enum class What : std::uint64_t
			{
				Opened,
				Closed,
				Load,
				RenderingMoved
			};
			std::int64_t at = 0;
			What what = What::Opened;
			std::array<char, 48> name{};
		};
		struct Notes
		{
			org::capture::LastValues<Change, 256> changes;
			std::atomic<std::int64_t> changedAt{ 0 }, uiBegun{ 0 }, buildAskedAt{ 0 };
		};
		// Never destroyed: a thread may still note something while the process ends.
		Notes& Get()
		{
			static auto* const notes = new Notes();
			return *notes;
		}

		void Push(Change::What a_what, std::string_view a_name)
		{
			Change change{ .at = Util::ClockNs(), .what = a_what };
			std::ranges::copy(a_name.substr(0, change.name.size() - 1), change.name.begin());
			Get().changes.Push(change);
			Get().changedAt.store(change.at, std::memory_order_release);
		}

		/** @brief One menu's opening or closing. The presenting thread's. 0: not yet. */
		struct Timed
		{
			std::string name;
			bool opening = false;
			std::int64_t at = 0, renderingMoved = 0, firstPresent = 0, uiPresent = 0, longest = 0;
			bool logged = false;
		};

		double Ms(std::int64_t a_nanoseconds) { return static_cast<double>(a_nanoseconds) * 1e-6; }

		/** @brief The builds asked for since a_at, why, and when the last one was in use. */
		std::string Builds(std::int64_t a_at)
		{
			constexpr std::size_t kNamed = 8;
			std::size_t asked = 0, attached = 0;
			std::int64_t last = 0;
			std::string why;
			for (const auto& event : Since(Kind::Build, a_at)) {
				if (event.what == "asked") {
					if (++asked <= kNamed)
						why += fmt::format("{}+{:.0f} ms {}", why.empty() ? "" : "; ", Ms(event.at - a_at), event.detail);
				} else if (event.what == "attached") {
					++attached;
					last = event.at;
				}
			}
			if (!asked && !attached)
				return "no graph build";
			if (asked > kNamed)
				why += fmt::format("; and {} more", asked - kNamed);
			return fmt::format("{} graph builds asked ({}), {} graphs switched in{}", asked, why.empty() ? "before it" : why, attached,
				attached ? fmt::format(", the last at +{:.0f} ms", Ms(last - a_at)) : std::string{});
		}

		/** @brief Whether every build asked for before a_before is in use. The presenting thread. */
		bool BuildsIn(std::int64_t a_before)
		{
			// One asked for later may still wait for the next frame's adoption point, where the build manager gets it.
			if (Get().buildAskedAt.load(std::memory_order_acquire) >= a_before)
				return false;
			auto& runtime = RenderGraphRuntime::Get();
			const auto* host = runtime.IsActive() ? runtime.Host() : nullptr;
			const auto* builds = host ? runtime.Builds() : nullptr;
			if (!builds)
				return true;
			if (!host->IsOwnerThread() || !builds->Idle())
				return false;
			for (std::uint32_t segment = 0; segment < static_cast<std::uint32_t>(RenderGraphRuntime::Segment::Count); ++segment)
				if (host->StagedGeneration(RenderGraphRuntime::EpochOf(static_cast<RenderGraphRuntime::Segment>(segment))))
					return false;
			return true;
		}

		void Take(std::vector<Timed>& a_timed, const Change& a_change)
		{
			const std::string_view name = a_change.name.data();
			switch (a_change.what) {
			case Change::What::Load:
				a_timed.clear();
				return;
			case Change::What::RenderingMoved:
				for (auto& timed : a_timed)
					if (!timed.renderingMoved)
						timed.renderingMoved = a_change.at;
				return;
			case Change::What::Opened:
			case Change::What::Closed:
				break;
			}
			const bool opening = a_change.what == Change::What::Opened;
			if (!opening)
				if (const auto open = std::ranges::find_if(a_timed, [&](const Timed& a_other) { return a_other.opening && a_other.name == name; }); open != a_timed.end())
					logger::info("[UI] {} was open for {:.1f} s: {}", name, Ms(a_change.at - open->at) * 1e-3, Builds(open->at));
			std::erase_if(a_timed, [&](const Timed& a_other) { return a_other.name == name; });
			a_timed.push_back({ .name = std::string(name), .opening = opening, .at = a_change.at });
		}
	}

	void NoteMenu(std::string_view a_name, bool a_opening, bool a_load)
	{
		if (a_load)
			Memory::NoteMenu(a_name, a_opening);
		if (!a_load)
			Push(a_opening ? Change::What::Opened : Change::What::Closed, a_name);
		else if (a_opening)
			Push(Change::What::Load, a_name);
	}

	void NoteRenderingMoved() { Push(Change::What::RenderingMoved, {}); }

	void NoteUiDrawn(std::int64_t a_begun) { Get().uiBegun.store(a_begun, std::memory_order_relaxed); }

	void NoteBuildAsked() { Get().buildAskedAt.store(Util::ClockNs(), std::memory_order_release); }

	void OnPresent()
	{
		static std::vector<Timed> s_timed;
		static std::int64_t s_last = 0, s_taken = 0;
		auto& notes = Get();
		const auto now = Util::ClockNs();
		const auto last = std::exchange(s_last, now);
		if (notes.changedAt.load(std::memory_order_acquire) > s_taken) {
			std::uint64_t lost = 0;
			const auto taken = s_taken;
			for (const auto& change : notes.changes.Read(lost))
				if (change.at > taken) {
					Take(s_timed, change);
					s_taken = std::max(s_taken, change.at);
				}
		}
		if (s_timed.empty())
			return;
		const auto uiBegun = notes.uiBegun.load(std::memory_order_relaxed);
		for (auto& timed : s_timed) {
			if (timed.logged)
				continue;
			timed.longest = std::max(timed.longest, now - std::max(last, timed.at));
			if (!timed.firstPresent)
				timed.firstPresent = now;
			if (!timed.uiPresent && uiBegun >= timed.at)
				timed.uiPresent = now;
			if (!timed.uiPresent || !BuildsIn(last))
				continue;
			timed.logged = true;
			logger::info("[UI] {} {}: {}first frame +{:.0f} ms, first frame with UI from after it +{:.0f} ms, longest frame {:.0f} ms; {}", timed.name,
				timed.opening ? "opened" : "closed", timed.renderingMoved ? fmt::format("rendering moved threads +{:.0f} ms, ", Ms(timed.renderingMoved - timed.at)) : std::string{},
				Ms(timed.firstPresent - timed.at), Ms(timed.uiPresent - timed.at), Ms(timed.longest), Builds(timed.at));
		}
		// An open menu stays, for its line when it closes.
		std::erase_if(s_timed, [](const Timed& a_timed) { return a_timed.logged && !a_timed.opening; });
	}
}
