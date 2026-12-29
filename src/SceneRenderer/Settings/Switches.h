#pragma once

#include "SceneRenderer/Api/Settings.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace SceneRenderer
{
	/**
	 * @brief Every CS_* switch Core reads, in the startup summary's order. Each is a row of the switch table (src/Utils/SwitchTable.h), which
	 * has its description. Features register their own and read them by Api::SwitchId.
	 */
	enum class Switch : std::uint8_t
	{
		// Features: unset is DCLF's full featureset; the startup log names a run that narrows one.
		Shrink,
		Cull,
		CpuPipeline,
		CpuBatch,
		PlainSnowSparkle,
		FoliageVisbuf,

		// Parity checks: a live path against a from-scratch reference, logging each mismatch.
		Parity,
		PlayerParity,

		// Diagnostics: stats, shader debugging, and probes. See dclf-validation.md, "Probes and diagnostics".
		Stats,
		PassStats,
		Profile,
		ShaderDebug,
		ShaderSourceDir,
		StageDump,
		ReleaseGuard,
		LifetimeCheck,
		CoverageStrict,
		FoliageCheck,

		Count
	};

	/**
	 * @brief From the environment, else from CommunityShaders-DCLF.ini in CommonLib's log folder (flat NAME=value lines), else empty. The file
	 * is there because Mod Organizer 2 hands the game its own environment block. Every switch is read once, on first use of any, so none can
	 * change under a running frame.
	 */
	const std::string& SwitchValue(Switch a_switch);

	/** @brief Set to "1". */
	bool SwitchEnabled(Switch a_switch);

	/** @brief Anything but "0", unset included. */
	inline bool SwitchOnUnlessZero(Switch a_switch) { return SwitchValue(a_switch) != "0"; }

	/** @brief Main thread, at install. Fails the install for a taken name. */
	Api::SwitchId RegisterSwitch(const Api::FeatureSwitch& a_switch, std::string_view a_feature);
	/** @brief Main thread, once every feature and integration registered its switches (Api::FeatureSwitchesRegistered). */
	void NoteFeatureSwitchesRegistered();
	/** @brief Any parity or diagnostic switch other than the shader build's is set to something but 0. Sets the report pace. */
	bool AnyObserverSwitch();
	std::string_view SwitchName(Switch a_switch);
	/** @brief Any thread after registration. */
	const std::string& SwitchValue(Api::SwitchId a_switch);
	/** @brief Set to "1". */
	bool SwitchEnabled(Api::SwitchId a_switch);
	/** @brief Any thread after registration. For readers outside the feature that have no id. */
	const std::string& RegisteredSwitchValue(std::string_view a_name);

	/** @brief The SKSE log directory, outside MO2's virtual file system. */
	std::filesystem::path SwitchesDirectory();

	/** @brief NAME=value for the startup log. An unknown CS_DCLF_* name is listed as unknown, so a typo never silently does nothing. */
	std::string SwitchSummary();

	/** @brief NAME=value or empty. The startup log names a reduced run, so a measurement cannot silently leave a feature out. */
	std::string ReducedFeatures();
}
