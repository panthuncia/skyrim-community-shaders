// DevBench's tool "communityshaders.dclf": test commands by their cs-test step names, queued for the next Present.
#include "Testing/Providers/Providers.h"

#if !defined(CS_RELEASE_PROFILE)

#	include "Testing/Testing.h"

#	if defined(DEVBENCH_BRIDGE_ENABLED)

#		include "Features/DeveloperTools.h"
#		include "Features/RemoteControl/DevBenchBridge.h"
#		include "Globals.h"
#		include "State.h"

#		include <DevBenchAPI.h>

namespace Testing::Providers
{
	namespace
	{
		/** @brief The host's listener thread. No exception may cross the C interface, and a_write is called exactly once. */
		void QueueCommand(void*, const char* a_argsJson, void* a_sink, DevBenchAPI::WriteFn a_write)
		{
			DevBenchBridge::NoteRequest("communityshaders.dclf");
			json out;
			try {
				json args = json::object();
				if (a_argsJson && *a_argsJson)
					args = json::parse(a_argsJson);
				if (!args.is_object())
					throw std::runtime_error("arguments must be a JSON object");
				if (const std::string command = args.value("command", std::string{}); command.empty()) {
					out = json{ { "error", "no command" } };
				} else {
					QueueCommandLine(command);
					// The frame stamp lets a caller see that later frames ran.
					out = json{ { "queued", command }, { "enqueued_at_frame", globals::state ? globals::state->frameCountAtomic.load(std::memory_order_relaxed) : 0u } };
				}
			} catch (const std::exception& e) {
				out = json{ { "error", "invalid request" }, { "detail", e.what() } };
			} catch (...) {
				out = json{ { "error", "unknown handler error" } };
			}
			// Exception text can hold bytes that are not UTF-8, which a strict dump would throw on.
			a_write(a_sink, out.dump(-1, ' ', false, json::error_handler_t::replace).c_str());
		}
	}

	void RegisterDevBenchTool()
	{
		auto* host = globals::features::developerTools.loaded ? DevBenchAPI::GetDevBenchInterface001() : nullptr;
		if (!host)
			return;
		static constexpr const char* kDescription =
			R"({"description":"Test harness commands, run at the next Present: <command>[=<arg>] with a cs-test step name (tools/cs-test/README.md), such as shot=<name>, mark[=label], feature=<ShortName>=0|1, pov=first|third, draw=0|1, signal=<name>, dclf:<toggle>=0|1 (a live DCLF toggle), dclf:cull=<mode>, org:rebuild, org:reload-shaders[=all|=<file>]; any other line is a console command. -> {queued, enqueued_at_frame}","inputSchema":{"type":"object","properties":{"command":{"type":"string"}},"required":["command"]}})";
		host->RegisterTool("communityshaders.dclf", kDescription, &QueueCommand, nullptr);
	}
}

#	else

namespace Testing::Providers
{
	void RegisterDevBenchTool() {}
}

#	endif

#endif
