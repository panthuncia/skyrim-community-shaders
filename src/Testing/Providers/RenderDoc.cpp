// The test command "renderdoc.capture": captures the next frame (or the configured count), as the panel's button does.
#include "Testing/Providers/Providers.h"

#if !defined(CS_RELEASE_PROFILE)

#	include "Features/RenderDoc.h"
#	include "Testing/Testing.h"

namespace Testing::Providers
{
	void RegisterRenderDoc()
	{
		RegisterFeatureCommand("renderdoc", "capture", [](const std::string&, std::string& a_error) {
			if (RenderDoc::GetSingleton()->CaptureNow())
				return true;
			a_error = "RenderDoc could not start a capture (see the log)";
			return false;
		});
	}
}

#endif
