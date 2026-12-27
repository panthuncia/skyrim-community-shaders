#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

// Other SKSE mods that Community Shaders works around. Each mod CS knows is detected once by its DLL, after every SKSE plugin has
// loaded. A mod's workaround goes in its own file in this folder (docs/development/mod-compatibility.md).

namespace Compat
{
	/** @brief The mods CS asks about, each detected by its DLL. */
	enum class Mod : std::uint8_t
	{
		Precision,
		ImmersiveEquipmentDisplays,
		SimpleDualSheath,
		ImprovedCamera,
		Cbpc,
		HdtSmp,
		ActiveRagdoll,
		Evlas,
		WindsweptTreeLod,
		DisplayTweaks,
		SplashesOfStorms,
		MoonAndStars,
		FlatMapMarkers,
		LocalMapUpgrade,
		LocalMapEnhanced,
		Count
	};

	/**
	 * @brief Main thread, at SKSE's kPostLoad (every SKSE plugin loaded): records which of these mods are loaded, and logs them and the others CS knows by name.
	 * Later calls do nothing.
	 */
	void Detect();

	/** @brief Any thread: whether a_mod's DLL was loaded at Detect. False before Detect. */
	bool IsLoaded(Mod a_mod);

	/** @brief The mod's display name, for logs. */
	std::string_view Name(Mod a_mod);

	/** @brief The DLL Detect looks for. */
	std::wstring_view Dll(Mod a_mod);

	/**
	 * @brief The mods that use the Havok world from their own hooks or threads and were not checked against a Havok step beside the
	 * main passes. While one is loaded, every lane step runs inside its pass.
	 */
	std::span<const Mod> UncheckedHavokMods();
}
