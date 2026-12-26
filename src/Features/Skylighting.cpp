#include "Skylighting.h"
#include "Snapshot/CoreFrame.h"
#include "Snapshot/EngineReads.h"
#include "Snapshot/FrameCamera.h"
#include "Snapshot/PrecipitationOcclusion.h"
#include "Snapshot/Publication.h"

#include "DrawcallLimitFix.h"
#include "Features/Skylighting/ORGSkylighting.h"
#include "I18n/I18n.h"
#include "RenderGraph/FrameClock.h"
#include "ShaderCache.h"
#include "State.h"
#include "Utils/NativeHooks.h"
#include "Utils/SphericalHarmonics.h"
#include "Utils/VersionedRelocation.h"

#include <numbers>

#define I18N_KEY_PREFIX "feature.skylighting."

Skylighting::Skylighting()
{
	resets.Bind(CS::SettingRegistry::Declare("Skylighting.resets"));
}

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	Skylighting::Settings,
	MaxZenith,
	MinDiffuseVisibility,
	MinSpecularVisibility)

void Skylighting::LoadSettings(json& o_json)
{
	settings = o_json;
	// A negative or non-finite zenith turns the probe sample disc radius into NaN
	settings.MaxZenith = std::isfinite(settings.MaxZenith) ? std::clamp(settings.MaxZenith, 0.0f, std::numbers::pi_v<float> / 2.0f) : Settings{}.MaxZenith;
}

void Skylighting::SaveSettings(json& o_json)
{
	o_json = settings;
}

void Skylighting::RestoreDefaultSettings()
{
	settings = {};
}

void Skylighting::ResetSkylighting()
{
	zenithValid = false;
	zenithEyePending = false;
	// Taken first: a load's end (the game thread's menu event) during this reset queues another.
	queuedResetSkylighting.store(false);
	ORGSkylighting::Get().QueueReset(*this);
	// The grid's bottom is stale until the next in-world buffer update, so this frame culls no occluder below it.
	probeGridBottomZ = -FLT_MAX;
}

void Skylighting::DrawSettings()
{
	ImGui::Text("%s", T(TKEY("min_visibility_desc"), "Minimum visibility values. Diffuse darkens objects. Specular removes the sky from reflections."));
	ImGui::SliderFloat(T(TKEY("diffuse_min_visibility"), "Diffuse Min Visibility"), &settings.MinDiffuseVisibility, 0.01f, 1.f, "%.2f");
	ImGui::SliderFloat(T(TKEY("specular_min_visibility"), "Specular Min Visibility"), &settings.MinSpecularVisibility, 0.01f, 1.f, "%.2f");

	ImGui::Separator();

	if (Util::Button(T(TKEY("rebuild"), "Rebuild Skylighting")))
		ResetSkylighting();

	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("rebuild_tooltip"), "Changes below require rebuilding, a loading screen, or moving away from the current location to apply."));

	ImGui::SliderAngle(T(TKEY("max_zenith"), "Max Zenith Angle"), &settings.MaxZenith, 0, 90, "%.0f deg", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("max_zenith_tooltip"), "Smaller angles creates more focused top-down shadow."));
}

void Skylighting::SetupResources()
{
	auto renderer = CS_ENGINE_READ(Renderer, Other, globals::game::renderer);
	auto& precipitationOcclusion = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kPRECIPITATION_OCCLUSION_MAP];

	// The sky map is drawn as the engine's precipitation mask is, into a target of the same shape.
	D3D11_TEXTURE2D_DESC texDesc{};
	D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
	REX::W32::AsReal(precipitationOcclusion.texture)->GetDesc(&texDesc);
	REX::W32::AsReal(precipitationOcclusion.views[0])->GetDesc(&dsvDesc);
	ORGSkylighting::Get().Setup(*this, texDesc, dsvDesc.Format);
}

Skylighting::SkylightingCB Skylighting::GetCommonBufferData(bool a_inWorld)
{
	if (!a_inWorld)
		return Skylighting::SkylightingCB{};

	if (globals::state->isMapMenuOpen)
		return Skylighting::SkylightingCB{};

	auto eyePosNI = Util::GetEyePosition();
	auto eyePos = float3{ eyePosNI.x, eyePosNI.y, eyePosNI.z };

	if (zenithEyePending) {
		zenithEyePos = eyePos;
		zenithValid = true;
		zenithEyePending = false;
	}

	float3 cellSize = {
		occlusionDistance / probeArrayDims[0],
		occlusionDistance / probeArrayDims[1],
		occlusionDistance * .5f / probeArrayDims[2]
	};
	auto cellID = eyePos / cellSize;
	cellID = float3{ round(cellID.x), round(cellID.y), round(cellID.z) };
	auto cellOrigin = cellID * cellSize;
	probeGridBottomZ = ProbeGridBottomZ(eyePos.z);
	gridCell = cellID;
	// Probes that came into the grid since the last update hold another place's data. The margin marks them as invalid by how far the
	// grid moved, which works only below the grid's size: after a longer jump no probe is valid, as a margin of the whole grid says.
	// The same after a stay without a sky, where the probes are not updated: the grid may come back near where it was, in another world.
	const float3 moved = updatedGridCell - cellID;
	const std::array<int, 3> dims{ static_cast<int>(probeArrayDims[0]), static_cast<int>(probeArrayDims[1]), static_cast<int>(probeArrayDims[2]) };
	const bool left = probesStale || std::abs(moved.x) >= dims[0] || std::abs(moved.y) >= dims[1] || std::abs(moved.z) >= dims[2];
	const std::array<int, 3> margin = left ? dims : std::array<int, 3>{ static_cast<int>(moved.x), static_cast<int>(moved.y), static_cast<int>(moved.z) };

	// Until the revision with the volumes is adopted, the grid lies far away. Every reader then finds its position outside the grid and
	// takes full visibility, which is also what new volumes hold.
	constexpr float kFarAway = 1e7f;
	const float3 posOffset = ORGSkylighting::Get().VolumesExist() ? float3(cellOrigin - eyePos) : float3{ kFarAway, kFarAway, kFarAway };

	return {
		.OcclusionViewProj = OcclusionTransform,
		.ZenithViewProj = ZenithTransform,
		.OcclusionSHBasis4Pi = OcclusionSHBasis4Pi,
		.PosOffset = posOffset,
		.ArrayOrigin = {
			((int)cellID.x - probeArrayDims[0] / 2) % probeArrayDims[0],
			((int)cellID.y - probeArrayDims[1] / 2) % probeArrayDims[1],
			((int)cellID.z - probeArrayDims[2] / 2) % probeArrayDims[2] },
		.ValidMargin = { margin[0], margin[1], margin[2] },
		.ZenithOffset = eyePos - zenithEyePos,
		// False once Skylighting is switched off live: its capture is no longer bound for the shaders that read it
		.ZenithValid = loaded && zenithValid,
		.MinDiffuseVisibility = settings.MinDiffuseVisibility,
		.MinSpecularVisibility = settings.MinSpecularVisibility,
		.AccumulateOcclusion = !zenithFrame
	};
}

void Skylighting::Prepass()
{
	if (globals::state->isMapMenuOpen)
		return;

	// Without a sky every reader takes unit SH and full visibility (SharedData::InInterior), though an interior cell that shows its
	// sky has a full one. The probes keep the place outside until the next update there.
	const bool read = !Util::IsInterior();
	if (!read)
		probesStale = true;

	// Probes update under a full sky only, as the capture found it.
	if (!Snapshot::Core().fullSky)
		return;

	if (read)
		ORGSkylighting::Get().Update(*this);
	else
		ORGSkylighting::Get().ClearFirstMap();
	probeVolumesStand = true;
}

void Skylighting::PostPostLoad()
{
	stl::write_thunk_call<Main_Precipitation_RenderOcclusion>(REL::RelocationID(35560, 36559).address() + Util::VersionedRelocation::Select(0x3A1, 0x3A1, 0x3BF));
	NativeHooks::Reached<Main_Precipitation_RenderOcclusion>();

	MenuOpenCloseEventHandler::Register();
}

//////////////////////////////////////////////////////////////

std::uint32_t Skylighting::OcclusionTechnique(const RE::BSLightingShaderProperty* a_property, RE::BSGeometry* a_geometry, bool a_skylighting, bool a_ignoreRadius)
{
	using enum RE::BSShaderProperty::EShaderPropertyFlag;
	using enum RE::BSUtilityShader::Flags;

	if (!a_property || !a_geometry)
		return 0;
	if (a_skylighting) {
		if (a_property->flags.any(kSkinned) && a_property->flags.none(kTreeAnim))
			return 0;
	} else {
		if (a_property->flags.any(kSkinned))
			return 0;
	}

	constexpr float minOccluderRadius = 32.0f;
	const bool validOccluder = a_property->flags.any(kZBufferWrite) &&
		a_property->flags.none(kRefraction, kTempRefraction, kLODLandscape, kEyeReflect, kDecal, kDynamicDecal) &&
		(a_skylighting || a_property->flags.none(kMultiTextureLandscape, kNoLODLandBlend));
	if (!validOccluder || (!a_ignoreRadius && !(a_geometry->worldBound.radius > minOccluderRadius)))
		return 0;

	if (a_skylighting) {
		// Only occluders above a probe lie on its ray to the sky
		const auto& skylighting = globals::features::skylighting;
		if (a_geometry->worldBound.center.z + a_geometry->worldBound.radius < skylighting.probeGridBottomZ - OCCLUSION_BELOW_GRID_MARGIN)
			return 0;

		if (a_geometry->GetUserData()) {
			RE::BSFadeNode* fadeNode = nullptr;

			RE::NiNode* parent = a_geometry->parent;
			while (parent && !fadeNode) {
				fadeNode = parent->AsFadeNode();
				parent = parent->parent;
			}

			if (fadeNode) {
				static const RE::BSFixedString bsxKey{ "BSX" };
				if (auto extraData = fadeNode->GetExtraData(bsxKey)) {
					auto bsxFlags = (RE::BSXFlags*)extraData;
					auto value = static_cast<int32_t>(bsxFlags->value);

					if (value & (static_cast<int32_t>(RE::BSXFlags::Flag::kRagdoll) |
									static_cast<int32_t>(RE::BSXFlags::Flag::kDynamic) |
									static_cast<int32_t>(RE::BSXFlags::Flag::kAddon) |
									static_cast<int32_t>(RE::BSXFlags::Flag::kNeedsTransformUpdate) |
									static_cast<int32_t>(RE::BSXFlags::Flag::kMagicShaderParticles) |
									static_cast<int32_t>(RE::BSXFlags::Flag::kLights) |
									static_cast<int32_t>(RE::BSXFlags::Flag::kBreakable) |
									static_cast<int32_t>(RE::BSXFlags::Flag::kSearchedBreakable))) {
						return 0;
					}
				}
			}
		}
	}

	stl::enumeration<RE::BSUtilityShader::Flags> technique;
	technique.set(RenderDepth);

	if (a_property->flags.any(kVertexColors)) {
		technique.set(Vc);
	}

	const auto alphaProperty = static_cast<RE::NiAlphaProperty*>(a_geometry->GetGeometryRuntimeData().alphaProperty.get());
	if (alphaProperty && alphaProperty->GetAlphaTesting()) {
		technique.set(Texture);
		technique.set(AlphaTest);
	}

	if (a_property->flags.any(kLODObjects, kHDLODObjects)) {
		technique.set(LodObject);
	}

	if (a_property->flags.any(kTreeAnim)) {
		technique.set(TreeAnim);
	}
	return technique.underlying();
}

void Skylighting::QuarterFrustum(RE::NiFrustum& a_frustum)
{
	const uint corner = globals::features::skylighting.frameCount % 4;
	const float frustumSize = a_frustum.fTop;
	a_frustum.fBottom = (corner == 0 || corner == 1) ? -frustumSize : 0.0f;
	a_frustum.fLeft = (corner == 0 || corner == 2) ? -frustumSize : 0.0f;
	a_frustum.fRight = (corner == 1 || corner == 3) ? frustumSize : 0.0f;
	a_frustum.fTop = (corner == 2 || corner == 3) ? frustumSize : 0.0f;
}

float Skylighting::ProbeGridBottomZ(float a_eyeZ) const
{
	const float cellSizeZ = occlusionDistance * .5f / probeArrayDims[2];
	return round(a_eyeZ / cellSizeZ) * cellSizeZ - cellSizeZ * probeArrayDims[2] * .5f;
}

void Skylighting::BeginOcclusionFrame()
{
	const auto frame = RenderGraph::FrameClock::BeginFrame();
	if (occlusionFrame == frame)
		return;
	occlusionFrame = frame;

	if (queuedResetSkylighting)
		ResetSkylighting();

	frameCount++;
	// Every ZENITH_INTERVAL-th capture looks straight down instead, once the graph can copy it (ZenithReady).
	zenithDue = frameCount % ZENITH_INTERVAL == 0;
	zenithFrame = false;

	float2 vPoint;
	{
		constexpr float rcpRandMax = 1.f / RAND_MAX;
		static int randSeed = std::rand();
		static uint randFrameCount = 0;

		// r2 sequence
		vPoint = float2(randSeed * rcpRandMax) + (float)randFrameCount * float2(0.245122333753f, 0.430159709002f);
		vPoint.x -= static_cast<unsigned long long>(vPoint.x);
		vPoint.y -= static_cast<unsigned long long>(vPoint.y);

		randFrameCount++;
		if (randFrameCount == 1000) {
			randFrameCount = 0;
			randSeed = std::rand();
		}

		// disc transformation
		vPoint.x = sqrt(vPoint.x) * sin(settings.MaxZenith);
		vPoint.y *= 6.28318530718f;

		vPoint = float2{ vPoint.x * cos(vPoint.y), vPoint.x * sin(vPoint.y) };
	}

	occlusionDirection = -float3{ vPoint.x, vPoint.y, sqrt(1 - vPoint.LengthSquared()) };
	occlusionDirection.Normalize();
}

Skylighting::SkyMapSample Skylighting::BeginSkyMap(bool a_zenithReady)
{
	zenithFrame = zenithDue && a_zenithReady;
	// Straight down for the zenith capture, else the frame's sky direction, whichever point sets up the map.
	return { zenithFrame ? float3{ 0.0f, 0.0f, -1.0f } : occlusionDirection, zenithFrame ? ZENITH_OCCLUSION_EXTENT : occlusionDistance };
}

void Skylighting::KeepSkyProjection(const REX::W32::XMFLOAT4X4& a_projection)
{
	if (zenithFrame) {
		ZenithTransform = a_projection;
		zenithEyePending = true;
		return;
	}
	// Every probe needs this same basis, so it is evaluated once per capture.
	const auto basis = SphericalHarmonics::Scale(SphericalHarmonics::Evaluate(-occlusionDirection), 4.0f * std::numbers::pi_v<float>);  // 4 pi from Monte Carlo
	OcclusionSHBasis4Pi = float4{ basis.c0, basis.c1[0], basis.c1[1], basis.c1[2] };
	OcclusionTransform = a_projection;
}

void Skylighting::PlaceSkyOcclusionMap()
{
	ZoneScopedN("Skylighting - Setup Projection");
	// The zenith capture goes into the same map, and the graph copies it.
	const auto sample = BeginSkyMap(ORGSkylighting::Get().ZenithReady());
	const auto* block = Snapshot::PrecipitationOcclusion::Current();
	const auto& drawn = Snapshot::FrameCamera::View();
	if (!block || !block->mask.valid || !drawn.valid)
		return;
	// The engine's ComputeProjection reads the camera's previous forward. A sample is placed from its own direction alone.
	const RE::NiPoint3 forward{ sample.direction.x, sample.direction.y, sample.direction.z };
	// Placed at the drawn eye, which the probes' positions are relative to (Util::GetEyePosition), ahead along the drawn camera's
	// forward: late look and the presentation blend move both off the game camera's.
	auto eye = Snapshot::PrecipitationOcclusion::EyeOf(drawn);
	eye.position = Snapshot::FrameCamera::DrawnEye();
	const Snapshot::PrecipitationOcclusion::ProjectionInputs inputs{ forward, sample.cubeSize, forward, eye, block->fixed };
	occlusionCamera = Snapshot::PrecipitationOcclusion::Compute(inputs, zenithFrame ? nullptr : &QuarterFrustum);
	globals::features::drawcallLimitFix.OcclusionView(DrawcallLimitFix::kSkyOcclusion);
	const auto projection = Snapshot::PrecipitationOcclusion::Projection(occlusionCamera, inputs.eye.position);
	REX::W32::XMFLOAT4X4 transform;
	static_assert(sizeof(transform) == sizeof(projection));
	std::memcpy(&transform, projection.data(), sizeof(transform));
	KeepSkyProjection(transform);
}

void Skylighting::RenderOcclusionAtShadowMaps()
{
	auto& dclf = globals::features::drawcallLimitFix;
	if (!loaded || Util::IsInterior())
		return;
	const auto* block = Snapshot::PrecipitationOcclusion::Current();
	if (!block || !block->precipitation)
		return;
	ZoneScoped;

	BeginOcclusionFrame();
	// The maps DCLF draws in this frame's shadow epoch. The capture placed the mask's camera, so only DCLF's view of it is left.
	const bool precipitationMask = block->object && dclf.OcclusionReady(DrawcallLimitFix::kPrecipitationOcclusion);
	const bool skyMap = dclf.OcclusionReady(DrawcallLimitFix::kSkyOcclusion);
	if (precipitationMask)
		dclf.OcclusionView(DrawcallLimitFix::kPrecipitationOcclusion);
	if (skyMap)
		PlaceSkyOcclusionMap();
}

void Skylighting::RenderOcclusion()
{
	ZoneScopedS(8);
	auto& dclf = globals::features::drawcallLimitFix;

	// Drawcall Limit Fix drew the maps in its shadow epoch (RenderOcclusionAtShadowMaps). One it did not draw holds no occluders, and
	// the sky map's projection still goes with the frame's sample.
	const auto* block = Snapshot::PrecipitationOcclusion::Current();
	if (!block || !block->precipitation || Util::IsInterior())
		return;
	BeginOcclusionFrame();
	if (block->object)
		(void)dclf.OcclusionDrawn(DrawcallLimitFix::kPrecipitationOcclusion);
	if (!dclf.OcclusionDrawn(DrawcallLimitFix::kSkyOcclusion))
		PlaceSkyOcclusionMap();
}

void Skylighting::CaptureShadowCascadeSRV(ID3D11ShaderResourceView* a_shadowMap)
{
	ID3D11ShaderResourceView* srv = a_shadowMap;
	if (srv)
		srv->AddRef();
	if (shadowCascadeSRV)
		shadowCascadeSRV->Release();
	shadowCascadeSRV = srv;
}

void Skylighting::Main_Precipitation_RenderOcclusion::thunk()
{
	NativeHooks::Fired<Main_Precipitation_RenderOcclusion>();
	globals::features::skylighting.RenderOcclusion();
}

RE::BSEventNotifyControl Skylighting::MenuOpenCloseEventHandler::ProcessEvent(const RE::MenuOpenCloseEvent* a_event, RE::BSTEventSource<RE::MenuOpenCloseEvent>*)
{
	// When entering a new cell through a loadscreen, update every frame until completion
	if (a_event->menuName == RE::LoadingMenu::MENU_NAME) {
		if (!a_event->opening)
			globals::features::skylighting.queuedResetSkylighting.store(true);
	}

	return RE::BSEventNotifyControl::kContinue;
}
#undef I18N_KEY_PREFIX
