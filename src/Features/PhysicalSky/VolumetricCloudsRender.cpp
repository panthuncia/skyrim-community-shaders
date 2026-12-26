// RenderVolumetricClouds: works out the frame's cloud constants and stages them for the cloud passes (VolumetricCloudsPasses).
// It is apart from VolumetricClouds.cpp, which holds the resources and settings.

#include "Features/PhysicalSky.h"
#include "Features/PhysicalSky/VolumetricCloudsInternal.h"
#include "Snapshot/FrameCamera.h"
#include "Snapshot/Publication.h"

#include "Features/PhysicalSky/VolumetricCloudsPasses.h"
#include "Features/ViewAtmosphere.h"
#include "Util.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>

namespace
{
	using VolumetricCloudsDetail::CloudMiePhase;
	using VolumetricCloudsDetail::CloudMsCoefficients;
	using VolumetricCloudsDetail::CloudVelocity;
	using VolumetricCloudsDetail::KilometersToGameUnits;
}

/** @brief Values one RenderVolumetricClouds call works out in one step and uses in later ones. */
struct PhysicalSky::VolumetricCloudRenderState
{
	float3 cloudLightDir;
	float2 textureDim;
	float2 frameDim;
	uint32_t renderW = 0;
	uint32_t renderH = 0;
};

void PhysicalSky::BindCloudPlacement()
{
	const auto adopted = VolumetricCloudsPasses::AdoptedMapSets();
	cloudPlacement.Bind(localNdfManager, cloudStormManager, voxelCloudManager, adopted ? &*adopted : nullptr, cloudAmbientWorldspace);
}

float2 PhysicalSky::CloudVolumeRangeKm() const
{
	auto range = settings.cloudLayer.low.GetNdfAltitudeRangeKm();
	const auto include = [&](float a_bottom, float a_top) {
		range.x = std::min(range.x, a_bottom * 0.001f);
		range.y = std::max(range.y, a_top * 0.001f);
	};
	if (const auto& local = cloudPlacement.Local().altitude; local.y > 0.f)
		include(local.x, local.x + local.y);
	if (const auto& storms = cloudPlacement.Storms(); !storms.Empty())
		include(storms.altitude.x, storms.altitude.y);
	if (const auto& voxels = cloudPlacement.Voxels(); !voxels.Empty())
		include(voxels.altitude.x, voxels.altitude.y);
	if (const auto& middle = settings.cloudLayer.middle; middle.enabled) {
		const auto altitude = middle.GetAltitudeRange();
		include(altitude.x, altitude.y);
	}
	return range;
}

void PhysicalSky::SetCloudAltitudes()
{
	const auto& layers = settings.cloudLayer;
	const auto range = CloudVolumeRangeKm();
	const float shadowBottomKm = layers.low.GetShadowBottomKm(range.x, settings.shadowVolumeRange, kShadowVolW);
	const float traceBottomKm = layers.cirrus.enabled ? std::min(range.x, layers.cirrus.GetAltitudeKm()) : range.x;
	const float traceTopKm = layers.cirrus.enabled ? std::max(range.y, layers.cirrus.GetAltitudeKm()) : range.y;
	cbData.lowestCloudAltitude = KilometersToGameUnits(traceBottomKm);
	cbData.highestCloudAltitude = KilometersToGameUnits(traceTopKm);
	cbData.volCloudLowBottom = KilometersToGameUnits(shadowBottomKm);
	cbData.volCloudLowThickness = KilometersToGameUnits(range.y - shadowBottomKm);
}

void PhysicalSky::RenderVolumetricClouds()
{
	const bool unified = globals::features::viewAtmosphere.IsPrepared();
	if (unified != volHistoryUnifiedMedium) {
		volMainHistoryValid = false;
		volHistoryUnifiedMedium = unified;
	}
	volumetricNeutralCleared = false;
	VolumetricCloudRenderState f;
	ResolveVolumetricCloudFrame(f);
	StageVolumetricClouds(f);
}

void PhysicalSky::ResolveVolumetricCloudFrame(VolumetricCloudRenderState& f)
{
	float3 cloudLightDir = cbData.sunDir;
	// The scene's directional light, as the capture found it (PhysicalSky::Block).
	if (const Block* frameBlock = Snapshot::CurrentBlock<Block>(); frameBlock && frameBlock->sunLight) {
		const auto& direction = frameBlock->sunLightDirection;
		cloudLightDir = float3{ -direction.x, -direction.y, -direction.z };
		const float lengthSq = cloudLightDir.x * cloudLightDir.x + cloudLightDir.y * cloudLightDir.y + cloudLightDir.z * cloudLightDir.z;
		if (lengthSq > 1e-6f) {
			const float invLength = 1.0f / std::sqrt(lengthSq);
			cloudLightDir.x *= invLength;
			cloudLightDir.y *= invLength;
			cloudLightDir.z *= invLength;
		} else {
			cloudLightDir = cbData.sunDir;
		}
	}
	// Ground shadow directions may be elevation-clamped or switched to a moon
	// while elevated clouds are still sunlit. Trace their actual solar column.
	if (cbData.volCloudUseSun != 0)
		cloudLightDir = cbData.sunDir;
	// textureDim: the screen targets' size, which the passes address their pixels against; frameDim: the render area in it. The
	// world's targets are the render size and it draws into all of them, so the two are the same.
	const auto render = Util::RenderSize();
	const float2 textureDim(std::round(render.x), std::round(render.y));
	const float2 frameDim = { std::max(textureDim.x, 1.0f), std::max(textureDim.y, 1.0f) };
	const uint32_t renderW = static_cast<uint32_t>(frameDim.x);
	const uint32_t renderH = static_cast<uint32_t>(frameDim.y);

	f.cloudLightDir = cloudLightDir;
	f.textureDim = textureDim;
	f.frameDim = frameDim;
	f.renderW = renderW;
	f.renderH = renderH;
}

void PhysicalSky::StageVolumetricClouds(const VolumetricCloudRenderState& f)
{
	const auto& cloudLightDir = f.cloudLightDir;
	const auto& textureDim = f.textureDim;
	const auto& frameDim = f.frameDim;
	const uint32_t renderW = f.renderW;
	const uint32_t renderH = f.renderH;

	auto& low = settings.cloudLayer.low;
	auto& cirrus = settings.cloudLayer.cirrus;
	const auto& middle = settings.cloudLayer.middle;
	const bool hasMiddleWeather = middle.enabled && midCloudMapManager.Weather();
	const auto middleAltitude = middle.GetAltitudeRange();
	const auto bandValue = [](float value, float lo, float hi, float fallback) {
		return std::isfinite(value) ? std::clamp(value, lo, hi) : fallback;
	};
	const float bandAngle = (bandValue(middle.bands.direction, -360.f, 360.f, 0.f) + 90.f) * (std::numbers::pi_v<float> / 180.f);
	const float bandWavelength = bandValue(middle.bands.wavelength, 500.f, 16000.f, 2000.f) / Util::Units::GAME_UNIT_TO_M;
	const float bandCoverage = bandValue(middle.bands.coverage, 0.f, 1.f, 0.f);
	const float bandThickness = bandValue(middle.bands.thickness, 0.f, 1.f, 0.f);
	const float bandLift = bandValue(middle.bands.displacement, 0.f, .5f, 0.f) * bandValue(middle.thickness, 100.f, 4000.f, 800.f) / Util::Units::GAME_UNIT_TO_M;
	auto& lighting = settings.cloudLayer.lighting;

	low.ndfScale.x = std::clamp(low.ndfScale.x, 1.0f, 50.0f);
	low.ndfScale.y = std::clamp(low.ndfScale.y, 1.0f, 50.0f);

	const auto& previousWind = volMainHistoryValid ? volHistoryWind : volWind;
	auto offset = [](const std::array<double, 2>& value) -> float2 {
		return { static_cast<float>(value[0] / Util::Units::GAME_UNIT_TO_M), static_cast<float>(value[1] / Util::Units::GAME_UNIT_TO_M) };
	};
	auto delta = [](const std::array<double, 2>& current, const std::array<double, 2>& previous) -> float2 {
		return { static_cast<float>((current[0] - previous[0]) / Util::Units::GAME_UNIT_TO_M), static_cast<float>((current[1] - previous[1]) / Util::Units::GAME_UNIT_TO_M) };
	};
	const float2 noiseWindOffset = offset(volWind.lowOffset);
	const float2 windDelta = delta(volWind.lowOffset, previousWind.lowOffset);
	constexpr double phasePeriod = 6.283185307179586;
	const float2 lowAltitudeRange = low.GetNdfAltitudeRangeKm();
	const float lowCloudBaseKm = lowAltitudeRange.x;
	const float lowCloudTopKm = lowAltitudeRange.y;
	const float cloudCurvatureRadius = KilometersToGameUnits(low.GetCurvatureRadiusKm());
	const auto& local = cloudPlacement.Local();
	const float lowCloudTraceBottomKm = local.altitude.y > 0.f ? std::min(lowCloudBaseKm, local.altitude.x * 0.001f) : lowCloudBaseKm;
	const float lowCloudTraceTopKm = local.altitude.y > 0.f ? std::max(lowCloudTopKm, (local.altitude.x + local.altitude.y) * 0.001f) : lowCloudTopKm;
	const auto volumeRangeKm = CloudVolumeRangeKm();
	const auto& storms = cloudPlacement.Storms();
	const auto& voxels = cloudPlacement.Voxels();

	const uint32_t traceScale = settings.cloudHalfResTrace ? 2u : 1u;
	const uint32_t traceStride = 4u * traceScale;
	const uint32_t lowW = (renderW + traceStride - 1u) / traceStride;
	const uint32_t lowH = (renderH + traceStride - 1u) / traceStride;

	const auto cameraPosition = Snapshot::FrameCamera::Main().GetCameraPosAdjust();
	const float2 boundaryExtent = { KilometersToGameUnits(low.ndfScale.x * 2.f), KilometersToGameUnits(low.ndfScale.y * 2.f) };
	const float2 boundarySpacing = boundaryExtent / static_cast<float>(kCloudBoundaryCells);
	const float2 boundaryOrigin = {
		std::floor(cameraPosition.x / boundarySpacing.x) * boundarySpacing.x - boundaryExtent.x * 0.5f,
		std::floor(cameraPosition.y / boundarySpacing.y) * boundarySpacing.y - boundaryExtent.y * 0.5f
	};
	const auto cirrusTextures = cirrusMapManager.GetTextures();
	const bool renderCirrus = cirrus.enabled && bool(cirrusTextures);
	const CloudMiePhase lowCloudPhase(lighting.dropletDiameter);
	auto* ndfVoxelNoise = settings.cloudNoise.useVoxelNoise ? voxelCloudManager.Noise() : nullptr;

	VolumetricCloudCB cloudData = {
		.rayMarchRange = KilometersToGameUnits(std::clamp(settings.rayMarchRange, 1.f, 64.f)),
		.shadowVolumeRange = KilometersToGameUnits(settings.shadowVolumeRange),
		.marchStepScale = std::clamp(settings.marchStepScale, 0.0625f, 4.f),
		.cloudFrameIndex = volFrameIndex,

		.rcpFrameDim = float2(1.0f) / textureDim,
		.activeFrameDim = { static_cast<float>(renderW), static_cast<float>(renderH) },
		.lowFrameDim = { static_cast<float>(lowW), static_cast<float>(lowH) },
		.previousFrameDim = volHistoryFrameDim,

		.dirlightDir = cloudLightDir,
		.bottomZ = cbData.zBottom,
		.previousCamera = volHistoryCamera,
		.planetRadius = cbData.rPlanet,

		.lowestCloudAltitude = KilometersToGameUnits(volumeRangeKm.x),
		.highestCloudAltitude = KilometersToGameUnits(volumeRangeKm.y),
		.lowCloudBaseAltitude = KilometersToGameUnits(lowCloudBaseKm),
		.lowCloudTopAltitude = KilometersToGameUnits(lowCloudTopKm),

		.lowCloudTraceBottomAltitude = KilometersToGameUnits(lowCloudTraceBottomKm),
		.lowCloudTraceTopAltitude = KilometersToGameUnits(lowCloudTraceTopKm),
		.cloudCurvatureRadius = cloudCurvatureRadius,
		.cloudEvolutionDelta = static_cast<float>((volWind.phase - previousWind.phase) / (phasePeriod * 0.0034834063 * Util::Units::GAME_UNIT_TO_M)),

		.shadowVolumeBottom = KilometersToGameUnits(low.GetShadowBottomKm(volumeRangeKm.x, settings.shadowVolumeRange, kShadowVolW)),
		.shadowVolumeTop = KilometersToGameUnits(volumeRangeKm.y),
		.historyValid = volMainHistoryValid ? 1u : 0u,
		.cirrusEnabled = renderCirrus ? 1u : 0u,

		.lowNdfFrequency = { Util::Units::GAME_UNIT_TO_KM / low.ndfScale.x, Util::Units::GAME_UNIT_TO_KM / low.ndfScale.y },
		.noiseWindOffset = noiseWindOffset,
		.cloudWindDelta = windDelta,
		.cloudShapeShear = volWind.shear / Util::Units::GAME_UNIT_TO_M,
		.previousShapeShear = previousWind.shear / Util::Units::GAME_UNIT_TO_M,
		.cirrusWindOffset = offset(volWind.highOffset),

		.cirrusWindDelta = delta(volWind.highOffset, previousWind.highOffset),
		.cirrusAltitude = KilometersToGameUnits(cirrus.GetAltitudeKm()),
		.cirrusUvInvSize = 1.f / cirrus.GetUvSize(),

		.cirrusDensityScale = std::max(cirrus.densityScale, 0.f),
		.cirrusLightThickness = std::max(lighting.cirrusLightThickness, 1.f),
		.phaseForwardG = std::clamp(lighting.phaseForwardG, 0.f, 0.95f),
		.phaseBackwardG = std::clamp(lighting.phaseBackwardG, -0.95f, 0.f),

		.lowDensityScale = std::max(low.densityScale, 0.f),
		.coverageBottomPower = 1.f - 0.75f * std::clamp(low.bottomSpreadScale, 0.f, 1.f),
		.coverageHeightRange = std::clamp(low.bottomSpreadHeight, 0.001f, 1.f),
		.bottomDensityPower = 2.f + 4.f * std::clamp(low.bottomSoftness, 0.f, 1.f),

		.bottomDensityWidth = 10.f * std::clamp(low.bottomSoftnessHeight, 0.f, 1.f),
		.topExpansion = std::clamp(low.topExpansionScale, 0.f, 1.f),
		.scatterDensityThreshold = std::max(lighting.scatterDensityThreshold, 0.001f),
		.scatterDensityPower = std::max(lighting.scatterDensityPower, 0.01f),

		.cloudLightingScale = std::max(lighting.brightness, 0.f),
		.sunExtinction = std::max(lighting.sunExtinction, 0.f),
		.viewExtinction = std::max(lighting.viewExtinction, 0.f),
		.ambientStrength = std::max(lighting.ambientStrength, 0.f),

		.msAlbedo = std::clamp(lighting.msAlbedo, 0.f, 0.9999f),
		.msStrength = std::max(lighting.msStrength, 0.f),

		.cloudEvolution = { static_cast<float>(std::fmod(volWind.phase, phasePeriod)), volWind.disturbance,
			static_cast<float>(std::fmod(previousWind.phase, phasePeriod)), previousWind.disturbance },
		.previousViewProj = volHistoryViewProj,

		.ndfBoundaryRect = { boundaryOrigin.x, boundaryOrigin.y, boundaryOrigin.x + boundaryExtent.x, boundaryOrigin.y + boundaryExtent.y },
		.localNdfRect = local.rect,
		.localNdfAltitude = local.altitude,
		.localNdfAuxiliary = ndfManager.GetHeightAuxiliaryRange(),
		.lowCloudPhase = lowCloudPhase.coefficients,
		.stormCount = storms.Count(),
		.voxelCount = voxels.Count(),
		.voxelAltitude = voxels.altitude,
		.skipShapeNoise = settings.cloudNoise.skipShapeNoise ? 1u : 0u,
		.useVoxelNoise = ndfVoxelNoise ? 1u : 0u,
		.noisePadding = { volMainHistoryValid ? volHistoryCurvatureRadius : cloudCurvatureRadius, cloudWeatherChanged ? 1.f / 32.f : 0.f },
		.middleLayer = { KilometersToGameUnits(middleAltitude.x * .001f), KilometersToGameUnits(middleAltitude.y * .001f),
			hasMiddleWeather && std::isfinite(middle.densityScale) ? std::clamp(middle.densityScale, 0.f, 1.f) : 0.f,
			Util::Units::GAME_UNIT_TO_M / (16384.f * (std::isfinite(middle.uvSize) ? std::clamp(middle.uvSize, .01f, 100.f) : 1.f)) },
		.middleShape = { std::isfinite(middle.edgeSoftness) ? std::clamp(middle.edgeSoftness, .01f, .49f) : .1f,
			0.f,
			Util::Units::GAME_UNIT_TO_M / (std::isfinite(middle.detailScale) ? std::clamp(middle.detailScale, 200.f, 4000.f) : 256.f),
			static_cast<float>(std::min(middle.detailMode, 1u)) },
		.middleCells = { std::isfinite(middle.cellFrequency) ? std::clamp(middle.cellFrequency, .25f, 16.f) : 2.f,
			std::isfinite(middle.cellStrength) ? std::clamp(middle.cellStrength, 0.f, 1.f) : .9f,
			std::isfinite(middle.stratusCellStrength) ? std::clamp(middle.stratusCellStrength, 0.f, 1.f) : .1f,
			std::isfinite(middle.warpStrength) ? std::clamp(middle.warpStrength, 0.f, .5f) : .1f },
		.middleBands = { std::cos(bandAngle) / bandWavelength, std::sin(bandAngle) / bandWavelength,
			bandValue(middle.bands.warp, 0.f, 1.f, .25f), bandCoverage },
		.middleBandShape = { bandThickness, bandLift, bandWavelength, bandCoverage + bandThickness + bandLift > 0.f ? 1.f : 0.f },
		.cloudTraceScale = traceScale,
		.cloudAmbientSHOnly = settings.cloudAmbientSHOnly ? 1u : 0u,
		.cloudCascadeShadows = settings.cloudCascadeShadows ? 1u : 0u,
	};
	cloudStormManager.UpdateLighting(lighting.dropletDiameter);
	// The storms kept for older maps move too, so they do not stand still while they are the ones drawn.
	const auto moveStorms = [&](auto& a_storms) {
		a_storms.UpdateMotion(volWind.stormTime, previousWind.stormTime,
			CloudVelocity(settings.cloudLayer.wind.lowVelocity), CloudVelocity(settings.cloudLayer.wind.highVelocity),
			(lowAltitudeRange.x + lowAltitudeRange.y) * 500.f, settings.cloudLayer.cirrus.GetAltitudeKm() * 1000.f);
	};
	moveStorms(cloudStormManager.Storms());
	moveStorms(cloudPlacement);
	cloudData.msTransportExtinction = 1.f - cloudData.msAlbedo * static_cast<float>(lowCloudPhase.MeanCosine());
	cloudData.msBoundaryWidth = std::clamp(lighting.msBoundaryWidth, 1.f, 200.f);
	cloudData.msCalibration = CloudMsCoefficients(cloudData.msAlbedo, lowCloudPhase);
	const VolumetricCloudsPasses::Frame frame{ .cloud = &cloudData,
		.textureDim = textureDim,
		.frameDim = frameDim,
		.renderW = renderW,
		.renderH = renderH,
		.lowW = lowW,
		.lowH = lowH,
		.camera = { cameraPosition.x, cameraPosition.y, cameraPosition.z },
		.boundaryOrigin = boundaryOrigin,
		.boundarySpacing = boundarySpacing,
		.noiseWindOffset = noiseWindOffset,
		.ambientPhase = lowCloudPhase.AmbientPhase(cloudData.msAlbedo),
		.renderCirrus = renderCirrus,
		.voxelActive = !voxels.Empty() };
	VolumetricCloudsPasses::Get().Stage(*this, frame);
}
