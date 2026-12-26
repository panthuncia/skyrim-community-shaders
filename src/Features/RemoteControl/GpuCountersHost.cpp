#include "Features/RemoteControl/GpuCountersHost.h"

#include "Globals.h"
#include "State.h"
#include "Utils/FileSystem.h"

namespace GpuCounters::Host
{
	std::uint64_t FrameCount()
	{
		return globals::state->frameCount;
	}

	std::filesystem::path LogDirectory()
	{
		return Util::PathHelpers::GetLogPath().parent_path();
	}

	const char* BuildHint()
	{
		return "configure with -DNVPERF_SUPPORT=ON -DNVPERF_SDK_ROOT=<sdk>";
	}
}
