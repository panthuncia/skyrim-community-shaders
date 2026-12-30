#include "Deferred.h"
#include "Features/ViewAtmosphere.h"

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

#include "DeferredClears.h"
#include "DeferredComposite.h"
#include "EnginePorts/Skeleton/Skeleton.h"
#include "EnginePorts/Targets/DisplayFill.h"
#include "EnginePorts/Targets/EngineTargets.h"
#include "Features/DrawcallLimitFix/Features/Shadows/Native/LightSet.h"
#include "Features/DrawcallLimitFix/Features/Shadows/Native/NativeCasters.h"
#include "Features/DrawcallLimitFix/Native/RenderDepth.h"
#include "Features/DrawcallLimitFix/Native/RenderWorld.h"
#include "RenderGraph/Frame/TapErrors.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/Native/EngineAccess.h"
#include "RenderGraph/Native/WorldPass.h"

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
		// Masks2 holds vertexAO; UNORM16 can be blended.
		{ MASKS2, "Deferred::Masks2", DXGI_FORMAT_R16_UNORM },
		// TAA water history buffers need RGBA16: alpha stores premultiplied coverage for ISWaterBlend.
		{ RE::RENDER_TARGETS::kWATER_1, "Deferred::Water1", DXGI_FORMAT_R16G16B16A16_FLOAT },
		{ RE::RENDER_TARGETS::kWATER_2, "Deferred::Water2", DXGI_FORMAT_R16G16B16A16_FLOAT },
	};
}

void Deferred::SetupResources()
{
	DeferredComposite::Get().Setup();
	DeferredClears::Get().Setup();
	// Upscaling's display client fills the display pair itself, since the upscaler may write it.
	if (!globals::features::upscaling.loaded)
		RenderGraph::Engine::Targets::DisplayFill::Declare();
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

	Feature::ForEachLoadedFeature("ReflectionsPrepass", [](Feature* feature) { feature->ReflectionsPrepass(); }, &Feature::FrameCallbacks::reflectionsPrepass);
	FrameAnchors::Run(FrameAnchors::Anchor::ReflectionsPrepass);
	{
		ZoneScopedN("CS.ViewAtmosphere.ObserveReflection");
		globals::features::viewAtmosphere.ObserveReflection();
	}
}

namespace
{
	Deferred::SunShadow g_sunShadow;

	/** @brief Keeps the light set's sun, once the shadow maps are rendered. */
	void LatchSunShadow()
	{
		ZoneScoped;
		const auto* set = DCLF::Features::Shadows::Native::RenderSet();
		g_sunShadow.lit = set && set->sun.light;
		// A sunlit interior can draw the cascades without drawing a shadow mask.
		g_sunShadow.map = g_sunShadow.lit && Util::IsInterior() && globals::state->HasDirectionalShadows();
		if (!g_sunShadow.lit)
			return;
		const auto& sun = set->sun;
		auto& light = g_sunShadow.light;
		light = {};
		light.EndSplitDistances = float2{ sun.end[0], sun.end[1] };
		light.StartSplitDistances = float2{ sun.start[0], sun.start[1] };
		const auto transform = [&](std::size_t a_index) { return reinterpret_cast<const DirectX::XMFLOAT4X4*>(sun.descriptors[a_index].lightTransform.data()); };
		constexpr std::size_t distant = std::extent_v<decltype(light.ShadowProj)>;
		for (std::size_t i = 0; i < std::min(sun.descriptors.size(), distant); i++) {
			const auto proj = DirectX::XMLoadFloat4x4(transform(i));
			DirectX::XMStoreFloat4x4(&light.ShadowProj[i], proj);
			DirectX::XMStoreFloat4x4(&light.InvShadowProj[i], DirectX::XMMatrixInverse(nullptr, proj));
		}
		if (sun.maps > distant && sun.descriptors.size() > distant) {
			light.DistantEndSplit = sun.end[distant];
			light.DistantShadowProj = *transform(distant);
		}
	}
}

void Deferred::EarlyPrepasses()
{
	ZoneScoped;

	// Main::RenderShadowMaps returned: a main depth copy from here on is RenderDepth's, not the reflection cubemap's.
	RenderGraph::Engine::Skeleton::ShadowMapsReturned();

	sceneDepthFinal = false;

	globals::state->UpdateSharedData(false);

	LatchSunShadow();

	Feature::ForEachLoadedFeature("EarlyPrepass", [](Feature* feature) { feature->EarlyPrepass(); }, &Feature::FrameCallbacks::earlyPrepass);
	FrameAnchors::Run(FrameAnchors::Anchor::EarlyPrepass);
}

void Deferred::PrepassPasses()
{
	ZoneScoped;

	{
		ZoneScopedN("CS.ViewAtmosphere.Prepare");
		globals::features::viewAtmosphere.Prepare();
	}
	Feature::ForEachLoadedFeature("Prepass", [](Feature* feature) { feature->Prepass(); }, &Feature::FrameCallbacks::prepass);
	FrameAnchors::Run(FrameAnchors::Anchor::Prepass);
}

void Deferred::StartDeferred()
{
	sceneDepthFinal = false;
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

	// Publish the finished opaque depth before any post-geometry pass reads it. The z-prepass
	// depth omits alpha-tested geometry (rocks, cliffs, road edges), so SSGI, SSS and the
	// composite would otherwise see the background where those objects stand. Water also
	// samples this copy for edge fade and refraction.
	RenderGraph::Engine::Native::Access::MustTake(RenderGraph::Engine::Skeleton::CopyPostZPrepassDepth(), "the finished opaque depth's copy");
	sceneDepthFinal = true;
	FrameAnchors::Run(FrameAnchors::Anchor::DeferredPasses);

	bool interior = Util::IsInterior();

	const auto& ssgi = globals::features::screenSpaceGI;

	auto dispatchCount = Util::RenderDispatchCount();

	auto& sss = globals::features::subsurfaceScattering;
	if (sss.loaded) {
		ZoneScopedN("CS.Deferred.SSS");
		sss.AfterDeferredPasses();
	}

	auto& dynamicCubemaps = globals::features::dynamicCubemaps;
	if (dynamicCubemaps.loaded) {
		ZoneScopedN("CS.Deferred.UpdateCubemap");
		dynamicCubemaps.UpdateCubemap();
	}

	// Deferred Composite
	{
		ZoneScopedN("CS.Deferred.CompositeInputs");
		auto& composite = DeferredComposite::Get();
		composite.SetFrame({ .interior = interior,
			.ssgiSpecular = ssgi.loaded && ssgi.FrameSpecularGI(),
			.main = static_cast<std::uint32_t>(forwardRenderTargets[0]),
			.normals = static_cast<std::uint32_t>(forwardRenderTargets[2]),
			.groupsX = dispatchCount.x,
			.groupsY = dispatchCount.y });
		FrameAnchors::Run(FrameAnchors::Anchor::DeferredComposite);

		if (composite.Lagged()) {
			static Util::ReasonLog s_lag("[ORG] Deferred composite: the composite lags (its stage's schedule does not hold it yet); nothing composites this frame");
			s_lag.Report("first build");
		} else if (!composite.Composited()) {
			RenderGraph::Frame::Driver::NoteTapError(RenderGraph::Frame::Driver::TapError::Refused, RenderGraph::Frame::SegmentId::Count,
				fmt::format("the deferred composite could not run on the graph: {}", composite.Refusal()));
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

	FrameAnchors::Run(FrameAnchors::Anchor::PostComposite);
}

void Deferred::EndDeferred()
{
	DeferredPasses();  // Perform deferred passes and composite forward buffers

	deferredPass = false;

	ResetBlendStates();
}

void Deferred::MakeBlendStates()
{
	static std::once_flag setup;
	std::call_once(setup, [&]() {
		auto blendStates = BlendStates::GetSingleton();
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
}

void Deferred::OverrideBlendStates()
{
	MakeBlendStates();
	auto blendStates = BlendStates::GetSingleton();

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
}

const Deferred::SunShadow& Deferred::Sun() { return g_sunShadow; }

void Deferred::NoteSunMask()
{
	g_sunShadow.map = g_sunShadow.lit && globals::state->HasDirectionalShadows();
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
	// The scene graph and the main culling are final here, and the shadow views are drawn inside the call.
	globals::features::drawcallLimitFix.BeforeShadowMaps();
	// Set up and cleared before the shadow maps' own state. DCLF's shadow epoch below draws them with the shadow views.
	globals::features::skylighting.RenderOcclusionAtShadowMaps();
	globals::features::drawcallLimitFix.RenderPrecipitationAtShadowMaps();
	// CS renders the kept lights' shadow maps itself; the engine's function is not entered.
	DCLF::Features::Shadows::Native::RenderShadowMaps();
	globals::features::drawcallLimitFix.AfterShadowMaps();
	globals::deferred->EarlyPrepasses();
};

void Deferred::Hooks::Main_RenderWorld::thunk(bool)
{
	NativeHooks::Fired<Main_RenderWorld>();
	auto* const state = globals::state;
	state->permutationData.ExtraShaderDescriptor |= static_cast<uint32_t>(State::ExtraShaderDescriptors::InWorld);
	state->inWorld = true;
	// CS drives Main::RenderWorld's work itself; the engine's function is not entered.
	RenderGraph::Engine::Native::RenderWorld();

	state->inWorld = false;
	state->permutationData.ExtraShaderDescriptor &= ~static_cast<uint32_t>(State::ExtraShaderDescriptors::InWorld);
};

void Deferred::WorldStart()
{
	StartDeferred();
	globals::features::drawcallLimitFix.BeforeOpaquePass();
}

void Deferred::WorldOpaqueEnd()
{
	// DCLF draws its objects where the engine would have, before anything that blends onto or tests against them.
	globals::features::drawcallLimitFix.AfterOpaquePass();

	auto& terrainBlending = globals::features::terrainBlending;
	if (terrainBlending.loaded && (terrainBlending.FrameEnabled() || terrainBlending.useTerrainVT))
		terrainBlending.RestoreDepthTable();

	EndDeferred();

	// The main pass's membrane group (AE 106587) follows the blended decals.
	globals::features::drawcallLimitFix.DrawMembranes();
}

void Deferred::Hooks::Main_RenderFirstPersonView::thunk(bool, bool)
{
	NativeHooks::Fired<Main_RenderFirstPersonView>();
	auto* const state = globals::state;
	state->permutationData.ExtraShaderDescriptor |= static_cast<uint32_t>(State::ExtraShaderDescriptors::InWorld);
	// CS draws first person itself; the engine's function is not entered.
	RenderGraph::Engine::Native::RenderFirstPersonView();
	state->permutationData.ExtraShaderDescriptor &= ~static_cast<uint32_t>(State::ExtraShaderDescriptors::InWorld);
}
