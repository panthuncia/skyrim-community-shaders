// The test command "emat.terrain-pages=on|direct|broken": a test compares land drawn through the pages with land that blends its
// layers itself, at one view.
#include "Testing/Providers/Providers.h"

#if !defined(CS_RELEASE_PROFILE)

#	include "Features/ExtendedMaterials.h"
#	include "Features/ExtendedMaterials/TerrainPages.h"
#	include "Globals.h"
#	include "Testing/Testing.h"

#	include <optional>

namespace Testing::Providers
{
	void RegisterExtendedMaterials()
	{
		RegisterFeatureCommand("emat", "terrain-pages", [](const std::string& a_arg, std::string& a_error) {
			using Mode = TerrainPages::TestMode;
			const auto mode = a_arg == "on" ? std::optional(Mode::Pages) : a_arg == "direct" ? std::optional(Mode::Direct) :
			                                                           a_arg == "broken"     ? std::optional(Mode::Broken) :
			                                                                                   std::nullopt;
			if (!mode) {
				a_error = "on, direct or broken";
				return false;
			}
			const auto& pages = globals::features::extendedMaterials.terrainPages;
			if (!pages) {
				a_error = "the terrain virtual texture is off";
				return false;
			}
			pages->SetTestMode(*mode);
			return true;
		});
	}
}

#endif
