// The test commands "rayscene.verify" and "rayscene.census", and the wait "rayscene" for their answers.
#include "Testing/Providers/Providers.h"

#if !defined(CS_RELEASE_PROFILE)

#	include "Features/DrawcallLimitFix/Features/RayScene/RayStructures.h"
#	include "Features/DrawcallLimitFix/Features/RayScene/RayVerify.h"
#	include "Testing/Testing.h"

namespace Testing::Providers
{
	void RegisterRayScene()
	{
		using namespace DCLF::Features::RayScene;
		RegisterFeatureCommand("rayscene", "verify", [](const std::string& a_arg, std::string& a_error) {
			if (a_arg != "smoke")
				return AskVerify(a_arg, a_error);
			AskSmoke();
			return true;
		});
		RegisterFeatureCommand("rayscene", "census", [](const std::string&, std::string&) {
			AskCensus();
			return true;
		});
		RegisterWait("rayscene", [] { return SmokeAnswered() && CensusAnswered() && VerifyAnswered(); });
	}
}

#endif
