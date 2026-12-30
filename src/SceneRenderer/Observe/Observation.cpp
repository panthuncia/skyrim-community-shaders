// The run's Observation, read from the switches once on first use.
#include "SceneRenderer/Observe/Observation.h"

#include "Utils/Switches.h"

namespace DCLF::Diagnostics
{
	namespace
	{
		Observation Read()
		{
			Observation o;
			o.parity = ::Switches::On("CS_DCLF_PARITY");
			o.stats = ::Switches::On("CS_DCLF_STATS");
			o.profile = ::Switches::On("CS_DCLF_PROFILE");
			o.releaseGuard = ::Switches::On("CS_DCLF_RELEASE_GUARD");
			o.lifetimeCheck = ::Switches::On("CS_DCLF_LIFETIME_CHECK");
			return o;
		}
	}

	const Observation& Observe()
	{
		static const Observation observation = Read();
		return observation;
	}
}
