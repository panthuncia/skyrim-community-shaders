#pragma once

// Priorities CS sets on Skyrim's own threads (docs/development/plans/cpu-scheduling.md, phase 1).
//
// JobListManager's serving thread runs the frame's job lists in order each update. Every BSThread starts below normal, so it
// competed with CS's below-normal preparation workers; it is raised to above normal. The main thread is not raised yet: it
// spins on SwitchToThread in JobList::Finish while normal JobThreads run the list, and above normal that spin could starve
// them (phase 3 raises it with the Finish hook).

namespace Scheduling::EngineThreads
{
	/**
	* @brief Raises the serving thread to above normal. Main thread, once the data has loaded (the thread exists from Main's
	* init). Logs what it did. Does nothing in VR.
	*/
	void RaiseServingThread();
}
