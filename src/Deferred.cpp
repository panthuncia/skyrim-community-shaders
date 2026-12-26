#include "Deferred.h"
#include "Features/ViewAtmosphere.h"
#include "GpuFrameTimer.h"
#include "Snapshot/EngineReads.h"

#include "ShaderCache.h"
#include "State.h"
#include "Utils/Logging.h"

#include "Features/CSEditor.h"
#include "Features/DrawcallLimitFix.h"
#include "Features/DynamicCubemaps.h"
#include "Features/Effects11.h"
#include "Features/ExponentialHeightFog.h"
#include "Features/IBL.h"
#include "Features/ScreenSpaceGI.h"
#include "Features/Skylighting.h"
#include "Features/SubsurfaceScattering.h"
#include "Features/TerrainBlending.h"
#include "Features/Upscaling.h"

#include "ORGDeferredClears.h"
#include "ORGDeferredComposite.h"
#include "EnginePorts/Engine.h"
#include "Features/DrawcallLimitFix/Native/RenderDepth.h"
#include "Features/DrawcallLimitFix/Native/RenderWorld.h"
#include "RenderGraph/Native/EngineAccess.h"
#include "RenderGraph/Native/WorldPass.h"
#include "EnginePorts/Skeleton/Skeleton.h"
#include "EnginePorts/Targets/EngineTargets.h"
#include "RenderGraph/Frame/FrameDriver.h"
#include "RenderGraph/FrameAnchors.h"
#include "Features/DrawcallLimitFix/Features/Shadows/Native/LightSet.h"
#include "Features/DrawcallLimitFix/Features/Shadows/Native/NativeCasters.h"

namespace
{
	/** The sun's cascaded shadow map depth array, which the engine renders before any shadow mask pass. */
	ID3D11ShaderResourceView* GetSunCascadeDepth()
	{
		return REX::W32::AsReal(globals::game::renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kSHADOWMAPS_ESRAM].depthSRV);
	}
}

struct BlendStates
{
	ID3D11BlendState* a[7][2][13][2];

	static BlendStates* GetSingleton()
	{
		static auto blendStates = reinterpret_cast<BlendStates*>(REL::RelocationID(524749, 411364).address());
		return blendStates;
	}
};

namespace
{
	/** @brief An engine render target that CS gives a format of its own, at kMAIN's size, with an RTV and an SRV. */
	struct DeferredTarget
	{
		RE::RENDER_TARGET target;
		const char* name;
		DXGI_FORMAT format;
	};

	constexpr UINT kDeferredTargetBinds = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

	constexpr DeferredTarget kDeferredTargets[] = {
		{ ALBEDO, "Deferred::Albedo", DXGI_FORMAT_R10G10B10A2_UNORM },
		{ SPECULAR, "Deferred::Specular", DXGI_FORMAT_R11G11B10_FLOAT },
		{ REFLECTANCE, "Deferred::Reflectance", DXGI_FORMAT_R11G11B10_FLOAT },
		{ NORMALROUGHNESS, "Deferred::NormalRoughness", DXGI_FORMAT_R10G10B10A2_UNORM },
		{ MASKS, "Deferred::Masks", DXGI_FORMAT_R11G11B10_FLOAT },
		// Masks2 holds vertexAO; fp16 to allow blending.
		{ MASKS2, "Deferred::Masks2", DXGI_FORMAT_R16_UNORM },
		// TAA water history buffers need RGBA16: alpha stores premultiplied coverage for ISWaterBlend.
		{ RE::RENDER_TARGETS::kWATER_1, "Deferred::Water1", DXGI_FORMAT_R16G16B16A16_FLOAT },
		{ RE::RENDER_TARGETS::kWATER_2, "Deferred::Water2", DXGI_FORMAT_R16G16B16A16_FLOAT },
	};
}

void Deferred::SetupResources()
{
	// The composite on the render graph.
	ORGDeferredComposite::Get().Setup();
	// The GBuffer clears at the Prepass anchor, once the targets exist.
	ORGDeferredClears::Get().Setup();
}

void Deferred::PlanTargets()
{
	for (const auto& target : kDeferredTargets)
		RenderGraph::Engine::Targets::PlanTarget(target.target, { .owner = target.name, .format = target.format, .bindFlags = kDeferredTargetBinds, .mainSize = true, .dropCopy = true });
}

void Deferred::ReflectionsPrepasses()
{
	ZoneScoped;

	auto state = globals::state;

	state->activeReflections = true;
	state->UpdateSharedData(false);

	Feature::ForEachLoadedFeature("ReflectionsPrepass", [](Feature* feature) { feature->ReflectionsPrepass(); }, true);
	FrameAnchors::Run(FrameAnchors::Anchor::ReflectionsPrepass);
	{
		ZoneScopedN("CS.ViewAtmosphere.RenderReflection");
		globals::features::viewAtmosphere.RenderReflection();
	}
}

void Deferred::EarlyPrepasses()
{
	ZoneScoped;
	const GpuFrameTimer::Section gpuSection("Early prepass");
	CS_GPU_ZONE(globals::state->tracyCtx, "Early Prepass");

	// Main::RenderShadowMaps returned: a main depth copy from here on is RenderDepth's, not the reflection cubemap's.
	RenderGraph::Engine::Skeleton::ShadowMapsReturned();

	sceneDepthFinal = false;

	globals::state->UpdateSharedData(false);

	// The shadow maps have just been rendered.
	CopyShadowLightData();

	Feature::ForEachLoadedFeature("EarlyPrepass", [](Feature* feature) { feature->EarlyPrepass(); }, true);
	FrameAnchors::Run(FrameAnchors::Anchor::EarlyPrepass);
}

void Deferred::PrepassPasses()
{
	ZoneScoped;
	const GpuFrameTimer::Section gpuSection("World: prepass");
	CS_GPU_ZONE(globals::state->tracyCtx, "Prepass");

	{
		ZoneScopedN("CS.ViewAtmosphere.Prepare");
		globals::features::viewAtmosphere.Prepare();
	}
	Feature::ForEachLoadedFeature("Prepass", [](Feature* feature) { feature->Prepass(); }, true);
	FrameAnchors::Run(FrameAnchors::Anchor::Prepass);
}

void Deferred::StartDeferred()
{
	sceneDepthFinal = false;
	if (!globals::state->inWorld)
		return;
	globals::state->UpdateSharedData(true);

	const auto forward = RenderGraph::Engine::Native::WorldPass::ForwardTargets();
	for (uint i = 0; i < 4; i++)
		forwardRenderTargets[i] = forward[i];
	deferredPass = true;
	PrepassPasses();
	OverrideBlendStates();
}

void Deferred::DeferredPasses()
{
	ZoneScoped;
	const GpuFrameTimer::Section gpuSection("World: deferred lighting");
	CS_GPU_ZONE(globals::state->tracyCtx, "Deferred");

	// Publish the finished opaque depth before any post-geometry pass reads it. The z-prepass
	// depth omits alpha-tested geometry (rocks, cliffs, road edges), so SSGI, SSS and the
	// composite would otherwise see the background where those objects stand. Water also
	// samples this copy for edge fade and refraction.
	RenderGraph::Engine::Native::Access::MustTake(RenderGraph::Engine::Skeleton::CopyPostZPrepassDepth(), "the finished opaque depth's copy");
	sceneDepthFinal = true;
	// The render graph's passes here, before the features' work below.
	FrameAnchors::Run(FrameAnchors::Anchor::DeferredPasses);

	bool interior = Util::IsInterior();

	const auto& ssgi = globals::features::screenSpaceGI;

	auto dispatchCount = Util::RenderDispatchCount();

	auto& sss = globals::features::subsurfaceScattering;
	if (sss.loaded) {
		ZoneScopedN("CS.Deferred.SSS");
		sss.DrawSSS();
	}

	auto& dynamicCubemaps = globals::features::dynamicCubemaps;
	if (dynamicCubemaps.loaded) {
		ZoneScopedN("CS.Deferred.UpdateCubemap");
		dynamicCubemaps.UpdateCubemap();
	}

	// Deferred Composite
	{
		CS_GPU_ZONE(globals::state->tracyCtx, "Deferred Composite");

		ZoneScopedN("CS.Deferred.CompositeInputs");
		// The render graph's passes here; the ORG composite among them.
		auto& orgComposite = ORGDeferredComposite::Get();
		orgComposite.SetFrame({ .interior = interior,
			.ssgiSpecular = ssgi.loaded && ssgi.FrameSpecularGI(),
			.main = static_cast<std::uint32_t>(forwardRenderTargets[0]),
			.normals = static_cast<std::uint32_t>(forwardRenderTargets[2]),
			.groupsX = dispatchCount.x,
			.groupsY = dispatchCount.y });
		FrameAnchors::Run(FrameAnchors::Anchor::DeferredComposite);

		if (orgComposite.Lagged()) {
			static Util::ReasonLog s_lag("[ORG] Deferred composite: the composite lags (its stage's schedule does not hold it yet); nothing composites this frame");
			s_lag.Report("first build");
		} else if (orgComposite.Composited()) {
			// The graph composited.
		} else {
			RenderGraph::Frame::Driver::NoteTapError(RenderGraph::Frame::Driver::TapError::Refused, RenderGraph::Frame::SegmentId::Count,
				fmt::format("the deferred composite could not run on the graph: {}", orgComposite.Refusal()));
		}
	}

	if (dynamicCubemaps.loaded) {
		ZoneScopedN("CS.Deferred.CubemapPostDeferred");
		dynamicCubemaps.PostDeferred();
	}

	if (globals::features::effects11.loaded) {
		ZoneScopedN("CS.Deferred.Effects11");
		globals::features::effects11.DrawVolumetricRays();
		globals::features::effects11.DrawSunRays();
	}

	// The render graph's passes here, after the composite: Effects11's rays in graph mode.
	FrameAnchors::Run(FrameAnchors::Anchor::PostComposite);
}

void Deferred::EndDeferred()
{
	if (!deferredPass)
		return;

	DeferredPasses();  // Perform deferred passes and composite forward buffers

	deferredPass = false;

	ResetBlendStates();
}

void Deferred::OverrideBlendStates()
{
	auto blendStates = BlendStates::GetSingleton();

	static std::once_flag setup;
	std::call_once(setup, [&]() {
		auto device = globals::d3d::device;

		for (int a = 0; a < 7; a++) {
			for (int b = 0; b < 2; b++) {
				for (int c = 0; c < 13; c++) {
					for (int d = 0; d < 2; d++) {
						forwardBlendStates[a][b][c][d] = blendStates->a[a][b][c][d];

						if (forwardBlendStates[a][b][c][d]) {
							D3D11_BLEND_DESC blendDesc;
							forwardBlendStates[a][b][c][d]->GetDesc(&blendDesc);

							blendDesc.IndependentBlendEnable = true;

							// Default to original blending method
							for (int i = 1; i < 8; i++) {
								blendDesc.RenderTarget[i].BlendEnable = blendDesc.RenderTarget[0].BlendEnable;
								blendDesc.RenderTarget[i].SrcBlend = blendDesc.RenderTarget[0].SrcBlend;
								blendDesc.RenderTarget[i].DestBlend = blendDesc.RenderTarget[0].DestBlend;
								blendDesc.RenderTarget[i].BlendOp = blendDesc.RenderTarget[0].BlendOp;
								blendDesc.RenderTarget[i].SrcBlendAlpha = blendDesc.RenderTarget[0].SrcBlendAlpha;
								blendDesc.RenderTarget[i].DestBlendAlpha = blendDesc.RenderTarget[0].DestBlendAlpha;
								blendDesc.RenderTarget[i].BlendOpAlpha = blendDesc.RenderTarget[0].BlendOpAlpha;
								blendDesc.RenderTarget[i].RenderTargetWriteMask = blendDesc.RenderTarget[0].RenderTargetWriteMask;
							}

							// Normals and motion vectors must use alpha blending
							for (int i = 1; i < 3; i++) {
								blendDesc.RenderTarget[i].BlendEnable = blendDesc.RenderTarget[0].BlendEnable;
								blendDesc.RenderTarget[i].SrcBlend = D3D11_BLEND_SRC_ALPHA;
								blendDesc.RenderTarget[i].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
								blendDesc.RenderTarget[i].BlendOp = D3D11_BLEND_OP_ADD;
								blendDesc.RenderTarget[i].SrcBlendAlpha = D3D11_BLEND_SRC_ALPHA;
								blendDesc.RenderTarget[i].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
								blendDesc.RenderTarget[i].BlendOpAlpha = D3D11_BLEND_OP_ADD;
								blendDesc.RenderTarget[i].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
							}

							DX::ThrowIfFailed(device->CreateBlendState(&blendDesc, &deferredBlendStates[a][b][c][d]));
						} else {
							deferredBlendStates[a][b][c][d] = nullptr;
						}
					}
				}
			}
		}
	});

	// Set modified blend states
	for (int a = 0; a < 7; a++) {
		for (int b = 0; b < 2; b++) {
			for (int c = 0; c < 13; c++) {
				for (int d = 0; d < 2; d++) {
					blendStates->a[a][b][c][d] = deferredBlendStates[a][b][c][d];
				}
			}
		}
	}

	CS_ENGINE_READ(Shaders, RecordTime, globals::game::stateUpdateFlags)->set(RE::BSGraphics::ShaderFlags::DIRTY_ALPHA_BLEND);
}

void Deferred::ResetBlendStates()
{
	auto blendStates = BlendStates::GetSingleton();

	// Restore modified blend states
	for (int a = 0; a < 7; a++) {
		for (int b = 0; b < 2; b++) {
			for (int c = 0; c < 13; c++) {
				for (int d = 0; d < 2; d++) {
					blendStates->a[a][b][c][d] = forwardBlendStates[a][b][c][d];
				}
			}
		}
	}

	CS_ENGINE_READ(Shaders, Other, globals::game::stateUpdateFlags)->set(RE::BSGraphics::ShaderFlags::DIRTY_ALPHA_BLEND);
}

template <typename T>
void Deferred::SetShadowCascadeParameters(T& lightData, DirectionalShadowLightData& dd, const RE::BSShadowDirectionalLight& sun)
{
	const auto count = std::min(lightData.shadowmapDescriptors.size(), static_cast<uint32_t>(std::size(dd.ShadowProj)));
	for (uint32_t i = 0; i < count; i++) {
		auto proj = DirectX::XMLoadFloat4x4(reinterpret_cast<const DirectX::XMFLOAT4X4*>(&lightData.shadowmapDescriptors[i].lightTransform));
		DirectX::XMStoreFloat4x4(&dd.ShadowProj[i], proj);

		DirectX::XMMATRIX invProj = DirectX::XMMatrixInverse(nullptr, proj);
		DirectX::XMStoreFloat4x4(&dd.InvShadowProj[i], invProj);
	}

	constexpr auto distant = static_cast<uint32_t>(std::extent_v<decltype(dd.ShadowProj)>);
	if (sun.shadowMapCount > distant && lightData.shadowmapDescriptors.size() > distant) {
		dd.DistantEndSplit = sun.GetShadowDirectionalLightRuntimeData().endSplitDistances[distant];
		dd.DistantShadowProj = *reinterpret_cast<const DirectX::XMFLOAT4X4*>(&lightData.shadowmapDescriptors[distant].lightTransform);
	}
}

bool Deferred::GetDirectionalShadowLightData(DirectionalShadowLightData& a_out)
{
	ZoneScoped;
	// Native's render side reads the casters' light set, made on the game side after the maps' bookkeeping.
	if (const auto* set = DCLF::Features::Shadows::Native::RenderSet(); set && !Snapshot::EngineReads::InCapture()) {
		if (!set->sun.light)
			return false;
		DirectionalShadowLightData dd{};
		dd.EndSplitDistances = float2{ set->sun.end[0], set->sun.end[1] };
		dd.StartSplitDistances = float2{ set->sun.start[0], set->sun.start[1] };
		const auto count = std::min(set->sun.descriptors.size(), std::size(dd.ShadowProj));
		for (std::size_t i = 0; i < count; i++) {
			const auto proj = DirectX::XMLoadFloat4x4(reinterpret_cast<const DirectX::XMFLOAT4X4*>(set->sun.descriptors[i].lightTransform.data()));
			DirectX::XMStoreFloat4x4(&dd.ShadowProj[i], proj);
			DirectX::XMStoreFloat4x4(&dd.InvShadowProj[i], DirectX::XMMatrixInverse(nullptr, proj));
		}
		constexpr auto distant = std::size(dd.ShadowProj);
		if (set->sun.maps > distant && set->sun.descriptors.size() > distant) {
			dd.DistantEndSplit = set->sun.end[distant];
			std::memcpy(&dd.DistantShadowProj, set->sun.descriptors[distant].lightTransform.data(), sizeof(dd.DistantShadowProj));
		}
		a_out = dd;
		return true;
	}
	auto* shadowSceneNode = CS_ENGINE_READ(ShaderManagerState, RecordTime, globals::game::smState)->shadowSceneNode[0];
	if (!shadowSceneNode)
		return false;

	auto* sunShadowLight = shadowSceneNode->GetRuntimeData().sunShadowDirLight;
	if (!sunShadowLight)
		return false;

	DirectionalShadowLightData dd{};
	auto& dirData = sunShadowLight->GetShadowDirectionalLightRuntimeData();
	dd.EndSplitDistances = float2{ dirData.endSplitDistances[0], dirData.endSplitDistances[1] };
	dd.StartSplitDistances = float2{ dirData.startSplitDistances[0], dirData.startSplitDistances[1] };

	SetShadowCascadeParameters(sunShadowLight->GetRuntimeData(), dd, *sunShadowLight);
	a_out = dd;
	return true;
}

Deferred::DirectionalShadowLatch Deferred::LatchDirectionalShadow()
{
	DirectionalShadowLatch latch;
	if (!globals::deferred || !globals::deferred->GetDirectionalShadowLightData(latch.light))
		return latch;
	latch.lit = true;
	latch.map = globals::deferred->GetDirectionalShadowMap();
	return latch;
}

namespace
{
	// The last sun shadow record, which a frame with no sun shadow light keeps.
	Deferred::DirectionalShadowLightData g_lastDirectionalShadow{};
}

const Deferred::DirectionalShadowLightData& Deferred::LastDirectionalShadowLightData() { return g_lastDirectionalShadow; }

void Deferred::CopyShadowLightData()
{
	ZoneScoped;
	CS_GPU_ZONE(globals::state->tracyCtx, "CopyShadowLightData");
	if (DirectionalShadowLightData dd{}; GetDirectionalShadowLightData(dd)) {
		g_lastDirectionalShadow = dd;
		directionalShadowDataFrame = globals::state->frameCount;
	} else
		directionalShadowDataFrame = UINT32_MAX;
}

void Deferred::CaptureDirectionalShadowMap(ID3D11ShaderResourceView* a_shadowMap)
{
	directionalShadowMap = nullptr;
	directionalShadowMapFrame = UINT32_MAX;
	if (!globals::state->HasDirectionalShadows())
		return;

	winrt::com_ptr<ID3D11ShaderResourceView> shadowMap;
	shadowMap.copy_from(a_shadowMap);
	if (!shadowMap)
		return;

	D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
	shadowMap->GetDesc(&desc);
	if (desc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2DARRAY || desc.Texture2DArray.ArraySize < 2)
		return;

	directionalShadowMap = std::move(shadowMap);
	directionalShadowMapFrame = globals::state->frameCount;
}

ID3D11ShaderResourceView* Deferred::GetDirectionalShadowMap() const
{
	const auto frame = globals::state->frameCount;
	if (directionalShadowDataFrame != frame || !globals::state->HasDirectionalShadows())
		return nullptr;
	if (directionalShadowMapFrame == frame)
		return directionalShadowMap.get();
	// Sunlit interiors can render cascades without drawing the vanilla shadow mask.
	return Util::IsInterior() ? GetSunCascadeDepth() : nullptr;
}

std::vector<std::pair<const char*, const char*>> Deferred::CompositeDefines(bool a_interior, bool a_ssgiSpecular)
{
	std::vector<std::pair<const char*, const char*>> defines;

	if (a_interior)
		defines.push_back({ "INTERIOR", nullptr });

	if (globals::features::dynamicCubemaps.loaded)
		defines.push_back({ "DYNAMIC_CUBEMAPS", nullptr });

	// Interiors have no sky to occlude.
	if (!a_interior && globals::features::skylighting.loaded)
		defines.push_back({ "SKYLIGHTING", nullptr });

	if (globals::features::screenSpaceGI.loaded) {
		defines.push_back({ "SSGI", nullptr });
		if (a_ssgiSpecular)
			defines.push_back({ "SSGI_SPECULAR", nullptr });
	}

	if (globals::features::ibl.loaded)
		defines.push_back({ "IBL", nullptr });

	// TERRAIN_BLENDING flips DepthTexture's HLSL type from `Texture2D<unorm float>`
	// (R24_UNORM_X8_TYPELESS game depth) to `Texture2D<float>` (R32_FLOAT blendedDepth).
	if (globals::features::terrainBlending.loaded)
		defines.push_back({ "TERRAIN_BLENDING", nullptr });

	return defines;
}

void Deferred::Hooks::Main_RenderShadowMaps::thunk()
{
	if (PluginsOnly::active)
		return;
	NativeHooks::Fired<Main_RenderShadowMaps>();
	Feature::ForEachLoadedFeature("PreShadowMaps", [](Feature* feature) { feature->PreShadowMaps(); }, true, &Feature::WantsPreShadowMapsHook);
	std::optional<GpuFrameTimer::Section> gpuSection("Shadow maps");
	// DCLF's pre-hook: the scene graph and the main culling are final here, the shadow views are drawn
	// inside the call, and the main accumulator's passes are complete only once it returns.
	globals::features::drawcallLimitFix.BeforeShadowMaps();
	// The occlusion maps DCLF draws this frame, set up and cleared before the engine's shadow maps (whose state
	// setup follows): DCLF's shadow epoch below draws them with the shadow views.
	globals::features::skylighting.RenderOcclusionAtShadowMaps();
	globals::features::drawcallLimitFix.RenderPrecipitationAtShadowMaps();
	// CS renders the kept lights' shadow maps itself (DCLF's Features/Shadows/Native); the engine's function is not entered.
	DCLF::Features::Shadows::Native::RenderShadowMaps();
	globals::features::drawcallLimitFix.AfterShadowMaps();
	gpuSection.reset();
	Feature::ForEachLoadedFeature("PostShadowMaps", [](Feature* feature) { feature->PostShadowMaps(); }, true, &Feature::WantsPostShadowMapsHook);
	globals::deferred->EarlyPrepasses();
	// Main's depth pass comes next. It has a section of its own only with Terrain Blending, whose hook wraps it.
	GpuFrameTimer::NameSection("Before the world (depth prepass)");
};

void Deferred::Hooks::Main_RenderWorld::thunk(bool a1)
{
	NativeHooks::Fired<Main_RenderWorld>();
	std::optional<GpuFrameTimer::Section> gpuSection("World: setup");
	auto* const state = globals::state;
	state->permutationData.ExtraShaderDescriptor |= static_cast<uint32_t>(State::ExtraShaderDescriptors::InWorld);
	state->inWorld = true;
	// Native drives Main::RenderWorld's work itself; the engine's function is not entered.
	RenderGraph::Engine::Native::RenderWorld(a1);

	state->inWorld = false;
	state->permutationData.ExtraShaderDescriptor &= ~static_cast<uint32_t>(State::ExtraShaderDescriptors::InWorld);
	gpuSection.reset();
	GpuFrameTimer::NameSection("After the world (post-processing, interface)");
};

void Deferred::WorldStart()
{
	if (globals::state->inWorld) {
		// Here is where the first opaque objects start rendering
		GpuFrameTimer::NameSection("World: opaque, sky and decals");
		StartDeferred();
		if (globals::features::drawcallLimitFix.loaded)
			globals::features::drawcallLimitFix.BeforeOpaquePass();
	}
}

void Deferred::WorldOpaqueEnd()
{
	if (globals::state->inWorld) {
		// The opaque batches are done: DCLF draws its objects where the engine would have, before anything
		// that blends onto or tests against them.
		if (globals::features::drawcallLimitFix.loaded)
			globals::features::drawcallLimitFix.AfterOpaquePass();

		auto& terrainBlending = globals::features::terrainBlending;
		if (terrainBlending.loaded && (terrainBlending.FrameEnabled() || terrainBlending.useTerrainVT))
			terrainBlending.RestoreDepthTable();
	}

	EndDeferred();

	// The main pass's membrane group (FUN_1414b3d50) follows the blended decals. DCLF draws the world's membranes here.
	if (globals::state->inWorld && globals::features::drawcallLimitFix.loaded)
		globals::features::drawcallLimitFix.DrawMembranes();

	// After this point, water starts rendering
	if (globals::state->inWorld)
		GpuFrameTimer::NameSection("World: water, effects and transparents");
}

void Deferred::BeginReflectionFace(bool a_prepasses)
{
	if (a_prepasses)
		ReflectionsPrepasses();
	globals::state->permutationData.ExtraShaderDescriptor |= static_cast<uint32_t>(State::ExtraShaderDescriptors::IsReflections);
}

void Deferred::EndReflectionFace()
{
	globals::state->permutationData.ExtraShaderDescriptor &= ~static_cast<uint32_t>(State::ExtraShaderDescriptors::IsReflections);
}

void Deferred::Hooks::Main_RenderFirstPersonView::thunk(bool, bool)
{
	NativeHooks::Fired<Main_RenderFirstPersonView>();
	const GpuFrameTimer::Section gpuSection("First person");
	auto* const state = globals::state;
	state->permutationData.ExtraShaderDescriptor |= static_cast<uint32_t>(State::ExtraShaderDescriptors::InWorld);
	// Native draws first person itself; the engine's function is not entered.
	RenderGraph::Engine::Native::RenderFirstPersonView();
	state->permutationData.ExtraShaderDescriptor &= ~static_cast<uint32_t>(State::ExtraShaderDescriptors::InWorld);
}
