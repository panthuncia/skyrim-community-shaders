// The overlapped tail's read windows: the main thread opens one where another plugin writes engine state the tail reads, and the tail's writers
// wait while it is open.

#include "Simulation/Lane/Lane.h"
#include "Simulation/Lane/LaneInternal.h"

#include "Compat/Compat.h"
#include "Scheduling/EngineTrace.h"
#include "Utils/AtomicStats.h"

#include <array>
#include <atomic>
#include <string>

namespace Simulation::Lane::detail::Tail
{
	std::atomic<std::uint32_t> g_gate{ 0 };
	std::atomic<std::uint32_t> g_openSite{ 0 };  // stored before the window opens
	thread_local std::uint32_t t_writerDepth = 0;
	thread_local bool t_counted = false;
	void (*g_afterWriter)() = nullptr;

	namespace
	{
		std::uint32_t g_nextNumber = 0;  // main thread: the last window's number

		// Without the windows CBPC's and HDT-SMP's bone writes would race the capture, and IED's and SDS's node writes the tail's world pass.
		const std::array<bool, 3>& NeededWindows()
		{
			static const std::array<bool, 3> needed = [] {
				const bool ied = Compat::IsLoaded(Compat::Mod::ImmersiveEquipmentDisplays), sds = Compat::IsLoaded(Compat::Mod::SimpleDualSheath);
				const std::array<bool, 3> out{ Compat::IsLoaded(Compat::Mod::Cbpc), Compat::IsLoaded(Compat::Mod::HdtSmp), ied || sds };
				std::string list;
				const auto add = [&](bool a_on, std::string_view a_text) {
					if (a_on)
						list += fmt::format("{}{}", list.empty() ? "" : "; ", a_text);
				};
				add(out[0], "CBPC's at Main::Update's entry");
				add(out[1], "HDT-SMP's from the temp effects call to the capture");
				add(out[2], fmt::format("{}'s at Main::Update's epilogue", ied && sds ? "Immersive Equipment Displays' and Simple Dual Sheath" : ied ? "Immersive Equipment Displays" :
																																					   "Simple Dual Sheath"));
				logger::info("[Lane] read windows: {}", list.empty() ? "none" : list);
				return out;
			}();
			return needed;
		}
	}

	/**
			 * @brief Main thread: opens a_site's window and waits for the writers in flight. Nothing opens while no tail runs or the site's plugin is not
			 * loaded. Returns the id of the window open on return (this one, or one already open), or 0.
			 */
	std::uint32_t OpenWindow(WindowSite a_site)
	{
		if (!g_outstanding.load(std::memory_order_acquire) || !OnMainThread())
			return 0;
		const auto site = static_cast<std::uint32_t>(a_site);
		if (!NeededWindows()[site])
			return 0;
		auto s = g_gate.load(std::memory_order_acquire);
		if (s & kOpen)
			return s & kIdMask;
		g_nextNumber = (g_nextNumber + kNumberOne) & kNumberMask;
		if (!g_nextNumber)
			g_nextNumber = kNumberOne;
		const std::uint32_t id = kOpen | g_nextNumber;
		g_openSite.store(site, std::memory_order_relaxed);
		// Only the main thread opens, so the window is still closed here. Writers may come and go.
		while (!g_gate.compare_exchange_weak(s, (s & kCountMask) | id, std::memory_order_acq_rel, std::memory_order_acquire)) {}
		s = (s & kCountMask) | id;
		g_stats.windows.fetch_add(1, std::memory_order_relaxed);
		g_stats.siteWindows[site].fetch_add(1, std::memory_order_relaxed);
		if (!(s & kCountMask))
			return id;
		static_assert(Scheduling::EngineTrace::kReadWindows.size() == static_cast<std::size_t>(WindowSite::Epilogue) + 1);
		const Scheduling::EngineTrace::Scope traced(Scheduling::EngineTrace::Part::ReadWindowWait, nullptr, static_cast<std::uint8_t>(site));
		const auto start = Util::SteadyNowNs();
		g_stats.windowWaits.fetch_add(1, std::memory_order_relaxed);
		g_stats.siteWaits[site].fetch_add(1, std::memory_order_relaxed);
		// The last writer's end notifies while the window is open, as does a close.
		while ((s & kIdMask) == id && (s & kCountMask)) {
			g_gate.wait(s, std::memory_order_acquire);
			s = g_gate.load(std::memory_order_acquire);
		}
		const auto waited = Util::SteadyNowNs() - start;
		g_stats.windowWaitNs.fetch_add(waited, std::memory_order_relaxed);
		g_stats.siteWaitNs[site].fetch_add(waited, std::memory_order_relaxed);
		Util::AtomicMax(g_stats.windowWaitMaxNs, waited);
		return (s & kIdMask) == id ? id : 0;
	}

	/** @brief Closes the window a_id, or any for 0. Counts a breach if a writer is inside. Any thread. */
	void CloseWindow(std::uint32_t a_id)
	{
		auto s = g_gate.load(std::memory_order_acquire);
		do {
			if (!(s & kOpen) || (a_id && (s & kIdMask) != a_id))
				return;
		} while (!g_gate.compare_exchange_weak(s, s & kCountMask, std::memory_order_acq_rel, std::memory_order_acquire));
		if (s & kCountMask)
			g_stats.windowBreaches.fetch_add(1, std::memory_order_relaxed);
		g_gate.notify_all();
	}

	/** @brief Takes the Cell animations job's writer span back after the step proper. Waits while a read window is open. */
	void ResumeCellWriter()
	{
		std::uint64_t start = 0;
		for (auto s = g_gate.load(std::memory_order_acquire);;) {
			if (s & kOpen) {
				if (!start) {
					start = Util::SteadyNowNs();
					g_stats.stepResumeWaits.fetch_add(1, std::memory_order_relaxed);
				}
				g_gate.wait(s, std::memory_order_acquire);
				s = g_gate.load(std::memory_order_acquire);
				continue;
			}
			if (g_gate.compare_exchange_weak(s, s + 1, std::memory_order_acq_rel, std::memory_order_acquire))
				break;
		}
		if (start)
			g_stats.stepResumeNs.fetch_add(Util::SteadyNowNs() - start, std::memory_order_relaxed);
	}
}
