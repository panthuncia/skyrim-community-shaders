#include "PhysicalSky.h"
#include "Snapshot/EngineReads.h"
#include "Snapshot/FrameCamera.h"
#include "Snapshot/Publication.h"

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <charconv>
#include <cmath>
#include <imgui_stdlib.h>
#include <set>

#include "CSEditor/EditorWindow.h"
#include "CSEditor/SceneManager/SceneSettingsContextRules.h"
#include "CSEditor/SceneManager/SceneWidgetInterceptor.h"
#include "Effects11.h"
#include "Features/PhysicalSky/ORGCloudInputs.h"
#include "Features/PhysicalSky/ORGCloudMaps.h"
#include "Features/PhysicalSky/ORGPhysicalSky.h"
#include "Features/PhysicalSky/ORGVolumetricClouds.h"
#include "Features/PhysicalSky/PhysicalSkyInternal.h"
#include "Features/ViewAtmosphere.h"
#include "I18n/I18n.h"
#include "LinearLighting.h"
#include "PhysicalSky/MoonTexture.h"
#include "PostProcessing/ColorSpace.h"
#include "PostProcessingMode.h"
#include "RenderGraph/Frame/Variables.h"
#include "SkySync.h"
#if !defined(CS_RELEASE_PROFILE)
#	include "Testing/Testing.h"
#endif

#include "I18n/I18n.h"
#include "State.h"

#define I18N_KEY_PREFIX "feature.physical_sky."
#include "Util.h"
#include "Utils/DebugSection.h"
#include "Utils/ThreadSide.h"

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	PhysicalSky::WorldspaceInfo,
	zBottom)

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	TexNdfSettings,
	heightPath,
	modelingPath)

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	NdfNoiseParameters,
	type, seed, frequency, octaves, persistence, lacunarity, contrast, bias, repetitions, responseExponent)

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	CloudNoiseBand,
	frequency, octaves, persistence, exponent, contrast, bias, perlinMix)

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	CloudNoiseSettings,
	skipShapeNoise, useVoxelNoise, procedural, seed, shape, warp, warpCorrelation)

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	NdfNoiseInput,
	parameters, texturePath)

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	NdfNoiseLayer,
	noise, frequency, exponent, offset, range)

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	NdfGenerationParameters,
	primary, secondary, coverageGain, modeling, modelingGain, heightVariation,
	heightAuxiliaryRange, bottomTypeRange, baseHeight, bottomTypeExponent, heightFromCoverage,
	localBlendMode, localModelingWeight, localHeightWeight, localWindScale, windOffset)

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	ProceduralNdfSettings,
	parameters, noise, local, localMaskPath)

void to_json(nlohmann::json& j, const NdfSettings& value)
{
	j = { { "version", 3 }, { "type", value.type }, { "texture", value.texture }, { "procedural", value.procedural }, { "localCloud", value.localCloud }, { "localTexelSize", value.localTexelSize } };
}

void from_json(const nlohmann::json& j, NdfSettings& value)
{
	value = {};
	if (j.value("version", 0u) != 2u && j.value("version", 0u) != 3u)
		return;
	value.type = j.value("type", NdfType::Procedural) == NdfType::Texture ? NdfType::Texture : NdfType::Procedural;
	value.texture = j.value("texture", TexNdfSettings{});
	value.procedural = j.value("procedural", ProceduralNdfSettings{});
	value.localCloud = j.value("localCloud", SceneBlend{});
	value.localTexelSize = j.value("localTexelSize", 32.f);
}

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	LowCloudSettings,
	ndfAltitudeOffset,
	ndfAltitudeScale,
	curvatureRadius,
	ndfScale,
	bottomSpreadScale,
	bottomSpreadHeight,
	bottomSoftness,
	bottomSoftnessHeight,
	topExpansionScale,
	densityScale)

void to_json(nlohmann::json& j, const CirrusSettings& value)
{
	j = { { "enabled", value.enabled }, { "altitude", value.altitude }, { "uvSize", value.uvSize }, { "densityScale", value.densityScale }, { "weather", value.weather } };
}

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	MidCloudSettings,
	enabled, altitude, thickness, densityScale, uvSize, edgeSoftness,
	cellFrequency, cellStrength, stratusCellStrength, warpStrength, detailScale, detailMode, heightPower, bands, weather)

void from_json(const nlohmann::json& j, CirrusSettings& value)
{
	value = {};
	value.enabled = j.value("enabled", value.enabled);
	value.altitude = j.value("altitude", value.altitude);
	value.uvSize = j.value("uvSize", value.uvSize);
	value.densityScale = j.value("densityScale", value.densityScale);
	if (j.contains("weather") && SceneBlend::IsValid(j["weather"]))
		value.weather = j["weather"].get<SceneBlend>();
}

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	CloudLightingSettings,
	brightness,
	sunExtinction,
	viewExtinction,
	dropletDiameter,
	phaseForwardG,
	phaseBackwardG,
	msAlbedo,
	msStrength,
	msBoundaryWidth,
	ambientStrength,
	scatterDensityThreshold,
	scatterDensityPower,
	cirrusLightThickness)

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	CloudWindSettings,
	lowVelocity, highVelocity, development, disturbance)

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	CloudLayer,
	low,
	middle,
	cirrus,
	lighting,
	wind)

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	PhysicalSky::Settings::LightningSettings,
	rate, distanceRange, radius, cloudLuminance, channelLuminance, channelRadius,
	strokeCount, strokeDuration, strokeInterval, strokeDecay,
	groundChance, cloudBaseChance, color)

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	PhysicalSky::Settings,
	enabled,
	enableAllExteriorCells,
	forceEnableAllInteriorCells,
	overrideDirLight,
	lightSkyStatics,
	skyStaticsBrightness,
	halfResApShadow,
	vanillaMix,
	trMix,
	apLumMix,
	apTrMix,
	cloudShadowRemapRange,
	sunlightColor,
	masserColor,
	secundaColor,
	proceduralSun,
	sunDiskRad,
	masserDiskRad,
	secundaDiskRad,
	masserDiscMatchLight,
	secundaDiscMatchLight,

	worldspaceWhitelist,
	groundAlbedo,
	planetRadius,
	atmosphereRadius,
	rayleighFalloff,
	rayleighScatter,
	rayleighScatterAP1,
	aerosolType,
	aerosolLoading,
	aerosolHumidity,
	aerosolFalloff,
	aerosolPhaseG,
	aerosolScatter,
	aerosolAbsorption,
	ozoneAltitude,
	ozoneThickness,
	ozoneAbsorption,
	ozoneAbsorptionAP1,
	fallbackZBottom,
	enableVanillaClouds,
	cloudRelightMix,
	cloudOriginalMix,
	silverLiningMix,
	silverLiningSpread,
	enableVolumetricClouds,
	lightningIntensity,
	lightning,
	rayMarchRange,
	shadowVolumeRange,
	marchStepScale,
	cloudBlurRadius,
	cloudAmbientSHOnly,
	cloudHalfResTrace,
	cloudFastReconstruction,
	cloudCascadeShadows,
	cloudMap,
	cloudLayer,
	cloudNoise,
	voxelClouds,
	supercellStorms)

using PhysicalSkyDetail::ClampLightColor;
using PhysicalSkyDetail::GetCurrentWorldspaceEditorID;
using PhysicalSkyDetail::GetWorkingLuminance;
using PhysicalSkyDetail::sceneAerosolPicker;

namespace
{
	// The settings UI's live reads, and the capture's. The frame reads the worldspace from PhysicalSky::Block.
	RE::TESWorldSpace* GetCurrentWorldspace()
	{
		auto* tes = CS_ENGINE_READ(TES, Other, globals::game::tes);
		if (!tes)
			tes = CS_ENGINE_READ(TES, Other, RE::TES::GetSingleton());
		auto* player = CS_ENGINE_READ(Player, Other, RE::PlayerCharacter::GetSingleton());
		auto* cell = player ? player->GetParentCell() : nullptr;

		auto* worldspace = tes ? tes->GetRuntimeData2().worldSpace : nullptr;
		if (!worldspace && cell)
			worldspace = cell->GetRuntimeData().worldSpace;

		return worldspace;
	}

	// Transform a float3 color/coefficient by a 3x3 color space matrix stored in a 4x4 Matrix
	float3 TransformColor(const float3& v, const DirectX::SimpleMath::Matrix& m)
	{
		return {
			v.x * m._11 + v.y * m._12 + v.z * m._13,
			v.x * m._21 + v.y * m._22 + v.z * m._23,
			v.x * m._31 + v.y * m._32 + v.z * m._33
		};
	}

	/** @brief Floor on a moon texture channel's mean, relative to its luminance, so a channel the texture lacks cannot blow up its gain. */
	constexpr float kMinDiscChannelShare = 0.01f;
	/** @brief moonDiscRadiance.w modes, matching Sky.hlsl: radiance per texture colour, weather-glare tinted, or the vanilla disc. */
	constexpr float kDiscModeLight = 0.f;
	constexpr float kDiscModeGlare = 1.f;
	constexpr float kDiscModeVanilla = -1.f;

	/** @brief The texture a moon's mesh has bound, and its full-moon texture. Game thread, in the capture. Empty for none. */
	std::pair<std::string, std::string> MoonTextures(const RE::Moon* moon)
	{
		// The bound texture rather than the phase's: the engine only swaps it while the moon is faded out
		auto* property = moon && moon->moonMesh ? skyrim_cast<RE::BSSkyShaderProperty*>(moon->moonMesh->GetGeometryRuntimeData().shaderProperty.get()) : nullptr;
		const auto* bound = property ? property->GetBaseTexture() : nullptr;
		if (!bound)
			return {};
		return { std::string(bound->name.c_str()), std::string(moon->stateTextures[RE::Moon::Phases::Phase::kFull].c_str()) };
	}

	/**
	* @brief Re-measures a moon when its bound texture changes; fullMean stays zero when it or the full-moon texture is unreadable.
	* The textures measure on a job. Until both are ready the moon keeps what it had, or upstream's fallback (phase 1, the vanilla
	* disc) before its first measurement.
	*/
	void UpdateMoonPhotometry(PhysicalSky::MoonPhotometry& photometry, const std::string& boundPath, const std::string& fullPath, bool linearLighting)
	{
		if (boundPath == photometry.texturePath)
			return;
		if (boundPath.empty()) {
			photometry = {};
			return;
		}
		const auto full = MoonTexture::GetMeanColor(fullPath, linearLighting);
		const auto current = MoonTexture::GetMeanColor(boundPath, linearLighting);
		if (!full.ready || !current.ready)
			return;
		photometry = { .texturePath = boundPath };
		const float fullLuminance = full.color ? GetWorkingLuminance(*full.color) : 0.f;
		if (current.color && fullLuminance > 0.f) {
			photometry.phase = GetWorkingLuminance(*current.color) / fullLuminance;
			photometry.fullMean = *full.color;
			photometry.currentMean = *current.color;
		}
	}

	/** @brief Solid angle of a square sky billboard whose half-width subtends the given angle. */
	float GetBillboardSolidAngle(float halfAngle)
	{
		const float halfTan = std::tan(halfAngle);
		const float halfTanSq = halfTan * halfTan;
		return 4.f * std::asin(halfTanSq / (1.f + halfTanSq));
	}
}

namespace PhysicalSkyDetail
{
	std::string GetCurrentWorldspaceEditorID()
	{
		auto* worldspace = GetCurrentWorldspace();
		if (!worldspace)
			return {};

		return worldspace->GetFormEditorID();
	}

	/** @brief Zeroes negative or non-finite channels of a light color, since light cannot be negative. */
	void ClampLightColor(float3& color)
	{
		for (float* channel : { &color.x, &color.y, &color.z })
			*channel = std::isfinite(*channel) ? std::max(*channel, 0.f) : 0.f;
	}

	/** @brief Luminance of a linear sRGB color in the active working gamut, matching Color::RGBToLuminance. */
	float GetWorkingLuminance(const float3& color)
	{
		if (globals::features::linearLighting.IsACEScgActive()) {
			static const auto matrix = getWhiteAdaptedRGBMatrix("sRGB", "ACEScg");
			const auto working = TransformColor(color, matrix);
			return working.x * 0.2722287168f + working.y * 0.6740817658f + working.z * 0.0536895174f;
		}
		return color.x * 0.2125f + color.y * 0.7154f + color.z * 0.0721f;
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

PhysicalSky::PhysicalSky()
{
	settings.enabled.Bind(CS::SettingRegistry::Declare("PhysicalSky.enabled"));
	settings.enableVolumetricClouds.Bind(CS::SettingRegistry::Declare("PhysicalSky.enableVolumetricClouds"));
	settings.forceEnableAllInteriorCells.Bind(CS::SettingRegistry::Declare("PhysicalSky.forceEnableAllInteriorCells"));
}

void PhysicalSky::DataLoaded()
{
	cloudStormManager.LoadInstances();
	voxelCloudManager.LoadInstances();
#if !defined(CS_RELEASE_PROFILE)
	// For test runs: "call physicalsky.lightning=<seed>" starts a discharge from that seed, as the New Lightning button does.
	::Testing::RegisterFeatureCommand("physicalsky", "lightning", [this](const std::string& a_arg, std::string& a_error) {
		uint32_t seed = 0;
		const auto [end, error] = std::from_chars(a_arg.data(), a_arg.data() + a_arg.size(), seed);
		if (a_arg.empty() || error != std::errc{} || end != a_arg.data() + a_arg.size()) {
			a_error = fmt::format("lightning takes a seed, not '{}'", a_arg);
			return false;
		}
		lightning.RequestTrigger(seed);
		return true;
	});
#endif
	if (!globals::features::skySync.loaded) {
		failedLoadedMessage = T("feature.physical_sky.sky_sync_required", "Sky Sync is required for Physical Sky to function.");
		loaded = false;
	}
}

void PhysicalSky::RestoreDefaultSettings()
{
	settings = {};
	// The scene picker mirrors the inputs it seeds from, so it goes back with them.
	sceneAerosolPicker = {};
}

void PhysicalSky::LoadSettings(json& o_json)
{
	// The aerosol mixture, loading and humidity are authoring inputs: the value the shader reads and
	// the scene layer blends is the coefficient triple they resolve to. A document that moves one of
	// the three (a config, a preset, a feature override) therefore has to re-derive that triple,
	// while a document carrying only the scene layer's own values leaves the inputs alone - which is
	// what keeps a blend of the inputs from overwriting the blend of the coefficients.
	const auto loadedType = settings.aerosolType;
	const auto loadedLoading = settings.aerosolLoading;
	const auto loadedHumidity = settings.aerosolHumidity;
	settings = o_json;
	settings.cloudBlurRadius = std::clamp(settings.cloudBlurRadius, 0, 2);
	settings.SanitizeLightning();
	for (auto* color : { &settings.sunlightColor, &settings.masserColor, &settings.secundaColor })
		ClampLightColor(*color);
	if (settings.aerosolType != loadedType ||
		settings.aerosolLoading != loadedLoading ||
		settings.aerosolHumidity != loadedHumidity)
		settings.ApplyAerosolOptics();
}

void PhysicalSky::SaveSettings(json& o_json)
{
	o_json = settings;
}

json PhysicalSky::GetSettingMapEntrySchemas() const
{
	return { { "worldspaceWhitelist", WorldspaceInfo{} } };
}

Aerosol::Optics PhysicalSky::Settings::GetAerosolOptics() const
{
	if (aerosolType > Aerosol::Type::Custom && aerosolType < Aerosol::Type::Count)
		return Aerosol::Evaluate(aerosolType, aerosolLoading, aerosolHumidity);
	return { aerosolScatter, aerosolAbsorption, aerosolPhaseG };
}

void PhysicalSky::Settings::ApplyAerosolOptics()
{
	// Custom already answers with the members, so this leaves an authored coefficient set untouched.
	const auto optics = GetAerosolOptics();
	aerosolScatter = optics.scatter;
	aerosolAbsorption = optics.absorption;
	aerosolPhaseG = optics.phaseG;
}

bool PhysicalSky::VolumetricCloudsEnabled() const
{
	return ORGPhysicalSky::FrameValue(settings.enableVolumetricClouds);
}

bool PhysicalSky::IsActive() const
{
	// Needs Linear Lighting, which only Post Processing mode runs. Interiors run only when forced on.
	if (!loaded || !ORGPhysicalSky::FrameValue(settings.enabled) || PostProcessingMode::Get() != PostProcessingMode::Mode::PostProcessing)
		return false;
	const auto& snapshot = Snapshot::Current();
	return settings.forceEnableAllInteriorCells || !snapshot || !snapshot->interior;
}

#undef I18N_KEY_PREFIX

void PhysicalSky::SetupResources()
{
	D3D11_TEXTURE2D_DESC mainDesc;
	REX::W32::AsReal(CS_ENGINE_READ(Renderer, Other, globals::game::renderer)->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN].texture)->GetDesc(&mainDesc);
	ORGPhysicalSky::MakeTextures(mainDesc);
	atmosphereLutCache.Invalidate();
	diskPhaseValid = false;
	SetupVolumetricResources();

	ORGPhysicalSky::Get().Setup();
	// After the managers made their maps.
	ORGCloudMaps::Get().Setup(*this);
	// The cloud renderer reads the generators' outputs.
	ORGVolumetricClouds::Get().SetInputSource(&ORGCloudInputs::Gather);
}

bool PhysicalSky::CloudInputsReady() const
{
	return !VolumetricCloudsEnabled() ||
	       (baseShapeNoise && cloudProfileLutSrv && cloudAdjustmentLut && ndfManager.texHeight && ndfManager.texModeling);
}

void PhysicalSky::ResolveSkyReplacement()
{
	ThreadSide::ExpectGame("Physical Sky's storm replacement lookup");
	auto spec = skyReplacementSpec.Load();
	if (spec == resolvedSpec)
		return;
	resolvedSpec = spec;
	if (!spec) {
		skyReplacement.Publish(nullptr);
		return;
	}
	auto resolved = std::make_shared<CloudStormManager::Replacement>(*spec);
	for (const auto formID : spec->referenceIds)
		if (auto* reference = RE::TESForm::LookupByID<RE::TESObjectREFR>(formID))
			resolved->references.push_back(reference);
	skyReplacement.Publish(std::move(resolved));
}

void PhysicalSky::Capture(Snapshot::Builder& a_builder)
{
	if (!globals::features::physicalSky.loaded)
		return;
	// The culls after this capture read the replacement Reset published.
	globals::features::physicalSky.ResolveSkyReplacement();
	Block block{};
	block.worldspace = GetCurrentWorldspaceEditorID();
	if (const auto* graphicsState = CS_ENGINE_READ(GraphicsState, CapturePoint, globals::game::graphicsState)) {
		block.screenWidth = graphicsState->screenWidth;
		block.screenHeight = graphicsState->screenHeight;
	}
	if (const auto* sky = CS_ENGINE_READ(Sky, CapturePoint, globals::game::sky); sky && sky->root) {
		const auto& viewer = sky->root->world.translate;
		block.skyRoot = true;
		block.sunTan = sky->sun ? Util::GetBillboardHalfTan(sky->sun->sunBase.get(), viewer, 0.f) : 0.f;
		block.masserTan = sky->masser ? Util::GetBillboardHalfTan(sky->masser->moonMesh.get(), viewer, 0.f) : 0.f;
		block.secundaTan = sky->secunda ? Util::GetBillboardHalfTan(sky->secunda->moonMesh.get(), viewer, 0.f) : 0.f;
	}
	if (const auto* sky = CS_ENGINE_READ(Sky, CapturePoint, globals::game::sky)) {
		std::tie(block.moonBoundTexture[0], block.moonFullTexture[0]) = MoonTextures(sky->masser);
		std::tie(block.moonBoundTexture[1], block.moonFullTexture[1]) = MoonTextures(sky->secunda);
	}
	if (const auto* shaderManager = CS_ENGINE_READ(ShaderManagerState, CapturePoint, globals::game::smState))
		if (auto* shadowSceneNode = shaderManager->shadowSceneNode[0])
			if (const auto& sunLight = shadowSceneNode->GetRuntimeData().sunLight; sunLight && sunLight->light)
				if (auto* dirLight = skyrim_cast<RE::NiDirectionalLight*>(sunLight->light.get())) {
					block.sunLight = true;
					block.sunLightDirection = dirLight->GetWorldDirection();
				}
	a_builder.Set(std::move(block));
}

void PhysicalSky::Reset()
{
	ThreadSide::ExpectRender("Physical Sky's frame state");
	// The adopted snapshot is Reset's only game input. Lightning and the cloud wind step by the render's game time, so they move
	// between two game updates as the camera does, and a dropped snapshot loses no time.
	const auto& snapshot = Snapshot::Current();
	const Block* frame = Snapshot::CurrentBlock<Block>();
	frameGameDelta = snapshot ? Snapshot::PresentationClock::StepGameTime(gameClock, *snapshot) : 0.0;
	static const std::string noWorldspace;
	const std::string& worldspaceID = frame ? frame->worldspace : noWorldspace;
	if (cloudAmbientWorldspace != worldspaceID) {
		cloudAmbientValid = false;
		cloudAmbientWorldspace = worldspaceID;
	}
	UpdateCloudWind();
	UpdateCloudStorm(worldspaceID);
	const bool volumetricCloudsActive = IsActive() && VolumetricCloudsEnabled();
	if (volumetricCloudsActive)
		ORGVolumetricClouds::WantScreenTargets();
	voxelCloudManager.Update(settings.voxelClouds, worldspaceID, volumetricCloudsActive);
	if (volumetricCloudsActive)
		localNdfManager.Update(settings.cloudMap, ndfTexManager, worldspaceID);
	const float2 lowAltitudeRange = settings.cloudLayer.low.GetNdfAltitudeRangeKm();
	const auto localAltitude = localNdfManager.GetAltitude();
	float lowCloudBaseKm = localAltitude.y > 0.f ? std::min(lowAltitudeRange.x, localAltitude.x * 0.001f) : lowAltitudeRange.x;
	float lowCloudTopKm = localAltitude.y > 0.f ? std::max(lowAltitudeRange.y, (localAltitude.x + localAltitude.y) * 0.001f) : lowAltitudeRange.y;
	if (cloudStormManager.Count()) {
		const auto stormAltitude = cloudStormManager.Altitude();
		lowCloudBaseKm = std::min(lowCloudBaseKm, stormAltitude.x * 0.001f);
		lowCloudTopKm = std::max(lowCloudTopKm, stormAltitude.y * 0.001f);
	}
	if (voxelCloudManager.Count()) {
		const auto voxelAltitude = voxelCloudManager.Altitude();
		lowCloudBaseKm = std::min(lowCloudBaseKm, voxelAltitude.x * 0.001f);
		lowCloudTopKm = std::max(lowCloudTopKm, voxelAltitude.y * 0.001f);
	}
	if (settings.cloudLayer.middle.enabled) {
		const auto altitude = settings.cloudLayer.middle.GetAltitudeRange();
		lowCloudBaseKm = std::min(lowCloudBaseKm, altitude.x * .001f);
		lowCloudTopKm = std::max(lowCloudTopKm, altitude.y * .001f);
	}
	const float traceBottomKm = settings.cloudLayer.cirrus.enabled ? std::min(lowCloudBaseKm, settings.cloudLayer.cirrus.GetAltitudeKm()) : lowCloudBaseKm;
	const float traceTopKm = settings.cloudLayer.cirrus.enabled ? std::max(lowCloudTopKm, settings.cloudLayer.cirrus.GetAltitudeKm()) : lowCloudTopKm;
	const float shadowBottomKm = settings.cloudLayer.low.GetShadowBottomKm(lowCloudBaseKm, settings.shadowVolumeRange, kShadowVolW);
	const float lowCloudThicknessKm = lowCloudTopKm - shadowBottomKm;
	auto& skySync = globals::features::skySync;
	// The light colours are published once, at the end, never cleared in between: the game side's Sky::Update reads them while this
	// runs on the render thread, and a cleared value there lit one snapshot with the weather's sunlight.
	// The storm replacement the culls read is published at the end the same way.
	std::optional<std::array<RE::NiColor, 3>> lightColors;
	struct Publish
	{
		PhysicalSky& sky;
		SkySync& skySync;
		const std::optional<std::array<RE::NiColor, 3>>& colors;
		~Publish()
		{
			skySync.PublishWorkingLightColors(colors);
			sky.skyReplacementSpec.Publish(sky.cbData.enabled ? sky.cloudStormManager.CurrentReplacement() : nullptr);
		}
	} publish{ *this, skySync, lightColors };

	auto& linearLighting = globals::features::linearLighting;

	// Sky Sync's results for this snapshot (its update runs game-side, in Sky::Update).
	const auto* skyFrame = Snapshot::CurrentBlock<SkySync::Block>();
	const SkySync::Block skyBlock = skyFrame ? *skyFrame : SkySync::Block{};
	// World-space directions, as Sky Sync's capture computed them.
	const auto sunDir = skyBlock.rawDirections[static_cast<int>(SkySync::Caster::Sun)];
	// What the sky needs besides its toggle, for Atmosphere and Fog's composite (RendersWhenEnabled). Outside Post Processing mode
	// IsActive is false and the shaders get an all-zero sky, so the shared volume must not run either.
	const bool usable = loaded && PostProcessingMode::Get() == PostProcessingMode::Mode::PostProcessing &&
	                    !globals::features::effects11.OwnsFeature(E11Handoff::Feature::PhysicalSky) && CloudInputsReady() && skySync.loaded &&
	                    skySync.settings.Enabled;
	bool allGood = IsActive() && usable;

	// check worldspace
	bool worldspaceEnabled = false;
	bool inInterior = false;
	// No sky before the first snapshot, as in the main and loading menus and on a flat world map.
	bool menuArtOpen = !frame || snapshot->menus.main || snapshot->menus.loading || (snapshot->menus.map && globals::state->flatWorldMapLoaded);

	std::map<std::string, WorldspaceInfo>::const_iterator worldspaceIt = settings.worldspaceWhitelist.end();
	float zBottom = settings.fallbackZBottom;
	inInterior = snapshot && snapshot->interior;
	if (!worldspaceID.empty()) {
		worldspaceIt = settings.worldspaceWhitelist.find(worldspaceID);
		worldspaceEnabled = worldspaceIt != settings.worldspaceWhitelist.end();
		if (worldspaceEnabled)
			zBottom = worldspaceIt->second.zBottom;
	}
	const bool here = (inInterior ? static_cast<bool>(settings.forceEnableAllInteriorCells) : worldspaceEnabled || settings.enableAllExteriorCells) && !menuArtOpen;
	allGood &= here;
	// Read by Sky Sync's next update: a vanilla interior has no sun direction until it is asked for.
	skySync.interiorCelestialsRequested.store(allGood && inInterior, std::memory_order_relaxed);
	const bool hasSun = sunDir.SqrLength() != 0.0f;
	rendersWhenEnabled = usable && here && hasSun;

	if (!allGood || !hasSun) {
		lightning.Update(*this, worldspaceID, false);
		// Some shader paths read cloud shadow and lightning fields without checking enabled, so clear them all
		cbData = {};
		volMainHistoryValid = false;
		cloudAmbientValid = false;
		return;
	}

	// texDim is the size of the screen targets the passes address their pixels against, frameDim the render area in them. Native
	// mode's world targets are the render size, so the two are the same there.
	float2 res{ static_cast<float>(frame->screenWidth), static_cast<float>(frame->screenHeight) };
	float2 dynres = Util::RenderSize();
	// Before the first render size is adopted, the whole screen.
	if (!dynres.x || !dynres.y)
		dynres = res;
	if (RenderGraph::Frame::Vars::WorldAtRender())
		res = dynres;

	const auto masserDir = skyBlock.rawDirections[static_cast<int>(SkySync::Caster::Masser)];
	const auto secundaDir = skyBlock.rawDirections[static_cast<int>(SkySync::Caster::Secunda)];

	// Wide gamut support: when ACEScg is active, transform color parameters
	// from sRGB gamut to AP1 gamut so that the LUTs are natively generated in AP1 space.
	// Spectral scattering/absorption coefficients use pre-computed AP1 band-averaged
	// values (from CIE 1931 spectral integration) rather than color-space matrix
	// transforms, since they represent wavelength-dependent physical quantities,
	// not tristimulus colors.
	bool wideGamut = linearLighting.IsACEScgActive();
	auto sRGBToWorkingGamut = [wideGamut](float3 v) -> float3 {
		if (!wideGamut)
			return v;
		static auto mat = getWhiteAdaptedRGBMatrix("sRGB", "ACEScg");
		return TransformColor(v, mat);
	};

	const bool linearLightingActive = linearLighting.IsLinearLightingActive();
	// The moons' textures from the snapshot: the capture reads the sky, the measurement runs here.
	for (std::size_t moon = 0; moon < moonPhotometry.size(); ++moon)
		UpdateMoonPhotometry(moonPhotometry[moon], frame ? frame->moonBoundTexture[moon] : std::string{}, frame ? frame->moonFullTexture[moon] : std::string{}, linearLightingActive);
	// Moonlight never drops below Sky Sync's New Moon Intensity, as the vanilla moonlight it replaces does.
	// A moon with no direction this frame (hidden) lights nothing.
	const float newMoonIntensity = skySync.settings.NewMoonIntensity.Adopted();
	const float newMoonFloor = std::isfinite(newMoonIntensity) ? std::clamp(newMoonIntensity, 0.f, 1.f) : 0.f;
	const float3 masserLight = sRGBToWorkingGamut(settings.masserColor) * std::max(moonPhotometry[0].phase, newMoonFloor);
	const float3 secundaLight = sRGBToWorkingGamut(settings.secundaColor) * std::max(moonPhotometry[1].phase, newMoonFloor);

	if (cbData.zBottom != zBottom)
		cloudAmbientValid = false;
	cbData = {
		.texDim = res,
		.rcpTexDim = float2(1.0f) / res,
		.frameDim = dynres,
		.rcpFrameDim = float2(1.0f) / dynres,
		.sunDir = { sunDir.x, sunDir.y, sunDir.z },
		.sunlightColor = sRGBToWorkingGamut(settings.sunlightColor),
		.trMix = settings.trMix,
		.masserDir = { masserDir.x, masserDir.y, masserDir.z },
		.apLumMix = settings.apLumMix,
		.masserColor = masserDir.SqrLength() > 0.f ? masserLight : float3(0.f),
		.apTrMix = settings.apTrMix,
		.secundaDir = { secundaDir.x, secundaDir.y, secundaDir.z },
		.secundaColor = secundaDir.SqrLength() > 0.f ? secundaLight : float3(0.f),
		.enabled = allGood,
		.directionalLightEnabled = skyBlock.active,
		.vanillaMix = settings.vanillaMix,
		.zBottom = zBottom,
		.rPlanet = settings.planetRadius / Util::Units::GAME_UNIT_TO_KM,
		.rAtmosphere = settings.atmosphereRadius / Util::Units::GAME_UNIT_TO_KM,
		.groundAlbedo = sRGBToWorkingGamut(settings.groundAlbedo),
		.cloudShadowRemapRange = settings.cloudShadowRemapRange,
		.aerosolFalloff = settings.aerosolFalloff * Util::Units::GAME_UNIT_TO_KM,
		// The coefficient members are what the scene layer blends: a weather or time-of-day
		// transition interpolates the optics a mixture resolved to, never the discrete mixture.
		.aerosolPhaseG = settings.aerosolPhaseG,
		.aerosolScatter = settings.aerosolScatter * 1e-3f * Util::Units::GAME_UNIT_TO_KM,
		.halfResApShadow = settings.halfResApShadow ? 1u : 0u,
		.aerosolAbsorption = settings.aerosolAbsorption * 1e-3f * Util::Units::GAME_UNIT_TO_KM,
		.rayleighFalloff = settings.rayleighFalloff * Util::Units::GAME_UNIT_TO_KM,
		.rayleighScatter = (wideGamut ? settings.rayleighScatterAP1 : settings.rayleighScatter) * 1e-3f * Util::Units::GAME_UNIT_TO_KM,
		.ozoneAltitude = settings.ozoneAltitude / Util::Units::GAME_UNIT_TO_KM,
		.ozoneThickness = settings.ozoneThickness / Util::Units::GAME_UNIT_TO_KM,
		.ozoneAbsorption = (wideGamut ? settings.ozoneAbsorptionAP1 : settings.ozoneAbsorption) * 1e-3f * Util::Units::GAME_UNIT_TO_KM,
		.enableVanillaClouds = settings.enableVanillaClouds ? 1u : 0u,
		.cloudRelightMix = settings.cloudRelightMix,
		.cloudOriginalMix = settings.cloudOriginalMix,
		.silverLiningMix = settings.silverLiningMix,
		.silverLiningSpread = settings.silverLiningSpread,
		.enableVolumetricClouds = VolumetricCloudsEnabled() ? 1u : 0u,
		.shadowVolumeRange = settings.shadowVolumeRange / Util::Units::GAME_UNIT_TO_KM,
		.lowestCloudAltitude = traceBottomKm / Util::Units::GAME_UNIT_TO_KM,
		.highestCloudAltitude = traceTopKm / Util::Units::GAME_UNIT_TO_KM,
		.volCloudScatter = float3(std::max(settings.cloudLayer.lighting.sunExtinction, 0.f) * Util::Units::GAME_UNIT_TO_M),
		.volCloudUseSun = 0u,
		.volCloudAbsorption = float3(0.f),
		.volCloudLowBottom = shadowBottomKm / Util::Units::GAME_UNIT_TO_KM,
		.volCloudLowThickness = lowCloudThicknessKm / Util::Units::GAME_UNIT_TO_KM,
		.lightSkyStatics = settings.lightSkyStatics ? 1u : 0u,
		.skyStaticsBrightness = settings.skyStaticsBrightness,
	};
	lightning.Update(*this, worldspaceID, allGood && !inInterior && !globals::state->isMapMenuOpen && VolumetricCloudsEnabled());
	auto lightningColor = sRGBToWorkingGamut({ cbData.lightningColorIntensity.x, cbData.lightningColorIntensity.y, cbData.lightningColorIntensity.z });
	// Same working-gamut Y and photometric scale as the solar illuminance control.
	const float lightningY = wideGamut ? lightningColor.x * 0.2722287168f + lightningColor.y * 0.6740817658f + lightningColor.z * 0.0536895174f :
	                                     lightningColor.x * 0.2125f + lightningColor.y * 0.7154f + lightningColor.z * 0.0721f;
	lightningColor = lightningY > 1.0e-6f ? lightningColor / lightningY : float3(1.f);
	cbData.lightningColorIntensity.x = lightningColor.x;
	cbData.lightningColorIntensity.y = lightningColor.y;
	cbData.lightningColorIntensity.z = lightningColor.z;

	if (settings.overrideDirLight && skyBlock.active) {
		const float pbrCompensationMult = linearLighting.IsLinearLightingActive() ? 1.0f : RE::NI_PI;  // Colors should match PBR values when not using linear lighting
		auto LightConvFn = [pbrCompensationMult](float3 color) {
			color /= pbrCompensationMult;
			return RE::NiColor(color.x, color.y, color.z);
		};
		// Sky Sync fades between bodies by their own visibility, so a hidden moon keeps its colour here
		lightColors = std::array{
			LightConvFn(cbData.sunlightColor),
			LightConvFn(masserLight),
			LightConvFn(secundaLight)
		};
	}

	// The drawn eye's altitude: the sky is drawn from it, and late look's third-person orbit moves it off the game camera's.
	cbData.zCameraPlanet = Snapshot::FrameCamera::DrawnEye().z - cbData.zBottom + cbData.rPlanet;
	// Keep the astronomical sun as the cloud source until it is below the
	// horizon everywhere in the traced cloud region, not just at the camera.
	// The remaining night path retains the scene's lunar directional light.
	const float planetRadius = std::max(cbData.rPlanet, 1.0f);
	const float cloudRadius = std::max(planetRadius + cbData.highestCloudAltitude, planetRadius);
	const float horizonDip = std::acos(std::clamp(planetRadius / cloudRadius, 0.0f, 1.0f));
	// March range now starts at each cloud shell, so it cannot bound the visible
	// region's local-up tilt. Use the two planet-tangent horizon angles instead.
	const float observerRadius = std::max(cbData.zCameraPlanet, planetRadius);
	const float observerHorizonDip = std::acos(std::clamp(planetRadius / observerRadius, 0.0f, 1.0f));
	const float localUpRange = observerHorizonDip + horizonDip;
	const auto radius = [](float value, float fallback, float maximum) {
		return std::isfinite(value) ? std::clamp(value, 0.f, maximum) : fallback;
	};
	cbData.diskAngularRadius = float4{
		radius(settings.sunDiskRad, DirectX::XMConvertToRadians(0.53f), DirectX::XMConvertToRadians(10.f)),
		radius(settings.masserDiskRad, DirectX::XMConvertToRadians(8.f), DirectX::XMConvertToRadians(30.f)),
		radius(settings.secundaDiskRad, DirectX::XMConvertToRadians(4.f), DirectX::XMConvertToRadians(30.f)),
		0.f  // the directional light's, blended below
	};
	cbData.diskBillboardScale = float4(1.f);
	// The drawn phase texture integrates to the phased light, so the disc and the moonlight always match
	const auto discRadiance = [&](const float3& lightColor, float diskRadius, const MoonPhotometry& photometry, bool matchLight) {
		if (GetWorkingLuminance(photometry.fullMean) <= 0.f)
			return float4(0.f, 0.f, 0.f, kDiscModeVanilla);
		const float3 phasedLight = lightColor * photometry.phase;
		const float currentLuminance = GetWorkingLuminance(photometry.currentMean);
		const float lightLuminance = GetWorkingLuminance(phasedLight);
		// A blank phase texture draws nothing to scale, and a dark light leaves nothing to draw
		if (currentLuminance <= 0.f || lightLuminance <= 0.f)
			return float4(0.f, 0.f, 0.f, kDiscModeLight);
		const float solidAngle = GetBillboardSolidAngle(diskRadius);
		const float3 meanWorking = sRGBToWorkingGamut(photometry.currentMean);
		if (matchLight) {
			// Divides out the texture's mean colour, as the light colour already carries the moon's
			const float3 radiance = sRGBToWorkingGamut(phasedLight) / (float3::Max(meanWorking, float3(currentLuminance * kMinDiscChannelShare)) * solidAngle);
			return float4(radiance.x, radiance.y, radiance.z, kDiscModeLight);
		}
		// The glare is only known per vertex, so the shader divides by Y(glare * this) to normalise the tinted texture
		const float3 meanPerLight = meanWorking * (solidAngle / lightLuminance);
		return float4(meanPerLight.x, meanPerLight.y, meanPerLight.z, kDiscModeGlare);
	};
	cbData.moonDiscRadiance[0] = discRadiance(settings.masserColor, cbData.diskAngularRadius.y, moonPhotometry[0], settings.masserDiscMatchLight);
	cbData.moonDiscRadiance[1] = discRadiance(settings.secundaColor, cbData.diskAngularRadius.z, moonPhotometry[1], settings.secundaDiscMatchLight);
	if (frame->skyRoot) {
		const auto sunTan = frame->sunTan;
		const auto masserTan = frame->masserTan;
		const auto secundaTan = frame->secundaTan;
		if (settings.proceduralSun && sunTan > 0.f)
			cbData.diskBillboardScale.x = std::tan(cbData.diskAngularRadius.x) / sunTan;
		if (masserTan > 0.f)
			cbData.diskBillboardScale.y = std::tan(cbData.diskAngularRadius.y) / masserTan;
		if (secundaTan > 0.f)
			cbData.diskBillboardScale.z = std::tan(cbData.diskAngularRadius.z) / secundaTan;
	}
	cbData.sunDiskCos = settings.proceduralSun ? std::cos(cbData.diskAngularRadius.x) : 0.f;
	// Caster order matches the disc slots and phase LUT rows: Sun, Masser, Secunda
	const auto blend = skyBlock.blend;
	const std::array bodyRadii{ cbData.diskAngularRadius.x, cbData.diskAngularRadius.y, cbData.diskAngularRadius.z };
	cbData.diskAngularRadius.w = std::lerp(bodyRadii[static_cast<size_t>(blend.source)], bodyRadii[static_cast<size_t>(blend.target)], blend.targetWeight);
	cbData.dirLightDiskSinCos = float4{ std::sin(cbData.diskAngularRadius.w), std::cos(cbData.diskAngularRadius.w), 0.f, 0.f };
	cbData.dirLightBodyDir = float3{ blend.direction.x, blend.direction.y, blend.direction.z };
	cbData.dirLightDiskIndex = static_cast<uint>(blend.discBody);
	const auto discDir = skyFrame ? skyBlock.directions[static_cast<std::size_t>(blend.discBody)] : RE::NiPoint3{ 0.f, 0.f, 1.f };
	cbData.dirLightDisc = float4{ discDir.x, discDir.y, discDir.z, blend.discWeight };
	const float solarLimit = std::min(horizonDip + localUpRange + cbData.diskAngularRadius.x, RE::NI_PI * 0.5f);
	cbData.volCloudUseSun = sunDir.z > -std::sin(solarLimit) ? 1u : 0u;
}

void PhysicalSky::PostPostLoad()
{
	SkyLightning::InstallHooks();
	Snapshot::RegisterCapture(&PhysicalSky::Capture);
}

void PhysicalSky::EarlyPrepass()
{
	// The adopted revision may have switched the sky or its clouds since Reset.
	ORGPhysicalSky::Get().BeginFrame(*this);
	if (!cbData.enabled)
		return;
	ORGPhysicalSky::Get().GenerateLuts(*this);
}

void PhysicalSky::ReflectionsPrepass()
{
	ORGPhysicalSky::Get().BeginFrame(*this);
}

void PhysicalSky::Prepass()
{
	ORGPhysicalSky::Get().BeginFrame(*this);
	// A camera cut or a load in the snapshots since the last render restarts the cloud history.
	if (Snapshot::HistoryBreak())
		volMainHistoryValid = false;
	if (IsActive() && VolumetricCloudsEnabled() && cloudProfileLutSrv && importedAdjustmentLutSrv) {
		const bool generatedShape = settings.cloudNoise.procedural || !importedShapeNoiseSrv;
		const bool generatedAdjustment = settings.cloudNoise.procedural;
		const bool generatedNoise = generatedShape || generatedAdjustment;
		if (generatedNoise && cloudNoiseGenerator.Update(settings.cloudNoise, importedAdjustmentLutSrv.get())) {
			volMainHistoryValid = false;
		}
		const CloudTexture shape = generatedShape && cloudNoiseGenerator.Shape() ? cloudNoiseGenerator.Shape() : CloudTexture(importedShapeNoiseSrv.get());
		const CloudTexture adjustment = generatedAdjustment && cloudNoiseGenerator.Adjustment() ? cloudNoiseGenerator.Adjustment() : CloudTexture(importedAdjustmentLutSrv.get());
		if (baseShapeNoise != shape || cloudAdjustmentLut != adjustment) {
			baseShapeNoise = shape;
			cloudAdjustmentLut = adjustment;
			volMainHistoryValid = false;
			cloudAmbientValid = false;
			cloudCrossSectionDirty = true;
		}
	}
	if (cbData.enabled) {
		const bool renderVolumetricClouds = VolumetricCloudsEnabled() && CloudInputsReady();

		if (renderVolumetricClouds) {
			const auto camera = Snapshot::FrameCamera::Main().GetCameraPosAdjust();
			const float2 cameraMeters{ camera.x * Util::Units::GAME_UNIT_TO_M, camera.y * Util::Units::GAME_UNIT_TO_M };
			const float cameraDx = cameraMeters.x - cloudCrossSectionCamera.x;
			const float cameraDy = cameraMeters.y - cloudCrossSectionCamera.y;
			if (cameraDx * cameraDx + cameraDy * cameraDy > 32.f * 32.f)
				cloudCrossSectionDirty = true;

			// Compared member by member with the last frame's copies: nothing is built or serialized unless a value changed.
			const auto& map = settings.cloudMap;
			cloudWeatherChanged = volCloudSettingsKey.Update(map.type, map.texture, map.procedural, map.localTexelSize,
				settings.cloudNoise.skipShapeNoise, settings.cloudNoise.useVoxelNoise, settings.cloudLayer.low, settings.cloudLayer.middle,
				settings.cloudLayer.cirrus, settings.cloudLayer.lighting, cloudStormManager.Revision(), settings.rayMarchRange,
				settings.marchStepScale, globals::features::viewAtmosphere.IsPrepared(), settings.planetRadius, cbData.zBottom);
			if (cloudWeatherChanged) {
				// A continuous weather blend changes values every frame. Keep the
				// accumulated image and transport solution, but refresh weather bounds.
				cloudHeightBoundsDirty = true;
				cloudCrossSectionDirty = true;
			}
			if (ndfManager.UpdateNdf(settings.cloudMap, ndfTexManager)) {
				cloudHeightBoundsDirty = true;
				cloudCrossSectionDirty = true;
			}
			if (settings.cloudLayer.cirrus.enabled)
				cirrusMapManager.Update(settings.cloudLayer.cirrus, ndfTexManager, ndfManager);
			if (settings.cloudLayer.middle.enabled && midCloudMapManager.Update(settings.cloudLayer.middle, ndfTexManager, ndfManager))
				middleBoundsDirty = true;

			// Resource/layer switches and reference-frame changes still invalidate
			// history. Map regeneration and continuous appearance changes do not.
			const Block* worldFrame = Snapshot::CurrentBlock<Block>();
			const std::string_view worldspace = worldFrame ? std::string_view(worldFrame->worldspace) : std::string_view{};
			if (volCloudHistoryKey.Update(map.type, map.texture, map.procedural.noise, ndfTexManager.revision,
					settings.cloudNoise.skipShapeNoise, settings.cloudNoise.useVoxelNoise, settings.cloudAmbientSHOnly,
					settings.cloudHalfResTrace, settings.cloudFastReconstruction, settings.cloudLayer.middle.enabled,
					settings.cloudLayer.middle.detailMode, settings.cloudLayer.cirrus.enabled, cloudStormManager.Revision(),
					globals::features::viewAtmosphere.IsPrepared(), settings.planetRadius, cbData.zBottom, worldspace)) {
				volMainHistoryValid = false;
				cloudAmbientValid = false;
			}
			if (cloudCrossSectionDirty)
				RenderCloudCrossSection();
			// The NDF clouds' voxel noise is a file texture the cloud renderer reads (ORGCloudInputs::Gather).
			if (settings.cloudNoise.useVoxelNoise)
				voxelCloudManager.Noise();
			// The managers' work this frame is queued; a new step registers the cloud maps client again.
			ORGCloudMaps::Get().EndFrame();
			RenderVolumetricClouds();
		} else if (VolumetricCloudsEnabled()) {
			// The cloud noise generates before the renderer is ready, and its work waits for the cloud maps client.
			ORGCloudMaps::Get().EndFrame();
		}

		// The composite of Atmosphere and Fog reads the sky tail. Its medium replaces the aerial perspective.
		const auto& viewAtmosphere = globals::features::viewAtmosphere;
		if (viewAtmosphere.settings.enabled && viewAtmosphere.CompositeEnabled())
			ORGPhysicalSky::Get().GenerateSkyTail(*this);
		if (!viewAtmosphere.IsPrepared())
			ORGPhysicalSky::Get().AccumShadow(*this);
		ORGPhysicalSky::Get().StageComposite(*this);

		if (!renderVolumetricClouds) {
			if (!volumetricNeutralCleared)
				ORGVolumetricClouds::Get().RequestNeutral();
			volumetricNeutralCleared = true;
			volMainHistoryValid = false;
			volHistoryFrameDim = float2{};
			cloudAmbientValid = false;
		}
	}
}
