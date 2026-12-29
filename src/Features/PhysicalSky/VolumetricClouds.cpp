#include "Features/PhysicalSky.h"
#include "Features/PhysicalSky/CloudMaps.h"
#include "Snapshot/FrameCamera.h"
#include "Snapshot/Publication.h"

#include "Features/PhysicalSky/VolumetricCloudsInternal.h"
#include "Features/PhysicalSky/VolumetricCloudsPasses.h"
#include "Globals.h"
#include "RenderGraph/GraphResources.h"
#include "Snapshot/Holders.h"
#include "Util.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <imgui.h>
#include <limits>
#include <numbers>
#include <vector>

namespace
{
	using VolumetricCloudsDetail::CloudMiePhase;
	using VolumetricCloudsDetail::CloudMsCoefficients;
	using VolumetricCloudsDetail::CloudVelocity;
	using VolumetricCloudsDetail::KilometersToGameUnits;

	struct CloudMsQuadrature
	{
		std::array<double, 32> nodes, weights;

		CloudMsQuadrature()
		{
			for (uint32_t i = 0; i < nodes.size(); ++i) {
				double x = std::cos(std::numbers::pi * (i + 0.75) / (nodes.size() + 0.5));
				double derivative = 0.0;
				for (uint32_t iteration = 0; iteration < 16; ++iteration) {
					double previous = 1.0, current = x;
					for (uint32_t degree = 2; degree <= nodes.size(); ++degree) {
						const double next = ((2.0 * degree - 1.0) * x * current - (degree - 1.0) * previous) / degree;
						previous = current;
						current = next;
					}
					derivative = nodes.size() * (x * current - previous) / (x * x - 1.0);
					const double step = current / derivative;
					x -= step;
					if (std::abs(step) < 1e-14)
						break;
				}
				nodes[i] = 0.5 * (x + 1.0);
				weights[i] = 1.0 / ((1.0 - x * x) * derivative * derivative);
			}
		}
	};
}

namespace VolumetricCloudsDetail
{
	const std::array<float4, PhysicalSky::kCloudMsCalibrationSize>& CloudMsCoefficients(float albedo, const CloudMiePhase& phase)
	{
		static const CloudMsQuadrature quadrature;
		struct Integral
		{
			double depth, densityScale;
			std::array<double, 32> powers, weights, depths;
		};
		// Integrate a power-law boundary profile with finite-slab escape.
		static const auto integrals = [] {
			std::array<std::array<Integral, 4>, PhysicalSky::kCloudMsCalibrationSize> result{};
			for (uint32_t i = 0; i < result.size(); ++i) {
				const double referenceDepth = std::exp2(-12.0 + 0.5 * i);
				for (uint32_t j = 0; j < 4; ++j) {
					const double exponent = 0.35 + 0.1 * j;
					auto& integral = result[i][j];
					integral.depth = referenceDepth * std::tgamma(0.5) * std::tgamma(exponent + 1.0) / std::tgamma(exponent + 1.5);
					integral.densityScale = std::pow(referenceDepth / (exponent + 1.0), exponent / (exponent + 1.0));
					const double range = std::min(integral.depth, 40.0);
					for (uint32_t n = 0; n < quadrature.nodes.size(); ++n) {
						const double u = quadrature.nodes[n];
						const double depth = range * u * u;
						double escape = 0.0;
						for (uint32_t m = 0; m < quadrature.nodes.size(); ++m)
							escape += quadrature.weights[m] * std::exp(-depth / quadrature.nodes[m]);
						integral.depths[n] = depth;
						integral.powers[n] = std::pow(depth, exponent / (exponent + 1.0));
						integral.weights[n] = quadrature.weights[n] * range * u * escape;
					}
				}
			}
			return result;
		}();
		static std::array<float, 5> previous = { -1.f, 0.f, 0.f, 0.f, 0.f };
		static std::array<float4, PhysicalSky::kCloudMsCalibrationSize> coefficients{};
		const auto& fit = phase.coefficients;
		const std::array<float, 5> parameters = { albedo, fit.x, fit.y, fit.z, fit.w };
		if (parameters == previous)
			return coefficients;
		previous = parameters;
		const double omega = albedo;
		const double transport = 1.0 - omega * phase.MeanCosine();
		const double ratio = std::sqrt((1.0 - omega) / transport);
		const double reflectance = (1.0 - ratio) / (1.0 + ratio);
		const double attenuation = std::sqrt((1.0 - omega) * transport);
		std::array<double, 32> singleWeights{};
		for (uint32_t n = 0; n < quadrature.nodes.size(); ++n) {
			const double mu = quadrature.nodes[n];
			singleWeights[n] = quadrature.weights[n] * 0.5 * omega * phase.Evaluate4Pi(-mu) * mu / (1.0 + mu);
		}
		for (uint32_t i = 0; i < coefficients.size(); ++i) {
			std::array<float, 4> row{};
			for (uint32_t j = 0; j < row.size(); ++j) {
				const auto& integral = integrals[i][j];
				std::array<double, 32> transportWeights{};
				for (uint32_t n = 0; n < quadrature.nodes.size(); ++n)
					transportWeights[n] = integral.weights[n] * std::exp(-transport * integral.depths[n]);
				const double loss = -std::expm1(-2.0 * attenuation * integral.depth);
				const double total = reflectance * loss / (1.0 - reflectance * reflectance * (1.0 - loss));
				double single = 0.0;
				for (uint32_t n = 0; n < quadrature.nodes.size(); ++n) {
					const double mu = quadrature.nodes[n];
					single += singleWeights[n] * -std::expm1(-(1.0 + 1.0 / mu) * integral.depth);
				}
				if (total <= single)
					continue;
				double lower = 0.0, upper = 20.0;
				double maximum = 0.0;
				for (uint32_t n = 0; n < quadrature.nodes.size(); ++n) {
					const double transmission = std::exp(-upper * integral.powers[n]);
					maximum += omega * transportWeights[n] * omega * (1.0 - transmission) / (1.0 - omega + omega * transmission);
				}
				// Strong absorption can put the two-flux target outside the local closure's range.
				if (total - single >= maximum) {
					row[j] = static_cast<float>(upper * integral.densityScale);
					continue;
				}
				double amplitude = 1.0;
				for (uint32_t iteration = 0; iteration < 20; ++iteration) {
					double multiple = 0.0, derivative = 0.0;
					for (uint32_t n = 0; n < quadrature.nodes.size(); ++n) {
						const double transmission = std::exp(-amplitude * integral.powers[n]);
						const double denominator = 1.0 - omega + omega * transmission;
						const double gain = omega * (1.0 - transmission) / denominator;
						multiple += omega * transportWeights[n] * gain;
						derivative += omega * transportWeights[n] * omega * transmission * integral.powers[n] / (denominator * denominator);
					}
					const double error = multiple - (total - single);
					if (std::abs(error) < 1e-9)
						break;
					if (error < 0.0)
						lower = amplitude;
					else
						upper = amplitude;
					const double candidate = amplitude - error / std::max(derivative, 1e-20);
					amplitude = candidate > lower && candidate < upper ? candidate : 0.5 * (lower + upper);
				}
				row[j] = static_cast<float>(amplitude * integral.densityScale);
			}
			coefficients[i] = float4{ row[0], row[1], row[2], row[3] };
		}
		return coefficients;
	}

	float2 CloudVelocity(float2 velocity)
	{
		const float speed = std::hypot(velocity.x, velocity.y);
		if (!std::isfinite(speed))
			return {};
		return velocity * (speed > 80.f ? 80.f / speed : 1.f);
	}
}

namespace
{
	float CloudUnitParameter(float value)
	{
		return std::isfinite(value) ? std::clamp(value, 0.f, 1.f) : 0.f;
	}

	bool IsVolumeTexture(ID3D11ShaderResourceView* srv)
	{
		if (!srv)
			return false;
		D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
		srv->GetDesc(&desc);
		return desc.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE3D && NdfManager::IsLinearFormat(desc.Format, 4);
	}

	constexpr DXGI_FORMAT kHistoryRadianceFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;

	/** @brief Creates a single-mip 2D texture, published under a_id when given. */
	const GraphResources::Texture2D* CreateCloudTexture(uint32_t a_width, uint32_t a_height, DXGI_FORMAT a_format, const char* a_name, std::string_view a_id = {})
	{
		D3D11_TEXTURE2D_DESC tex_desc = {
			.Width = a_width,
			.Height = a_height,
			.MipLevels = 1,
			.ArraySize = 1,
			.Format = a_format,
			.SampleDesc = { .Count = 1, .Quality = 0 },
			.Usage = D3D11_USAGE_DEFAULT,
			.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS,
			.CPUAccessFlags = 0,
			.MiscFlags = 0
		};
		return VolumetricCloudsPasses::MakeTexture2D(tex_desc, a_name, a_id);
	}
}

CloudWindSettings CloudWindSettings::Interpolate(const CloudWindSettings& from, const CloudWindSettings& to, float weight)
{
	const float blend = CloudUnitParameter(weight);
	const float2 lowFrom = CloudVelocity(from.lowVelocity);
	const float2 highFrom = CloudVelocity(from.highVelocity);
	return {
		.lowVelocity = lowFrom + (CloudVelocity(to.lowVelocity) - lowFrom) * blend,
		.highVelocity = highFrom + (CloudVelocity(to.highVelocity) - highFrom) * blend,
		.development = std::lerp(CloudUnitParameter(from.development), CloudUnitParameter(to.development), blend),
		.disturbance = std::lerp(CloudUnitParameter(from.disturbance), CloudUnitParameter(to.disturbance), blend)
	};
}

float2 LowCloudSettings::GetNdfAltitudeRangeKm() const
{
	const float offset = std::isfinite(ndfAltitudeOffset) ? std::clamp(ndfAltitudeOffset, 0.f, 20000.f) : 256.f;
	const float scale = std::isfinite(ndfAltitudeScale) ? std::clamp(ndfAltitudeScale, 1.f, 20000.f) : 1792.f;
	return { offset * 0.001f, (offset + scale) * 0.001f };
}

float LowCloudSettings::GetCurvatureRadiusKm() const
{
	return std::isfinite(curvatureRadius) ? std::clamp(curvatureRadius, 25.f, 10000.f) : 74.946f;
}

float LowCloudSettings::GetShadowBottomKm(float bottomKm, float rangeKm, uint32_t resolution) const
{
	const float extent = rangeKm * (0.5f + 1.f / static_cast<float>(resolution));
	return bottomKm - 2.f * extent * extent / GetCurvatureRadiusKm();
}

float CirrusSettings::GetAltitudeKm() const
{
	return (std::isfinite(altitude) ? std::clamp(altitude, 1.f, 24000.f) : 8000.f) * 0.001f;
}

float CirrusSettings::GetUvSize() const
{
	return std::isfinite(uvSize) ? std::clamp(uvSize, 0.1f, 32.f) : 1.f;
}

namespace
{
	constexpr const char* kShapeNoisePath = "Data/Textures/PhysicalSky/NubisCloudShapeNoise.dds";
	constexpr const char* kProfileLutPath = "Data/Textures/PhysicalSky/NubisVerticalProfile.dds";
	constexpr const char* kAdjustmentLutPath = "Data/Textures/PhysicalSky/NubisVerticalAdjustment.dds";
}

void PhysicalSky::LoadCloudTextures()
{
	ndfTexManager.EnsureLoaded(kShapeNoisePath, settings.cloudNoise.procedural);
	ndfTexManager.EnsureLoaded(kProfileLutPath);
	ndfTexManager.EnsureLoaded(kAdjustmentLutPath);
}

bool PhysicalSky::CloudTexturesWaiting() const
{
	return ndfTexManager.Waiting(kProfileLutPath) || ndfTexManager.Waiting(kAdjustmentLutPath);
}

void PhysicalSky::AdoptCloudTextures()
{
	std::array<winrt::com_ptr<ID3D11ShaderResourceView>, 3> loaded;
	loaded[0].copy_from(ndfTexManager.Query(kShapeNoisePath));
	loaded[1].copy_from(ndfTexManager.Query(kProfileLutPath));
	loaded[2].copy_from(ndfTexManager.Query(kAdjustmentLutPath));
	if (loaded == adoptedCloudTextures)
		return;
	adoptedCloudTextures = loaded;
	volMainHistoryValid = false;
	cloudAmbientValid = false;

	importedShapeNoiseSrv = loaded[0];
	cloudProfileLutSrv = loaded[1];
	importedAdjustmentLutSrv = loaded[2];
	if (importedShapeNoiseSrv && !IsVolumeTexture(importedShapeNoiseSrv.get())) {
		logger::warn("Ignoring Nubis noise composite because it is not a linear RGBA 3D texture.");
		importedShapeNoiseSrv = nullptr;
	}
	if (cloudProfileLutSrv && !NdfManager::IsTextureNdf(cloudProfileLutSrv.get(), 2)) {
		logger::warn("Cloud profile DDS must be a linear 2D texture with at least RG channels.");
		cloudProfileLutSrv = nullptr;
	}
	if (importedAdjustmentLutSrv && !NdfManager::IsTextureNdf(importedAdjustmentLutSrv.get(), 3)) {
		logger::warn("Cloud adjustment DDS must be a linear 2D texture with at least RGB channels.");
		importedAdjustmentLutSrv = nullptr;
	}
	baseShapeNoise = importedShapeNoiseSrv.get();
	cloudAdjustmentLut = importedAdjustmentLutSrv.get();
	cloudCrossSectionDirty = true;
}

/** @brief Full-resolution cloud targets. */
static constexpr struct
{
	const GraphResources::Texture2D* PhysicalSky::* texture;
	DXGI_FORMAT format;
	const char* name;
	std::string_view id = {};    // the published id (VolumetricCloudsPasses)
	bool transmittance = false;  // neutral is kClearTransmittance, else kClearLuminance
	bool lightning = false;      // it has memory only around strikes (MemoryDemand::Use::Lightning)
} kScreenTargets[] = {
	{ &PhysicalSky::texLightningMask, DXGI_FORMAT_R16G16_FLOAT, "PhysicalSky::LightningMask", {}, false, true },
	{ &PhysicalSky::texLightningHistory, DXGI_FORMAT_R16G16_FLOAT, "PhysicalSky::LightningHistory", {}, false, true },
	{ &PhysicalSky::texLightningChannels, kHistoryRadianceFormat, "PhysicalSky::LightningChannels", VolumetricCloudsPasses::kLightningChannelsId, false, true },
	{ &PhysicalSky::texVolFilteredTr, DXGI_FORMAT_R16_FLOAT, "PhysicalSky::CloudFilteredTr", VolumetricCloudsPasses::kVolTrId, true },
	{ &PhysicalSky::texVolFilteredLum, kHistoryRadianceFormat, "PhysicalSky::CloudFilteredLum", VolumetricCloudsPasses::kVolLumId },
	{ &PhysicalSky::texVolFilteredAux, DXGI_FORMAT_R16G16B16A16_FLOAT, "PhysicalSky::CloudFilteredAux", VolumetricCloudsPasses::kVolAuxId },
	{ &PhysicalSky::texVolTr, DXGI_FORMAT_R16_FLOAT, "PhysicalSky::CloudTr", VolumetricCloudsPasses::kVolTrCurrentId, true },
	{ &PhysicalSky::texVolLum, kHistoryRadianceFormat, "PhysicalSky::CloudLum", VolumetricCloudsPasses::kVolLumCurrentId },
	{ &PhysicalSky::texVolAux, DXGI_FORMAT_R16G16B16A16_FLOAT, "PhysicalSky::CloudAux" },
	{ &PhysicalSky::texVolHistoryTr, DXGI_FORMAT_R16_FLOAT, "PhysicalSky::CloudHistoryTr", VolumetricCloudsPasses::kVolTrCurrent1Id, true },
	{ &PhysicalSky::texVolHistoryLum, kHistoryRadianceFormat, "PhysicalSky::CloudHistoryLum", VolumetricCloudsPasses::kVolLumCurrent1Id },
	{ &PhysicalSky::texVolHistoryAux, DXGI_FORMAT_R16G16B16A16_FLOAT, "PhysicalSky::CloudHistoryAux" },
};

namespace
{
	/**
	* @brief The full-resolution cloud targets that hold memory. A target of one texel (while the clouds are off or idle)
	* holds none.
	*/
	::Snapshot::Holders::Count CloudScreenTargetCount()
	{
		::Snapshot::Holders::Count count;
		const auto& sky = globals::features::physicalSky;
		for (const auto& target : kScreenTargets) {
			const auto* texture = sky.*target.texture;
			if (!texture || texture->Desc().Width * texture->Desc().Height <= 1)
				continue;
			const std::uint64_t texel = target.format == DXGI_FORMAT_R16_FLOAT ? 2 : target.format == DXGI_FORMAT_R16G16_FLOAT ? 4 :
			                                                                                                                     8;
			++count.items;
			count.bytes += texel * texture->Desc().Width * texture->Desc().Height;
		}
		return count;
	}

	[[maybe_unused]] const bool g_cloudScreenTargetHolders = ::Snapshot::Holders::Register({ .name = "PhysicalSky.CloudScreenTargets",
		.bound = ::Snapshot::Holders::Bound::Process,
		.side = ::Snapshot::Holders::Side::Render,
		.count = &CloudScreenTargetCount,
		.limit = "one per full-resolution cloud target",
		.maxItems = std::size(kScreenTargets),
		.varies = "follows the clouds' use: none once they have been unwanted for a while, and the lightning targets only around strikes",
		.holds = "a full-resolution cloud target's memory" });
}

void PhysicalSky::SetupVolumetricResources()
{
	logger::debug("Setting up volumetric cloud resources...");

	texCloudHeightBounds = CreateCloudTexture(1, 1, DXGI_FORMAT_R32G32_FLOAT, "PhysicalSky::CloudHeightBounds");
	texCloudHeightBoundsTiles = CreateCloudTexture(16, 16, DXGI_FORMAT_R32G32B32A32_FLOAT, "PhysicalSky::CloudHeightBoundsTiles");
	texCloudWeatherBounds = CreateCloudTexture(1, 1, DXGI_FORMAT_R32G32_FLOAT, "PhysicalSky::CloudWeatherBounds");

	// Static low-cloud cross-section shown in the Clouds page.
	{
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = kCloudCrossSectionW;
		desc.Height = kCloudCrossSectionH;
		desc.MipLevels = 1;
		desc.ArraySize = 1;
		desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		desc.SampleDesc.Count = 1;
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
		texCloudCrossSection = CloudMaps::MakeTexture2D(desc, "PhysicalSky::CloudCrossSection");
		cloudCrossSectionReady = false;
		cloudCrossSectionDirty = true;
	}

	texVolCloudAmbientSH = CreateCloudTexture(6, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, "PhysicalSky::VolumetricCloudAmbientSH");
	texCloudAmbientPartial = CreateCloudTexture(8, 8, DXGI_FORMAT_R32G32B32A32_FLOAT, "PhysicalSky::CloudAmbientPartial");

	// A trace target, or one texel per a_tile x a_tile tile of it. It follows the render size.
	const auto createTrace = [&](DXGI_FORMAT a_format, const char* a_name, uint32_t a_tile = 1, const float (&a_neutral)[4] = kClearLuminance,
								 UINT a_output = D3D11_BIND_UNORDERED_ACCESS) {
		const D3D11_TEXTURE2D_DESC desc{ .MipLevels = 1,
			.ArraySize = 1,
			.Format = a_format,
			.SampleDesc = { .Count = 1, .Quality = 0 },
			.Usage = D3D11_USAGE_DEFAULT,
			.BindFlags = D3D11_BIND_SHADER_RESOURCE | a_output };
		return VolumetricCloudsPasses::MakeTraceTarget(desc, a_name, a_tile, { a_neutral[0], a_neutral[1], a_neutral[2], a_neutral[3] });
	};
	texVolLowTr = createTrace(DXGI_FORMAT_R16_FLOAT, "PhysicalSky::CloudTraceTr", 1, kClearTransmittance);
	texVolLowLum = createTrace(kHistoryRadianceFormat, "PhysicalSky::CloudTraceLum");
	texVolLowAux = createTrace(DXGI_FORMAT_R16G16B16A16_FLOAT, "PhysicalSky::CloudTraceAux");
	texLightningTrace = createTrace(DXGI_FORMAT_R16G16_FLOAT, "PhysicalSky::LightningTrace");
	texVolStormMotion = createTrace(DXGI_FORMAT_R16G16B16A16_FLOAT, "PhysicalSky::CloudStormMotion");
	texStormTiles = createTrace(DXGI_FORMAT_R32_UINT, "PhysicalSky::StormTiles", 8);
	texUpperTiles = createTrace(DXGI_FORMAT_R32_UINT, "PhysicalSky::UpperCloudTiles", 8);
	texCloudBoundary = createTrace(DXGI_FORMAT_R32G32B32A32_FLOAT, "PhysicalSky::CloudBoundary", 1, kClearLuminance, D3D11_BIND_RENDER_TARGET);
	texVoxelTraceTr = createTrace(DXGI_FORMAT_R16_FLOAT, "PhysicalSky::VoxelTraceTr", 1, kClearTransmittance);
	texVoxelTraceLum = createTrace(kHistoryRadianceFormat, "PhysicalSky::VoxelTraceLum");
	texVoxelTraceAux = createTrace(DXGI_FORMAT_R16G16B16A16_FLOAT, "PhysicalSky::VoxelTraceAux");
	texVoxelTraceMotion = createTrace(DXGI_FORMAT_R16G16B16A16_FLOAT, "PhysicalSky::VoxelTraceMotion");
	texVoxelTraceLightning = createTrace(DXGI_FORMAT_R16G16_FLOAT, "PhysicalSky::VoxelTraceLightning");

	texUpperSunDepth = CreateCloudTexture(256, 256, DXGI_FORMAT_R16G16_FLOAT, "PhysicalSky::UpperSunDepth");
	{
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = desc.Height = kMiddleBoundsSize;
		desc.MipLevels = kMiddleBoundsLevels;
		desc.ArraySize = desc.SampleDesc.Count = 1;
		desc.Format = DXGI_FORMAT_R32G32_FLOAT;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
		texMiddleBounds = VolumetricCloudsPasses::MakeTexture2D(desc, "PhysicalSky::MiddleCloudBounds");
		middleBoundsDirty = true;
	}

	const auto createCube = [](uint32_t size, DXGI_FORMAT format, const char* name, std::string_view id = {}) {
		const D3D11_TEXTURE2D_DESC desc = {
			.Width = size,
			.Height = size,
			.MipLevels = 1,
			.ArraySize = 6,
			.Format = format,
			.SampleDesc = { .Count = 1, .Quality = 0 },
			.Usage = D3D11_USAGE_DEFAULT,
			.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS,
			.CPUAccessFlags = 0,
			.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE
		};
		return VolumetricCloudsPasses::MakeTexture2D(desc, name, id);
	};
	texVolCubeTr = createCube(kVolCubeSize, DXGI_FORMAT_R16_FLOAT, "PhysicalSky::VolCubeTr", VolumetricCloudsPasses::kVolCubeTrId);
	texVolCubeLum = createCube(kVolCubeSize, DXGI_FORMAT_R16G16B16A16_FLOAT, "PhysicalSky::VolCubeLum", VolumetricCloudsPasses::kVolCubeLumId);
	texVolCubeAux = createCube(kVolCubeSize, DXGI_FORMAT_R16G16B16A16_FLOAT, "PhysicalSky::VolCubeAux", VolumetricCloudsPasses::kVolCubeDepthId);
	texVolCubeHistoryTr = createCube(kVolCubeSize, DXGI_FORMAT_R16_FLOAT, "PhysicalSky::VolCubeHistoryTr");
	texVolCubeHistoryLum = createCube(kVolCubeSize, DXGI_FORMAT_R16G16B16A16_FLOAT, "PhysicalSky::VolCubeHistoryLum");
	texVolCubeHistoryAux = createCube(kVolCubeSize, DXGI_FORMAT_R16G16B16A16_FLOAT, "PhysicalSky::VolCubeHistoryAux");
	texVolCubeTraceTr = createCube(kVolCubeSize / 4u, DXGI_FORMAT_R16_FLOAT, "PhysicalSky::VolCubeTraceTr");
	texVolCubeTraceLum = createCube(kVolCubeSize / 4u, DXGI_FORMAT_R16G16B16A16_FLOAT, "PhysicalSky::VolCubeTraceLum");
	texVolCubeTraceAux = createCube(kVolCubeSize / 4u, DXGI_FORMAT_R16G16B16A16_FLOAT, "PhysicalSky::VolCubeTraceAux");
	texLightningCubeTrace = createCube(kVolCubeSize / 4u, DXGI_FORMAT_R16G16_FLOAT, "PhysicalSky::LightningCubeTrace");
	texLightningCubeMask = createCube(kVolCubeSize, DXGI_FORMAT_R16G16_FLOAT, "PhysicalSky::LightningCubeMask");
	texLightningCubeHistory = createCube(kVolCubeSize, DXGI_FORMAT_R16G16_FLOAT, "PhysicalSky::LightningCubeHistory");
	texLightningCubeLum = createCube(kVolCubeSize, DXGI_FORMAT_R16G16B16A16_FLOAT, "PhysicalSky::LightningCubeRadiance", VolumetricCloudsPasses::kLightningReflectionId);
	texVolCubeStormMotion = createCube(kVolCubeSize / 4u, DXGI_FORMAT_R16G16B16A16_FLOAT, "PhysicalSky::VolCubeStormMotion");
	lightning.Restart();

	const auto createVolume = [](uint32_t width, uint32_t height, uint32_t depth, DXGI_FORMAT format, const std::string& name, std::string_view id = {}) {
		const D3D11_TEXTURE3D_DESC desc = {
			.Width = width,
			.Height = height,
			.Depth = depth,
			.MipLevels = 1,
			.Format = format,
			.Usage = D3D11_USAGE_DEFAULT,
			.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS
		};
		return VolumetricCloudsPasses::MakeTexture3D(desc, name.c_str(), id);
	};
	const auto createShadowVolume = [&](const char* name, std::string_view id = {}) {
		return createVolume(kShadowVolW, kShadowVolH, kShadowVolD, DXGI_FORMAT_R16_FLOAT, name, id);
	};
	// The published volume is copied into the history each frame.
	texShadowVolume = createShadowVolume("PhysicalSky::VolumetricCloudShadowVolume", VolumetricCloudsPasses::kShadowVolumeId);
	texShadowVolumeHistory = createShadowVolume("PhysicalSky::VolumetricCloudShadowVolumeHistory");
	texShadowVolumeRaw = createShadowVolume("PhysicalSky::CloudShadowIntegration");
	// Metadata row plus endpoint-inclusive vertical mean transmittance profile.
	texCloudShadowMean = CreateCloudTexture(1, kShadowMeanHeights + 1u, DXGI_FORMAT_R32G32B32A32_FLOAT, "PhysicalSky::CloudShadowMean",
		VolumetricCloudsPasses::kCloudShadowMeanId);

	// Load textures and NDF
	LoadCloudTextures();
	ndfManager.SetupResources();
	localNdfManager.SetupResources();
	cirrusMapManager.SetupResources();
	midCloudMapManager.SetupResources();
	cloudNoiseGenerator.SetupResources();

	// The full-resolution targets are one texel while the clouds are off, so their ids are published before any reader declares
	// them. They are declared on the render size and the toggles, born neutral.
	for (const auto& target : kScreenTargets) {
		const D3D11_TEXTURE2D_DESC desc{ .MipLevels = 1,
			.ArraySize = 1,
			.Format = target.format,
			.SampleDesc = { .Count = 1, .Quality = 0 },
			.Usage = D3D11_USAGE_DEFAULT,
			.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS };
		const auto& neutral = target.transmittance ? kClearTransmittance : kClearLuminance;
		this->*target.texture = VolumetricCloudsPasses::MakeScreenTarget(desc, target.name, target.id, { neutral[0], neutral[1], neutral[2], neutral[3] }, target.lightning);
	}

	// The ambient transport.
	texCloudAmbientLighting = CreateCloudTexture(512, 7, DXGI_FORMAT_R32G32B32A32_FLOAT, "PhysicalSky::CloudAmbientLighting");
	texCloudAmbientBoundary = CreateCloudTexture(26, 15, DXGI_FORMAT_R32G32B32A32_FLOAT, "PhysicalSky::CloudAmbientBoundary");
	for (uint32_t i = 0; i < texCloudAmbientLayout.size(); ++i)
		texCloudAmbientLayout[i] = CreateCloudTexture(5, kCloudAmbientCascadeCount, DXGI_FORMAT_R32G32B32A32_FLOAT, fmt::format("PhysicalSky::CloudAmbientLayout{}", i).c_str());
	texCloudAmbientDensity = createVolume(kCloudAmbientVolumeWidth, kCloudAmbientVolumeWidth, kCloudAmbientVolumeDepth, DXGI_FORMAT_R16G16_FLOAT, "PhysicalSky::CloudAmbientDensity");
	for (uint32_t cascade = 0; cascade < kCloudAmbientCascadeCount; ++cascade) {
		const uint32_t width = cascade == 0 ? kCloudAmbientVolumeWidth : kCloudAmbientVolumeWidth / 2;
		texCloudAmbientView[cascade] = createVolume(width, width, width / 2, DXGI_FORMAT_R16G16B16A16_FLOAT, fmt::format("PhysicalSky::CloudAmbientView{}", cascade));
		for (uint32_t i = 0; i < 2; ++i)
			texCloudAmbientSource[cascade][i] = createVolume(width, width, width / 2 * 9, DXGI_FORMAT_R16G16B16A16_FLOAT, fmt::format("PhysicalSky::CloudAmbientMoments{}_{}", cascade, i));
	}
	texCloudAmbientSweep = createVolume(2 * kCloudAmbientVolumeWidth, 2 * kCloudAmbientVolumeWidth, 26 * kCloudAmbientVolumeWidth, DXGI_FORMAT_R16G16B16A16_FLOAT, "PhysicalSky::CloudAmbientIntervals");
	cloudAmbientValid = false;
	volMainHistoryValid = false;

	VolumetricCloudsPasses::Get().Setup(*this);
}

void PhysicalSky::RenderCloudCrossSection()
{
	if (!texCloudCrossSection || !ndfManager.texHeight || !ndfManager.texModeling || !cloudProfileLutSrv || !cloudAdjustmentLut)
		return;

	const auto& low = settings.cloudLayer.low;
	const float2 altitudeKm = low.GetNdfAltitudeRangeKm();
	const float spanX = std::max(low.ndfScale.x, 1.f) * 1000.f;
	const float spanY = std::max(low.ndfScale.y, 1.f) * 1000.f;
	const auto camera = Snapshot::FrameCamera::Main().GetCameraPosAdjust();
	const float2 cameraMeters{ camera.x * Util::Units::GAME_UNIT_TO_M, camera.y * Util::Units::GAME_UNIT_TO_M };

	CloudCrossSectionCB data{};
	data.field = float4(1.f / spanX, 1.f / spanY, altitudeKm.x * 1000.f, altitudeKm.y * 1000.f);
	data.cameraSpan = float4(cameraMeters.x, cameraMeters.y, spanX, spanY);
	data.shape = float4(low.bottomSpreadScale, low.bottomSpreadHeight, low.bottomSoftness, low.bottomSoftnessHeight);
	data.shape2 = float4(low.topExpansionScale, low.densityScale, 0.f, 0.f);
	using Input = CloudMaps::Input;
	CloudMaps::Dispatch step{ .step = "cross-section",
		.order = CloudMaps::kCrossSectionOrder,
		.program = CloudMaps::Program::CrossSection,
		.inputs = { Input::Srv(ndfManager.texHeight), Input::Srv(ndfManager.texModeling), Input::Srv(cloudProfileLutSrv.get()),
			Input::Srv(cloudAdjustmentLut), Input::Uav(texCloudCrossSection, 0), Input::SamplerOf(CloudMaps::Sampler::WrapLinear),
			Input::SamplerOf(CloudMaps::Sampler::ClampLinear), Input::Latch() },
		.groups = { (kCloudCrossSectionW + 7u) >> 3, (kCloudCrossSectionH + 7u) >> 3, 1 } };
	step.Constants(data);
	CloudMaps::Work work;
	work.dispatches.push_back(std::move(step));
	work.owner = "cross-section";
	CloudMaps::Get().Submit(std::move(work));
	cloudCrossSectionCamera = cameraMeters;
	cloudCrossSectionDirty = false;
	cloudCrossSectionReady = true;
}

void CloudStormManager::UpdateLighting(float dropletDiameter)
{
	if (lightingRevision == storms.revision && lightingDiameter == dropletDiameter)
		return;
	const CloudMiePhase phase(dropletDiameter);
	for (auto& instance : storms.active) {
		instance.ambientPhase = phase.AmbientPhase(instance.driftDensity.w);
		instance.msCalibration = CloudMsCoefficients(instance.driftDensity.w, phase);
	}
	lightingRevision = storms.revision;
	lightingDiameter = dropletDiameter;
}

void PhysicalSky::UpdateCloudWind()
{
	// The game time the render moved by (Reset): 0 while paused.
	const double elapsed = frameGameDelta;
	if (!std::isfinite(elapsed) || elapsed <= 0.0)
		return;

	const auto& layer = settings.cloudLayer;
	const float2 lowVelocity = CloudVelocity(layer.wind.lowVelocity);
	const float2 highVelocity = CloudVelocity(layer.wind.highVelocity);
	volWind.lowOffset[0] += lowVelocity.x * elapsed;
	volWind.lowOffset[1] += lowVelocity.y * elapsed;
	volWind.highOffset[0] += highVelocity.x * elapsed;
	volWind.highOffset[1] += highVelocity.y * elapsed;
	volWind.phase += CloudUnitParameter(layer.wind.development) * 0.03 * elapsed;
	volWind.stormTime += elapsed;
	const float2 altitude = layer.low.GetNdfAltitudeRangeKm();
	const float span = altitude.y - altitude.x;
	const float heightFraction = span / std::max(layer.cirrus.GetAltitudeKm() - (altitude.x + altitude.y) * 0.5f, span);
	float2 targetShear = (highVelocity - lowVelocity) * (3.f * heightFraction);
	const float shearLength = std::hypot(targetShear.x, targetShear.y);
	if (shearLength > 150.f)
		targetShear *= 150.f / shearLength;
	volWind.shear += (targetShear - volWind.shear) * static_cast<float>(-std::expm1(-elapsed / 30.0));
	volWind.disturbance = std::lerp(volWind.disturbance, CloudUnitParameter(layer.wind.disturbance), static_cast<float>(-std::expm1(-elapsed / 2.0)));
}

std::array<float, 12> PhysicalSky::DiskPhaseParameters() const
{
	const auto& lighting = settings.cloudLayer.lighting;
	const auto fit = CloudMiePhase(lighting.dropletDiameter).coefficients;
	return {
		fit.x, fit.y, fit.z, fit.w,
		cbData.diskAngularRadius.x, cbData.diskAngularRadius.y, cbData.diskAngularRadius.z, 0.f,
		std::clamp(lighting.phaseForwardG, 0.f, .95f), std::clamp(lighting.phaseBackwardG, -.95f, 0.f),
		std::clamp(settings.aerosolPhaseG, -.999f, .999f), std::lerp(.82f, .94f, std::clamp(1.f - std::abs(settings.silverLiningSpread), 0.f, 1.f))
	};
}
