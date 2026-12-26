// The test command "physicalsky.lightning=<seed>": a discharge from that seed, as the New Lightning button starts one.
#include "Testing/Providers/Providers.h"

#if !defined(CS_RELEASE_PROFILE)

#	include "Features/PhysicalSky.h"
#	include "Globals.h"
#	include "Testing/Testing.h"

#	include <charconv>

namespace Testing::Providers
{
	void RegisterPhysicalSky()
	{
		RegisterFeatureCommand("physicalsky", "lightning", [](const std::string& a_arg, std::string& a_error) {
			uint32_t seed = 0;
			const auto [end, error] = std::from_chars(a_arg.data(), a_arg.data() + a_arg.size(), seed);
			if (a_arg.empty() || error != std::errc{} || end != a_arg.data() + a_arg.size()) {
				a_error = fmt::format("lightning takes a seed, not '{}'", a_arg);
				return false;
			}
			globals::features::physicalSky.lightning.RequestTrigger(seed);
			return true;
		});
	}
}

#endif
