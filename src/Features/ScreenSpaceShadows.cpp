#include "ScreenSpaceShadows.h"
#include "Features/Upscaling/LegacyRenderScale.h"
#include "Snapshot/CoreFrame.h"
#include "Snapshot/EngineReads.h"
#include "Snapshot/FrameCamera.h"
#include "Snapshot/Publication.h"

#include "EnginePorts/Engine.h"
#include "Features/LightLimitFix.h"
#include "Features/ScreenSpaceShadows/ORGLocalContactShadows.h"
#include "Features/ScreenSpaceShadows/ORGScreenSpaceShadows.h"
#include "Features/TerrainBlending.h"
#include "Features/Upscaling.h"
#include "I18n/I18n.h"
#include "RenderGraph/Frame/Variables.h"
#include "State.h"
#include "Utils/D3D.h"
#include "Utils/GpuBlock.h"

#define I18N_KEY_PREFIX "feature.screen_space_shadows."

#pragma warning(push)
#pragma warning(disable: 4838 4244)
#include "ScreenSpaceShadows/bend_sss_cpu.h"
#pragma warning(pop)

using RE::RENDER_TARGETS;

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	ScreenSpaceShadows::BendSettings,
	Enable,
	SampleCount,
	SurfaceThickness,
	BilinearThreshold,
	ShadowContrast)

ScreenSpaceShadows::ScreenSpaceShadows()
{
	bendSettings.Enable.Bind(CS::SettingRegistry::Declare("ScreenSpaceShadows.Enable"));
	bendSettings.SampleCount.Bind(CS::SettingRegistry::Declare("ScreenSpaceShadows.SampleCount"));
	localContact.LocalContactEnable.Bind(CS::SettingRegistry::Declare("ScreenSpaceShadows.LocalContactEnable"));
	localContact.LocalContactStrength.Bind(CS::SettingRegistry::Declare("ScreenSpaceShadows.LocalContactStrength"));
}

namespace
{
	using BendCpu = ScreenSpaceShadows::BendSettings;
	using BendGpu = ScreenSpaceShadows::GpuBendSettings;

	using BendGpuBlock = CS::GpuBlock<BendGpu,
		CS::GpuField<&BendCpu::SurfaceThickness, &BendGpu::SurfaceThickness>,
		CS::GpuField<&BendCpu::BilinearThreshold, &BendGpu::BilinearThreshold>,
		CS::GpuField<&BendCpu::ShadowContrast, &BendGpu::ShadowContrast>,
		CS::GpuField<&BendCpu::Enable, &BendGpu::Enable>,
		CS::GpuField<&BendCpu::SampleCount, &BendGpu::SampleCount>>;
}

ScreenSpaceShadows::GpuBendSettings ScreenSpaceShadows::GetGpuSettings() const
{
	return BendGpuBlock::Fill(bendSettings);
}

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	ScreenSpaceShadows::LocalContactSettings,
	LocalContactEnable,
	LocalContactStrength)

void ScreenSpaceShadows::DrawSettings()
{
	Util::Checkbox(T(TKEY("enable"), "Enable"), bendSettings.Enable);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("enable_tooltip"), "Enable screen-space contact shadows from the sun/moon direction."));

	Util::SliderInt(T(TKEY("sample_count"), "Sample Count Multiplier"), bendSettings.SampleCount, 1, 4, "%d", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("sample_count_tooltip"), "Multiplier for shadow ray sample count. Higher values increase shadow reach at the cost of performance. Adapts to render resolution."));

	ImGui::SliderFloat(T(TKEY("surface_thickness"), "Surface Thickness"), &bendSettings.SurfaceThickness, 0.005f, 0.05f);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("surface_thickness_tooltip"), "Assumed thickness of surfaces for shadow detection. Lower values produce thinner, more precise shadows."));

	ImGui::SliderFloat(T(TKEY("bilinear_threshold"), "Bilinear Threshold"), &bendSettings.BilinearThreshold, 0.02f, 1.0f);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("bilinear_threshold_tooltip"), "Depth threshold for edge detection during bilinear interpolation. Higher values smooth more aggressively across edges."));

	ImGui::SliderFloat(T(TKEY("shadow_contrast"), "Shadow Contrast"), &bendSettings.ShadowContrast, 0.0f, 4.0f);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("shadow_contrast_tooltip"), "Contrast boost for the shadow transition. Higher values produce harder shadow edges."));

	ImGui::SeparatorText(T(TKEY("local_contact_header"), "Local Light Contact Shadows"));
	Util::Checkbox(T(TKEY("local_contact_enable"), "Enable Local Light Contact Shadows"), localContact.LocalContactEnable);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("local_contact_enable_tooltip"), "Traces the depth buffer toward nearby lights to darken them with small contact detail. Needs Light Limit Fix. Costs GPU time."));
	{
		Util::DisableGuard disable(!localContact.LocalContactEnable);
		Util::SliderFloat(T(TKEY("local_contact_strength"), "Strength"), localContact.LocalContactStrength, 0.0f, 1.0f);
	}
}

void ScreenSpaceShadows::InvalidateRaymarchShaders()
{
	pendingRaymarchShaders.Cancel();
	raymarchShaders.clear();
}

void ScreenSpaceShadows::ClearShaderCache()
{
	raymarchInvalidateRequested = true;
	localContactInvalidateRequested = true;
}

bool ScreenSpaceShadows::LocalContactShaderReady()
{
	if (localContactInvalidateRequested.exchange(false)) {
		pendingLocalContactShader.Cancel();
		localContactShader = nullptr;
		localContactBlurShader = nullptr;
		localContactFailureGeneration = UINT64_MAX;
	}
	pendingLocalContactShader.Publish();
	if (pendingLocalContactShader.Pending())
		return false;
	if (localContactShader && localContactBlurShader)
		return true;

	// Nothing queued and a shader missing: first use, an invalidation, or a failed compile. Retry a failure only
	// after the compile failure memo has been cleared (any shader or include edit); otherwise the pass stays off.
	const auto failureGeneration = Util::GetShaderCompileFailureGeneration();
	if (failureGeneration != localContactFailureGeneration) {
		localContactFailureGeneration = failureGeneration;
		Util::AsyncShaderSet::Defines defines;
		// TERRAIN_BLENDING switches DepthTexture to R32_FLOAT, as in GetComputeRaymarch.
		if (globals::features::terrainBlending.loaded)
			defines.push_back({ "TERRAIN_BLENDING", "" });
		auto blurDefines = defines;
		blurDefines.push_back({ "BLUR", "" });
		pendingLocalContactShader.Add(localContactShader, L"Data\\Shaders\\ScreenSpaceShadows\\LocalContactCS.hlsl", std::move(defines));
		pendingLocalContactShader.Add(localContactBlurShader, L"Data\\Shaders\\ScreenSpaceShadows\\LocalContactCS.hlsl", std::move(blurDefines));
	}
	return false;
}

void ScreenSpaceShadows::GatherContactLights(LocalContactCB& a_data)
{
	static constexpr float kRange = 0.5f;  // Fraction of a light's radius its contact shadows reach.

	const auto& llf = globals::features::lightLimitFix;
	// The camera the frame is drawn with.
	const auto& camera = Snapshot::FrameCamera::View();
	RE::NiFrustumPlanes frustum{};
	if (camera.valid) {
		RE::NiTransform world;
		world.rotate = camera.rotation;
		world.translate = camera.position;
		world.scale = 1.0f;
		Util::ComputeFrustumPlanes(frustum, camera.frustum, world);
	}

	struct Candidate
	{
		const LightLimitFix::ContactLight* light;
		float distance;
	};
	static std::vector<Candidate> candidates;
	candidates.clear();
	for (const auto& light : llf.contactLights)
		candidates.push_back({ &light, light.position.Length() });

	// With more lights than fit, fade the farthest ones out before they are dropped. Lights out of view count too, so
	// that turning the camera does not change the fade.
	float cutoff = FLT_MAX;
	if (candidates.size() > MAX_CONTACT_LIGHTS) {
		std::ranges::nth_element(candidates, candidates.begin() + MAX_CONTACT_LIGHTS, {}, &Candidate::distance);
		cutoff = candidates[MAX_CONTACT_LIGHTS].distance;
		candidates.resize(MAX_CONTACT_LIGHTS);
	}
	// Rays are dealt out in list order, and the engine reorders its lights. Their positions give an order that stays put.
	std::ranges::sort(candidates, {}, [](const Candidate& candidate) {
		const auto& position = candidate.light->position;
		return std::tuple(position.x, position.y, position.z);
	});
	for (const auto& [light, distance] : candidates) {
		const float range = kRange * light->radius;
		const RE::NiPoint3 position = llf.eyePositionCached + RE::NiPoint3(light->position.x, light->position.y, light->position.z);
		if (distance - range >= CONTACT_MAX_DISTANCE || (camera.valid && !Util::IsSphereInFrustum(frustum, position, range)))
			continue;
		auto& entry = a_data.Lights[a_data.LightCount++];
		entry.Position = light->position;
		entry.InvRange = 1.0f / range;
		entry.Intensity = light->intensity;
		entry.Strength = std::clamp(4.0f * (1.0f - distance / cutoff), 0.0f, 1.0f);
		// 24 units (a third of a metre) for a candle, 48 for a forge or larger. Longer rays cast furniture across the room, and
		// those shadows vanish as soon as the object leaves the screen.
		entry.Reach = std::clamp(light->radius * (24.0f / 256.0f), 24.0f, 48.0f);
	}
}

bool ScreenSpaceShadows::DrawLocalContactShadows()
{
	ZoneScopedS(8);
	CS_GPU_ZONE(globals::state->tracyCtx, "SSS - Local Contact");

	if (!LocalContactShaderReady() || !globals::features::lightLimitFix.loaded)
		return false;

	LocalContactCB data{};
	GatherContactLights(data);
	auto context = globals::d3d::context;
	if (!data.LightCount) {
		// Stays bound, so GetLocalContactFaceShadow does not switch off for the lights that are not traced.
		static constexpr float kUnoccluded[4]{};
		context->ClearUnorderedAccessViewFloat(localContactTexture->uav.get(), kUnoccluded);
		return true;
	}

	const auto* graphicsState = CS_ENGINE_READ(GraphicsState, RecordTime, globals::game::graphicsState);
	const float2 renderSize = Util::RenderSize();
	const uint32_t sizeX = std::min(((uint32_t)renderSize.x + 1u) / 2u, localContactTexture->desc.Width);
	const uint32_t sizeY = std::min(((uint32_t)renderSize.y + 1u) / 2u, localContactTexture->desc.Height);
	data.FullSize[0] = (float)graphicsState->screenWidth;
	data.FullSize[1] = (float)graphicsState->screenHeight;
	data.OutputSize[0] = (float)sizeX;
	data.OutputSize[1] = (float)sizeY;
	data.Strength = localContact.LocalContactStrength;
	localContactCB->Update(data);

	globals::profiler->BeginPass("ScreenSpaceShadows::LocalContact");
	if (globals::state->frameAnnotations)
		globals::state->BeginPerfEvent("SSS - Local Contact");

	ID3D11Buffer* frameBuffer = *CS_ENGINE_READ(Shaders, RecordTime, globals::game::perFrame.get());
	context->CSSetConstantBuffers(12, 1, &frameBuffer);
	ID3D11Buffer* sharedBuffers[2]{ globals::state->sharedDataCB->CB(), globals::state->featureDataCB->CB() };
	context->CSSetConstantBuffers(5, 2, sharedBuffers);
	auto* buffer = localContactCB->CB();
	context->CSSetConstantBuffers(1, 1, &buffer);
	auto* depthSRV = Util::GetCurrentSceneDepthSRV(false);
	context->CSSetShaderResources(0, 1, &depthSRV);
	auto* uav = localContactTraceTexture->uav.get();
	context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
	context->CSSetShader(localContactShader.get(), nullptr, 0);
	context->Dispatch(((sizeX + 1) / 2 + 7) / 8, ((sizeY + 1) / 2 + 7) / 8, 1);  // quarter resolution

	uav = localContactTexture->uav.get();
	context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
	auto* traceSRV = localContactTraceTexture->srv.get();
	context->CSSetShaderResources(1, 1, &traceSRV);
	context->CSSetShader(localContactBlurShader.get(), nullptr, 0);
	context->Dispatch((sizeX + 7) / 8, (sizeY + 7) / 8, 1);

	ID3D11ShaderResourceView* nullViews[2]{};
	context->CSSetShaderResources(0, 2, nullViews);
	ID3D11UnorderedAccessView* nullUAV = nullptr;
	context->CSSetUnorderedAccessViews(0, 1, &nullUAV, nullptr);
	context->CSSetShader(nullptr, nullptr, 0);
	ID3D11Buffer* nullBuffer = nullptr;
	context->CSSetConstantBuffers(1, 1, &nullBuffer);

	if (globals::state->frameAnnotations)
		globals::state->EndPerfEvent();
	globals::profiler->EndPass();

	return true;
}

void ScreenSpaceShadows::CreateLocalContactTexture()
{
	// Occlusion and view depth (see LocalContactCS.hlsl).
	D3D11_TEXTURE2D_DESC texDesc = shadowTextureDesc;
	texDesc.Width = (texDesc.Width + 1u) / 2u;
	texDesc.Height = (texDesc.Height + 1u) / 2u;
	texDesc.Format = DXGI_FORMAT_R16G16_FLOAT;
	D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{ .Format = texDesc.Format, .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D };
	srvDesc.Texture2D.MipLevels = 1;
	D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{ .Format = texDesc.Format, .ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D };
	const auto create = [&](const char* a_name) {
		auto texture = std::make_unique<Texture2D>(texDesc, a_name);
		texture->CreateSRV(srvDesc);
		texture->CreateUAV(uavDesc);
		return texture;
	};
	localContactTexture = create("ScreenSpaceShadows::LocalContact");
	texDesc.Width = (texDesc.Width + 1u) / 2u;
	texDesc.Height = (texDesc.Height + 1u) / 2u;
	localContactTraceTexture = create("ScreenSpaceShadows::LocalContactTrace");
}

uint ScreenSpaceShadows::GetScaledSampleCount()
{
	float2 renderSize = Util::RenderSize();
	return ScaleSampleCount(bendSettings.SampleCount, renderSize);
}

uint ScreenSpaceShadows::ScaleSampleCount(uint a_multiplier, float2 a_renderSize)
{
	// Scale sample count based on both dimensions relative to 1920x1080 reference
	float2 referenceRes = { 1920.0f, 1080.0f };
	float referenceArea = referenceRes.x * referenceRes.y;
	float currentArea = a_renderSize.x * a_renderSize.y;
	float areaScale = std::sqrt(currentArea / referenceArea);
	uint scaledSampleCount = static_cast<uint>(std::round(std::clamp(a_multiplier, 1u, 4u) * 60 * areaScale));

	// Quantize to steps of 8 to prevent frequent recompilation from small DRS oscillations
	scaledSampleCount = ((scaledSampleCount + 7u) / 8u) * 8u;
	scaledSampleCount = std::max(scaledSampleCount, 8u);

	return scaledSampleCount;
}

ID3D11ComputeShader* ScreenSpaceShadows::GetComputeRaymarch()
{
	if (raymarchInvalidateRequested.exchange(false))
		InvalidateRaymarchShaders();
	pendingRaymarchShaders.Publish();
	// With nothing queued, a null variant is a failed compile. Retry those once the compile failure
	// memo has been cleared, which the file watcher does on any shader or include edit.
	if (!pendingRaymarchShaders.Pending()) {
		const auto failureGeneration = Util::GetShaderCompileFailureGeneration();
		if (failureGeneration != raymarchFailureGeneration) {
			raymarchFailureGeneration = failureGeneration;
			std::erase_if(raymarchShaders, [](const auto& entry) { return !entry.second; });
		}
	}
	const uint scaledSampleCount = GetScaledSampleCount();
	const auto [slot, inserted] = raymarchShaders.try_emplace(scaledSampleCount);
	if (inserted) {
		const auto& sampleCount = raymarchSampleCountText.try_emplace(scaledSampleCount, std::format("{}", scaledSampleCount)).first->second;
		Util::AsyncShaderSet::Defines defines{ { "SAMPLE_COUNT", sampleCount.c_str() } };
		// TERRAIN_BLENDING flips DepthTexture's HLSL type from `Texture2D<unorm float>`
		// (R24_UNORM_X8_TYPELESS game depth) to `Texture2D<float>` (R32_FLOAT blendedDepth).
		if (globals::features::terrainBlending.loaded)
			defines.push_back({ "TERRAIN_BLENDING", "" });
		pendingRaymarchShaders.Add(slot->second, L"Data\\Shaders\\ScreenSpaceShadows\\RaymarchCS.hlsl", std::move(defines));
	}
	if (slot->second)
		return slot->second.get();

	ID3D11ComputeShader* closest = nullptr;
	uint distance = UINT_MAX;
	for (const auto& [count, shader] : raymarchShaders) {
		const uint delta = count > scaledSampleCount ? count - scaledSampleCount : scaledSampleCount - count;
		if (shader && delta < distance) {
			closest = shader.get();
			distance = delta;
		}
	}
	return closest;
}

bool ScreenSpaceShadows::ShouldDraw() const
{
	return bendSettings.Enable && SunShadowsRead();
}

bool ScreenSpaceShadows::SunShadowsRead()
{
	const auto& core = Snapshot::Core();
	const auto& snapshot = Snapshot::Current();
	return core.fullSky && !(core.noSky && snapshot && snapshot->interior);
}

ScreenSpaceShadows::Dispatches ScreenSpaceShadows::BuildDispatches() const
{
	// The world shadow scene's sun, the light the main view's accumulator renders with.
	const auto& direction = Snapshot::Core().dirLightDirection;
	float3 light = { direction.x, direction.y, direction.z };
	light.Normalize();
	float4 lightProjection = float4(-light.x, -light.y, -light.z, 0.0f);

	auto viewProjMat = Snapshot::FrameCamera::Main().GetCameraViewProj().Transpose();
	auto projectedLight = DirectX::SimpleMath::Vector4::Transform(lightProjection, viewProjMat);
	float lightProjectionF[4] = { projectedLight.x, projectedLight.y, projectedLight.z, projectedLight.w };

	float2 renderSize = Util::RenderSize();
	int viewportSize[2] = { (int)renderSize.x, (int)renderSize.y };

	int minRenderBounds[2] = { 0, 0 };
	int maxRenderBounds[2] = { viewportSize[0], viewportSize[1] };

	// The part of the depth texture the render covers. Native mode's world depth is the render size, all of it.
	const float2 dynamicRes = RenderGraph::Frame::Vars::WorldAtRender() ? float2{ 1.0f, 1.0f } : LegacyRenderScale::Configured();

	auto dispatchList = Bend::BuildDispatchList(lightProjectionF, viewportSize, minRenderBounds, maxRenderBounds);

	Dispatches dispatches;
	dispatches.count = static_cast<uint32_t>(std::clamp(dispatchList.DispatchCount, 0, static_cast<int>(Dispatches::kMax)));
	for (uint32_t i = 0; i < dispatches.count; i++) {
		auto& dispatchData = dispatchList.Dispatch[i];
		auto& data = dispatches.constants[i];
		data.LightCoordinate[0] = dispatchList.LightCoordinate_Shader[0];
		data.LightCoordinate[1] = dispatchList.LightCoordinate_Shader[1];
		data.LightCoordinate[2] = dispatchList.LightCoordinate_Shader[2];
		data.LightCoordinate[3] = dispatchList.LightCoordinate_Shader[3];

		data.WaveOffset[0] = dispatchData.WaveOffset_Shader[0];
		data.WaveOffset[1] = dispatchData.WaveOffset_Shader[1];

		data.FarDepthValue = 1.0f;
		data.NearDepthValue = 0.0f;

		data.DynamicRes = dynamicRes;

		data.InvDepthTextureSize[0] = 1.0f / (float)viewportSize[0];
		data.InvDepthTextureSize[1] = 1.0f / (float)viewportSize[1];

		data.settings = GetGpuSettings();

		for (int axis = 0; axis < 3; axis++)
			dispatches.groups[i][axis] = static_cast<uint32_t>(dispatchData.WaveCount[axis]);
	}
	return dispatches;
}

void ScreenSpaceShadows::DrawShadows()
{
	ZoneScopedS(8);
	CS_GPU_ZONE(globals::state->tracyCtx, "Screen Space Shadows");

	auto context = globals::d3d::context;

	auto* raymarch = GetComputeRaymarch();
	if (!raymarch)
		return;

	// Setup common render state.
	// SSS always uses 24/32-bit depth, never the R16_UNORM half-precision path.
	// With TerrainBlending loaded the SRV is R32_FLOAT (blendedDepthTexture);
	// without it, the game's kPOST_ZPREPASS_COPY (R24_UNORM_X8_TYPELESS).
	// The shader's DepthTexture declaration is conditional on TERRAIN_BLENDING:
	// `<float>` for the R32_FLOAT path, `<unorm float>` for the R24_UNORM path.
	auto* depthSRV = Util::GetCurrentSceneDepthSRV(false);
	context->CSSetShaderResources(0, 1, &depthSRV);

	auto uav = screenSpaceShadowsTexture->uav.get();
	context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);

	context->CSSetSamplers(0, 1, &pointBorderSampler);

	auto buffer = raymarchCB->CB();
	context->CSSetConstantBuffers(1, 1, &buffer);

	globals::profiler->BeginPass("ScreenSpaceShadows::RayMarch");

	if (globals::state->frameAnnotations) {
		globals::state->BeginPerfEvent("SSS - Ray March");
	}

	context->CSSetShader(raymarch, nullptr, 0);

	const auto dispatches = BuildDispatches();
	for (uint32_t i = 0; i < dispatches.count; i++) {
		{
			CS_GPU_ZONE(globals::state->tracyCtx, "SSS - Dispatch CB");
			raymarchCB->Update(dispatches.constants[i]);
		}

		{
			CS_GPU_ZONE(globals::state->tracyCtx, "SSS - Dispatch Sweep");
			context->Dispatch(dispatches.groups[i][0], dispatches.groups[i][1], dispatches.groups[i][2]);
		}
	}

	if (globals::state->frameAnnotations) {
		globals::state->EndPerfEvent();
	}

	globals::profiler->EndPass();

	ID3D11ShaderResourceView* views[1]{ nullptr };
	context->CSSetShaderResources(0, 1, views);

	ID3D11UnorderedAccessView* uavs[1]{ nullptr };
	context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);

	context->CSSetShader(nullptr, nullptr, 0);

	ID3D11SamplerState* sampler = nullptr;
	context->CSSetSamplers(0, 1, &sampler);

	buffer = nullptr;
	context->CSSetConstantBuffers(1, 1, &buffer);
}

void ScreenSpaceShadows::PostPrepass()
{
	auto context = globals::d3d::context;

	// The ORG path: its passes run in the Prepass anchor's epoch, right after the features' PostPrepass.
	if (auto* view = ORGScreenSpaceShadows::Get().Prepass()) {
		context->PSSetShaderResources(45, 1, &view);
		return;
	}

	EnsureShadowTexture();

	float white[4] = { 1, 1, 1, 1 };
	globals::profiler->BeginPass("ScreenSpaceShadows::Clear");
	context->ClearUnorderedAccessViewFloat(screenSpaceShadowsTexture->uav.get(), white);
	globals::profiler->EndPass();

	if (ShouldDraw())
		DrawShadows();

	auto view = screenSpaceShadowsTexture->srv.get();
	context->PSSetShaderResources(45, 1, &view);

	// Unbound while off: GetLocalContactShadow sees zero dimensions and skips its loads.
	const bool localContactDrawn = localContact.LocalContactEnable && DrawLocalContactShadows();
	ID3D11ShaderResourceView* localView = localContactDrawn ? localContactTexture->srv.get() : nullptr;
	context->PSSetShaderResources(46, 1, &localView);
}

void ScreenSpaceShadows::LoadSettings(json& o_json)
{
	bendSettings = o_json;
	localContact = o_json;
	// Malformed or hand-edited values: keep every setting in its slider range.
	localContact.LocalContactStrength = std::clamp(static_cast<float>(localContact.LocalContactStrength), 0.0f, 1.0f);
}

void ScreenSpaceShadows::SaveSettings(json& o_json)
{
	o_json = bendSettings;
	o_json.update(json(localContact));
}

void ScreenSpaceShadows::RestoreDefaultSettings()
{
	bendSettings = {};
	localContact = {};
}

bool ScreenSpaceShadows::HasShaderDefine(RE::BSShader::Type)
{
	return true;
}

void ScreenSpaceShadows::SetupResources()
{
	raymarchCB = new ConstantBuffer(ConstantBufferDesc<RaymarchCB>(), "ScreenSpaceShadows::RaymarchCB");
	// The graph's contact shadows have their own resources (ORGLocalContactShadows).
	if (!RenderGraph::Engine::GraphMode())
		localContactCB = new ConstantBuffer(ConstantBufferDesc<LocalContactCB>(), "ScreenSpaceShadows::LocalContactCB");

	{
		auto device = globals::d3d::device;

		D3D11_SAMPLER_DESC samplerDesc = {};
		samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
		samplerDesc.AddressU = D3D11_TEXTURE_ADDRESS_BORDER;
		samplerDesc.AddressV = D3D11_TEXTURE_ADDRESS_BORDER;
		samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;
		samplerDesc.MaxAnisotropy = 1;
		samplerDesc.MinLOD = 0;
		samplerDesc.MaxLOD = D3D11_FLOAT32_MAX;
		samplerDesc.BorderColor[0] = 1.0f;
		samplerDesc.BorderColor[1] = 1.0f;
		samplerDesc.BorderColor[2] = 1.0f;
		samplerDesc.BorderColor[3] = 1.0f;
		DX::ThrowIfFailed(device->CreateSamplerState(&samplerDesc, &pointBorderSampler));
		Util::SetResourceName(pointBorderSampler, "ScreenSpaceShadows::PointBorderSampler");
	}

	{
		auto renderer = CS_ENGINE_READ(Renderer, Other, globals::game::renderer);
		auto shadowMask = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGET::kSHADOW_MASK];

		REX::W32::AsReal(shadowMask.texture)->GetDesc(&shadowTextureDesc);
		REX::W32::AsReal(shadowMask.SRV)->GetDesc(&shadowTextureSrvDesc);

		// Store normal front-facing visibility and the reversed depth-offset
		// visibility used by back-facing SSS/transmission receivers.
		shadowTextureDesc.Format = DXGI_FORMAT_R8G8_UNORM;
		shadowTextureDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;

		shadowTextureSrvDesc.Format = shadowTextureDesc.Format;

		// The ORG path's texture has the same description. The D3D11 one is made only when the D3D11 path runs.
		ORGScreenSpaceShadows::Get().Setup(shadowTextureDesc);
		ORGLocalContactShadows::Get().Setup();
		if (!RenderGraph::Engine::GraphMode())
			CreateLocalContactTexture();
	}
}

void ScreenSpaceShadows::EnsureShadowTexture()
{
	if (screenSpaceShadowsTexture)
		return;
	D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc = {
		.Format = shadowTextureDesc.Format,
		.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D,
		.Texture2D = { .MipSlice = 0 }
	};
	screenSpaceShadowsTexture = new Texture2D(shadowTextureDesc, "ScreenSpaceShadows::ShadowTexture");
	screenSpaceShadowsTexture->CreateSRV(shadowTextureSrvDesc);
	screenSpaceShadowsTexture->CreateUAV(uavDesc);
}
#undef I18N_KEY_PREFIX
