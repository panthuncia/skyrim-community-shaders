#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

// Other SKSE mods that Community Shaders works around, each in its own file in this folder (docs/development/mod-compatibility.md).

namespace Compat
{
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

	/** @brief Main thread, at SKSE's kPostLoad, when every plugin is loaded. Logs the loaded ones. Later calls do nothing. */
	void Detect();

	/** @brief Any thread. False before Detect. */
	bool IsLoaded(Mod a_mod);

	/** @brief For logs. */
	std::string_view Name(Mod a_mod);

	std::wstring_view Dll(Mod a_mod);

	/**
	 * @brief The mods that use the Havok world from their own hooks or threads and were not checked against a Havok step beside the
	 * main passes. While one is loaded, every lane step runs inside its pass.
	 */
	std::span<const Mod> UncheckedHavokMods();
}
