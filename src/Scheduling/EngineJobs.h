#pragma once

#include <atomic>
#include <cstdint>

// Skyrim's job lists, counted at their dispatch (docs/development/plans/cpu-scheduling.md, phase 3, step one;
// docs/development/plans/sched-p3.md).
//
// The engine's job system is id Tech 5's job lists: JobList::Begin hands a list to Submit, which runs it inline or
// pushes it to the JobThreads' rings (NotifyJobThreadForBegin). A worker signs up, runs RunJobsInternal, which claims
// entries one at a time and calls fn(data), and signs off. JobList::Finish waits for the list and clears it.
//
// This file hooks those points and counts, per list, the entries run and the sign-offs. Each list round (Begin to its
// Clear) is checked against the engine's own bookkeeping: every entry before the end marker claimed and run once, every
// signal count at zero, every sign-up signed off. With the stall probe on (AE), the probe's frame-job thunks are
// compared with the dispatch hook's counts at each update's end. A mismatch is fatal.
//
// Jobs still run on Skyrim's JobThreads: the hooks only count and pass through. Installed in every mode, not in VR.

namespace Scheduling::EngineJobs
{
	/**
	* @brief Writes the hooks. Main thread, at plugin load, before Main's init makes the JobThreads. Fatal when a site's
	* bytes are not the engine's. Installs nothing on runtimes other than AE 1.6.1170 and SE 1.5.97, or in VR.
	*/
	void Install();

	/** @brief Logs the job threads' count, iMaxJobThreads and the JobThread callbacks. Main thread, at kDataLoaded. */
	void LogEngineState();

	/**
	* @brief The stall probe's frame-job thunk a_thunk (EngineZones), named a_name for as long as the process runs: a_calls
	* counts the calls it made. The dispatch hook counts the jobs it sees run through that thunk; OnUpdateEnd compares the
	* two. Main thread, at an update's end.
	*/
	void WatchFrameJob(std::uintptr_t a_thunk, const std::atomic<std::uint64_t>* a_calls, const char* a_name);

	/** @brief Main thread, at Main::Update's return: compares the watched frame jobs' counts. Fatal on a mismatch. */
	void OnUpdateEnd();
}
