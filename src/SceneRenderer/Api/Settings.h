#pragma once

#include <cstdint>
#include <functional>
#include <string_view>

namespace SceneRenderer::Api
{
	enum class SwitchKind : std::uint8_t
	{
		Feature,
		Parity,
		Diagnostic,
		Test,
		Other,
	};

	/** @brief Which values of a switch count as a reduced featureset in the startup log. */
	enum class SwitchReduced : std::uint8_t
	{
		Never,      // not a feature
		UnlessOne,  // on when unset or "1"
		Zero,       // off only with "0"
	};

	struct SwitchId
	{
		std::uint32_t index = ~0u;
		explicit operator bool() const { return index != ~0u; }
	};

	struct FeatureSwitch
	{
		std::string_view name;  // CS_DCLF_...
		SwitchKind kind = SwitchKind::Feature;
		SwitchReduced reduced = SwitchReduced::Never;
		std::string_view description;
	};

	/** @brief The features' switches: name, lower-case kind, whether it is on by default (a feature that only "0" turns off), description. */
	void ForEachFeatureSwitch(const std::function<void(std::string_view, std::string_view, bool, std::string_view)>& a_row);

	bool FeatureSwitchesRegistered();
}
