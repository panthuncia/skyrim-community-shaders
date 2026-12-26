// The test commands "imagespace.printscreen" and "imagespace.save": what the keyboard and the engine's own saves ask for.
#include "Testing/Providers/Providers.h"

#if !defined(CS_RELEASE_PROFILE)

#	include "Testing/Testing.h"

namespace Testing::Providers
{
	void RegisterImageSpace()
	{
		RegisterFeatureCommand("imagespace", "printscreen", [](const std::string&, std::string& a_error) {
			auto* controls = RE::MenuControls::GetSingleton();
			if (!controls || !controls->screenshotHandler) {
				a_error = "no screenshot handler";
				return false;
			}
			controls->screenshotHandler->screenshotQueued = true;
			return true;
		});
		RegisterFeatureCommand("imagespace", "save", [](const std::string& a_arg, std::string& a_error) {
			// The save request pump's codes (SE 34859 / AE 35769 queues one): QuickSaveLoadHandler's quicksave, the autosave handler's.
			const std::uint32_t code = a_arg == "quick" ? 0xF0000200u : a_arg == "auto" ? 0xF0000040u :
			                                                                              0u;
			auto* manager = RE::BGSSaveLoadManager::GetSingleton();
			if (!code || !manager) {
				a_error = "not quick or auto, or no save manager";
				return false;
			}
			using Queue = void (*)(RE::BGSSaveLoadManager*, std::uint32_t);
			reinterpret_cast<Queue>(REL::RelocationID(34859, 35769).address())(manager, code);
			return true;
		});
	}
}

#endif
