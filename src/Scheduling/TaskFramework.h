#pragma once

#include <tsf/tsf.h>
#include <tsf/tsf_engine.h>

// SSETaskSchedulingFramework (extern/SSETaskSchedulingFramework): the CPU scheduler that CS shares with other plugins and with Skyrim's job
// lists. CS embeds a copy, which is one candidate in the election of the process's provider; a newer copy, standalone or in another
// plugin, wins it. RenderGraph::Frame::SharedExecutor is CS's scheduler on top.
namespace Scheduling::TaskFramework
{
	/**
	* @brief Sets the embedded copy up: its log, its thread names and CS's switches. Main thread, at plugin load: another plugin's election may
	* activate this copy before CS hears of kPostLoad.
	*/
	void Prepare();

	/**
	* @brief Runs the election and connects CS as the renderer. Main thread, at kPostLoad, when every plugin is loaded and Main's init has not made
	* the JobThreads. Fatal when the provider is older than CS needs, when another plugin is the renderer, or when Skyrim's job lists
	* could not be taken over on a game version CS supports.
	*/
	void Connect();

	/** @brief The elections of the other plugins still count on this copy when CS itself does not start. Main thread, at kPostLoad. */
	void ElectOnly();

	struct Connection
	{
		const TSF_Api* api = nullptr;
		TSF_Client client = nullptr;
		const TSF_EngineJobsApi* engineJobs = nullptr;
		unsigned hotThreads = 0;  // CS's own, without the main thread
	};
	/**
	* @brief CS's connection. A use before kPostLoad connects at that moment, among the copies loaded so far, and logs it: nothing is held back
	* for the election, so nothing can wait for it. Any thread.
	*/
	const Connection& Get();
}
