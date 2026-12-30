// DevBench's tool "communityshaders.dclf": test commands by their cs-test step names, queued for the next Present.
#include "Testing/Providers/Providers.h"

#if !defined(CS_RELEASE_PROFILE)

#	include "Testing/Testing.h"

#	if defined(DEVBENCH_BRIDGE_ENABLED)

#		include "Features/DeveloperTools.h"
#		include "Features/RemoteControl/DevBenchBridge.h"
#		include "Globals.h"
#		include "State.h"

namespace Testing::Providers
{
	namespace
	{
		json QueueCommand(const json& a_args)
		{
			const std::string command = a_args.value("command", std::string{});
			if (command.empty())
				return json{ { "error", "no command" } };
			QueueCommandLine(command);
			// The frame stamp lets a caller see that later frames ran.
			return json{ { "queued", command }, { "enqueued_at_frame", globals::state ? globals::state->frameCountAtomic.load(std::memory_order_relaxed) : 0u } };
		}

		constexpr DevBenchBridge::Tool kTool{ "communityshaders.dclf", &QueueCommand,
			R"({"description":"Test harness commands, run at the next Present: <command>[=<arg>] with a cs-test step name (tools/cs-test/README.md), such as shot=<name>, mark[=label], feature=<ShortName>=0|1, pov=first|third, draw=0|1, signal=<name>, dclf:pipeline=<auto|gpu|cpu>, org:rebuild, org:reload-shaders[=all|=<file>]; any other line is a console command. -> {queued, enqueued_at_frame}","inputSchema":{"type":"object","properties":{"command":{"type":"string"}},"required":["command"]}})" };
	}

	void RegisterDevBenchTool()
	{
		if (globals::features::developerTools.loaded)
			DevBenchBridge::Register(kTool);
	}
}

#	else

namespace Testing::Providers
{
	void RegisterDevBenchTool() {}
}

#	endif

#endif
