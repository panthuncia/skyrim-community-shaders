#include "LightLimitFix.h"
#include "Snapshot/CoreFrame.h"
#include "Snapshot/EngineReads.h"
#include "Snapshot/FrameCamera.h"
#include "Snapshot/PresentationTrack.h"
#include "StallProbe.h"
#include "Snapshot/Publication.h"
#include "RenderGraph/Native/RenderScene.h"
#include "Features/DrawcallLimitFix/Features/Shadows/Native/LightSet.h"

#include "CSEditor/EditorWindow.h"
#include "Effects11.h"
#include "LightLimitFix/Common.h"
#include "LightLimitFix/LightAttach.h"
#include "LightLimitFix/LightLimitFixInternal.h"
#include "LightLimitFix/ORGLightCulling.h"
#include "LightLimitFix/ORGLocalShadows.h"
#include "LinearLighting.h"
#include "PhysicalSky.h"
#include "ScreenSpaceShadows.h"
#include "Utils/ColorSpace.h"
#include <bitset>

#include "I18n/I18n.h"
#include "Menu.h"
#include "Menu/ThemeManager.h"
#include "EnginePorts/Tripwire/Tripwire.h"
#include "Shadercache.h"
#include "Simulation/Step.h"
#include "State.h"
#include "Utils/DebugSection.h"
#include "Utils/Logging.h"

#include <bit>
#include <numbers>

#include "DrawcallLimitFix/Integrations/LightLimitFix/LocalShadowViews.h"
#include "SceneRenderer/Gpu/ScenePublish.h"
#include "Simulation/Lane/Lane.h"
#include "Simulation/Publication.h"
#include "Snapshot/ShadowCameras.h"
#include "Utils/Switches.h"

#define I18N_KEY_PREFIX "feature.light_limit_fix."

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	LightLimitFix::Settings,
	EnableParticleLights,
	EnableParticleLightsCulling,
	EnableLightsVisualisation,
	LightsVisualisationMode,
	EnableLocalShadows,
	LocalShadowSlots,
	LocalShadowResolution,
	LocalShadowSamples,
	LocalShadowFilterScale,
	SkipRedundantLightAttach)

static constexpr uint CLUSTER_MAX_LIGHTS = 128;

/** @brief Returns the index of the largest option not above a_value, or 0 when every option is above it. Options must be ascending. */
template <size_t N>
static int FindOptionIndex(const std::array<uint32_t, N>& a_options, uint32_t a_value)
{
	int index = 0;
	for (int i = 1; i < static_cast<int>(N); i++) {
		if (a_value >= a_options[i])
			index = i;
	}
	return index;
}

LightLimitFix::LightLimitFix()
{
	settings.EnableLocalShadows.Bind(CS::SettingRegistry::Declare("LightLimitFix.EnableLocalShadows"));
	settings.LocalShadowSlots.Bind(CS::SettingRegistry::Declare("LightLimitFix.LocalShadowSlots"));
	settings.LocalShadowResolution.Bind(CS::SettingRegistry::Declare("LightLimitFix.LocalShadowResolution"));
}

uint32_t LightLimitFix::LocalShadowSlotsFor(uint32_t a_setting)
{
	return std::clamp(a_setting, MIN_LOCAL_SHADOW_SLOTS, MAX_LOCAL_SHADOW_SLOTS);
}

uint32_t LightLimitFix::LocalShadowResolutionFor(uint32_t a_setting, uint32_t a_engineResolution)
{
	const uint32_t engineResolution = std::max(a_engineResolution, 1u);
	const uint32_t requested = a_setting == 0 ? engineResolution : std::max(a_setting, LOCAL_SHADOW_MIN_RESOLUTION);
	const uint32_t resolution = std::min(requested, engineResolution);
	// LocalShadowCopyCS tree-reduces, so the downsample ratio must be a power of two.
	if (engineResolution % resolution != 0 || !std::has_single_bit(engineResolution / resolution))
		return engineResolution;
	return resolution;
}

void LightLimitFix::DrawLocalShadowSettings()
{
	ImGui::SeparatorText(T(TKEY("local_shadows"), "Local Light Shadows"));

	Util::Checkbox(T(TKEY("enable_local_shadows"), "(Experimental) Enable Local Light Shadows"), settings.EnableLocalShadows);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("enable_local_shadows_tooltip"),
							  "Keeps a cache of the shadow maps the game renders for shadow-casting lights and rotates which lights the game renders each frame.\n"
							  "More than four lights can cast shadows at once at the same rendering cost as vanilla. Lights with characters inside their radius are refreshed every frame, nearest to the camera first."));
	}

	ImGui::TextDisabled("%s", T(TKEY("local_shadows_follow_dclf"), "Drawcall Limit Fix draws the shadow maps. The cache rotates which lights it draws each frame and keeps the maps of the lights it drew."));

	if (settings.EnableLocalShadows && !localShadowsAtStartup)
		ImGui::TextColored(globals::menu->GetTheme().StatusPalette.RestartNeeded, "%s", T(TKEY("local_shadows_restart_to_enable"), "Requires restart to enable Local Light Shadows."));

	if (settings.EnableLocalShadows) {
		const uint64_t slotsMegabytes = (settings.LocalShadowSlots.Get() * GetLocalShadowSlotBytes(localShadowCacheResolution, localShadowCacheFormat)) >> 20;
		const std::string slotsFormat = localShadowCacheResolution ? std::vformat(T(TKEY("local_shadow_slots_format"), "%d ({} MB)"), std::make_format_args(slotsMegabytes)) : "%d";
		Util::SliderInt(T(TKEY("local_shadow_slots"), "Shadow Cache Slots"), settings.LocalShadowSlots, static_cast<int>(MIN_LOCAL_SHADOW_SLOTS), static_cast<int>(MAX_LOCAL_SHADOW_SLOTS), slotsFormat.c_str(), ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("local_shadow_slots_tooltip"), "Maximum number of lights that can hold a cached shadow map at the same time. Each slot costs video memory at the cache resolution."));
		}

		const char* resolutionOptions[] = { T(TKEY("local_shadow_resolution_match_game"), "Match Game"), "512", "1024", "2048" };
		int resolutionIndex = settings.LocalShadowResolution.Get() == 0 ? 0 : 1 + FindOptionIndex(LOCAL_SHADOW_RESOLUTION_OPTIONS, settings.LocalShadowResolution.Get());
		if (ImGui::Combo(T(TKEY("local_shadow_resolution"), "Shadow Cache Resolution"), &resolutionIndex, resolutionOptions, static_cast<int>(std::size(resolutionOptions))))
			settings.LocalShadowResolution = resolutionIndex == 0 ? 0u : LOCAL_SHADOW_RESOLUTION_OPTIONS[resolutionIndex - 1];
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("local_shadow_resolution_tooltip"), "Resolution of each cached shadow map. Match Game uses the shadow map resolution from the game INI, the same detail as the game's own shadow-casting lights. Lower values save video memory but soften shadows."));
		}

		static const char* sampleOptions[] = { "1", "4", "8" };
		int sampleIndex = FindOptionIndex(LOCAL_SHADOW_SAMPLE_OPTIONS, settings.LocalShadowSamples);
		if (ImGui::Combo(T(TKEY("local_shadow_samples"), "Shadow Filter Samples"), &sampleIndex, sampleOptions, static_cast<int>(std::size(sampleOptions))))
			settings.LocalShadowSamples = LOCAL_SHADOW_SAMPLE_OPTIONS[sampleIndex];
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("local_shadow_samples_tooltip"), "Filter taps per shadow lookup. More taps give softer edges at a higher cost per shadowed light."));
		}

		ImGui::SliderFloat(T(TKEY("local_shadow_filter_scale"), "Shadow Filter Scale"), &settings.LocalShadowFilterScale, LOCAL_SHADOW_FILTER_SCALE_MIN, LOCAL_SHADOW_FILTER_SCALE_MAX, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("local_shadow_filter_scale_tooltip"), "Scales the softening radius set by fPoissonRadiusScale in the game INI. 1.0 matches the game's own shadow-casting lights."));
		}
	}

	ImGui::Spacing();
}

void LightLimitFix::DrawLightAttachSettings()
{
	Util::DisableGuard disableUnsupported(!LightAttach::IsSupported());
	ImGui::Checkbox(T(TKEY("skip_redundant_light_attach"), "Skip Redundant Light Updates"), &settings.SkipRedundantLightAttach);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s",
			T(TKEY("skip_redundant_light_attach_tooltip"),
				"The game re-checks every dynamic light's nearby geometry each frame, which costs milliseconds in scenes with hundreds of lights. "
				"With this on, a light that has not moved or changed is only re-checked every 60 frames."));
	}
}

void LightLimitFix::DrawSettings()
{
	ImGui::Checkbox(T(TKEY("enable_particle_lights"), "Enable Particle Lights"), &settings.EnableParticleLights);

	ImGui::Spacing();

	DrawLightAttachSettings();

	ImGui::Spacing();

	DrawLocalShadowSettings();
}

void LightLimitFix::DrawDebugSection()
{
	Util::DebugSection section;
	if (!section)
		return;

	ImGui::Text("%s", std::vformat(T(TKEY("clustered_light_count"), "Clustered Light Count : {}"), std::make_format_args(lightCount)).c_str());
	ImGui::Text("%s", std::vformat(T(TKEY("particle_light_count"), "Particle Lights : {}"), std::make_format_args(particleLightCount)).c_str());
	if (IsLocalShadowsEnabled()) {
		ImGui::Text("%s", std::vformat(T(TKEY("shadow_casters_stats"), "Shadow Casters : {} tracked, {} cached, {} rendered this frame"),
							  std::make_format_args(localShadowStatTracked, localShadowStatCached, localShadowStatRendered))
							  .c_str());
	}
	if (localShadowsAtStartup) {
		const uint64_t cacheMegabytes = (localShadowCacheSlots * GetLocalShadowSlotBytes(localShadowCacheResolution, localShadowCacheFormat)) >> 20;
		ImGui::Text("%s", std::vformat(T(TKEY("shadow_cache_stats"), "Shadow Cache : {} x {}x{}, {} MB"),
							  std::make_format_args(localShadowCacheSlots, localShadowCacheResolution, localShadowCacheResolution, cacheMegabytes))
							  .c_str());
	}

	ImGui::Spacing();

	ImGui::Checkbox(T(TKEY("enable_lights_vis"), "Enable Lights Visualisation"), &settings.EnableLightsVisualisation);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("enable_lights_vis_tooltip"), "Enables visualization of the light limit\n"));
	}

	{
		const char* comboOptions[] = {
			T(TKEY("lights_vis_mode_light_limit"), "Light Limit"),
			T(TKEY("lights_vis_mode_strict_lights"), "Strict Lights Count"),
			T(TKEY("lights_vis_mode_clustered_lights"), "Clustered Lights Count"),
			T(TKEY("lights_vis_mode_shadow_mask"), "Shadow Mask")
		};
		ImGui::Combo(T(TKEY("lights_vis_mode"), "Lights Visualisation Mode"), (int*)&settings.LightsVisualisationMode, comboOptions, 4);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("lights_vis_mode_tooltip"),
								  " - Visualise the light limit. Red when the \"strict\" light limit is reached (portal-strict lights).\n"
								  " - Visualise the number of strict lights.\n"
								  " - Visualise the number of clustered lights.\n"
								  " - Visualize the Shadow Mask.\n"));
		}
	}
}

void LightLimitFix::Reset()
{
	// The visualisation adds its own define next to the user's Shader Defines, so the user's setting is never changed.
	// Done here rather than in the menu so the define also follows presets, loaded settings and test steps.
	if (lightsVisualisationDefine == static_cast<bool>(settings.EnableLightsVisualisation))
		return;
	lightsVisualisationDefine = settings.EnableLightsVisualisation;
	globals::state->SetFeatureDefine("LLFDEBUG", lightsVisualisationDefine);
	globals::shaderCache->Clear(RE::BSShader::Type::Lighting);
}

void LightLimitFix::DrawOverlay()
{
	if (!settings.EnableLightsVisualisation)
		return;
	const float pos = ThemeManager::Constants::OVERLAY_WINDOW_POSITION * Util::GetUIScale();
	ImGui::SetNextWindowPos(ImVec2(pos, pos), ImGuiCond_Always);
	ImGui::Begin("##LLFDebug", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
	Util::Text::Error("%s", T(TKEY("debug_feature_enabled"), "DEBUG FEATURE - LIGHT LIMIT VISUALISATION ENABLED"));
	ImGui::End();
}

LightLimitFix::PerFrame LightLimitFix::GetCommonBufferData()
{
	PerFrame perFrame{};
	perFrame.EnableLightsVisualisation = settings.EnableLightsVisualisation;
	perFrame.LightsVisualisationMode = settings.LightsVisualisationMode;
	// The readers take the adopted revision's grid, as the culling does. The frame packs this block before Prepass
	// refreshes clusterSize, so on a revision's first frame the member still holds the old grid. Its readers would then index a new
	// grid version by the old layout, and read entries the culling never wrote.
	std::array<uint32_t, 3> grid{ clusterSize[0], clusterSize[1], clusterSize[2] };
	(void)ORGLightCulling::Get().AdoptedClusterGrid(grid);
	std::copy(grid.begin(), grid.end(), perFrame.ClusterSize);
	if (!IsLocalShadowCacheActive())
		return perFrame;
	perFrame.EnableLocalShadows = true;

	auto sanitize = [](float a_value, float a_min, float a_max) {
		return std::isfinite(a_value) ? std::clamp(a_value, a_min, a_max) : a_min;
	};

	const float texelSize = 1.0f / static_cast<float>(std::max(localShadowCacheResolution, 1u));
	if (!poissonRadiusScaleLookedUp)
		if (auto* iniSettings = CS_ENGINE_READ(Ini, RecordTime, globals::game::iniSettingCollection)) {
			poissonRadiusScaleLookedUp = true;
			poissonRadiusScaleSetting = iniSettings->GetSetting("fPoissonRadiusScale:Display");
			if (!poissonRadiusScaleSetting)
				if (auto* iniPrefSettings = CS_ENGINE_READ(Ini, RecordTime, globals::game::iniPrefSettingCollection))
					poissonRadiusScaleSetting = iniPrefSettings->GetSetting("fPoissonRadiusScale:Display");
		}
	const float poissonRadiusScale = poissonRadiusScaleSetting ? sanitize(poissonRadiusScaleSetting->data.f, 0.0f, LOCAL_SHADOW_MAX_POISSON_RADIUS) : LOCAL_SHADOW_DEFAULT_POISSON_RADIUS;
	const float filterRadius = localShadowEngineResolution ? poissonRadiusScale / static_cast<float>(localShadowEngineResolution) : poissonRadiusScale * texelSize;

	perFrame.LocalShadowSamples = LOCAL_SHADOW_SAMPLE_OPTIONS[FindOptionIndex(LOCAL_SHADOW_SAMPLE_OPTIONS, settings.LocalShadowSamples)];
	perFrame.LocalShadowFilterRadius = filterRadius * sanitize(settings.LocalShadowFilterScale, LOCAL_SHADOW_FILTER_SCALE_MIN, LOCAL_SHADOW_FILTER_SCALE_MAX);
	perFrame.LocalShadowTexelSize = texelSize;
	return perFrame;
}

void LightLimitFix::SetupResources()
{
	const auto* graphicsState = CS_ENGINE_READ(GraphicsState, Other, globals::game::graphicsState);
	float2 screenSize{ (float)graphicsState->screenWidth, (float)graphicsState->screenHeight };
	clusterSize[0] = ((uint)screenSize.x + 63) / 64;
	clusterSize[1] = ((uint)screenSize.y + 63) / 64;
	clusterSize[2] = 32;

	// The buffers hold the display size's grid. Under an upscaler the render size culls a smaller grid in them.
	ORGLightCulling::Get().Setup({ clusterSize[0], clusterSize[1], clusterSize[2] }, MAX_LIGHTS, sizeof(LightData), CLUSTER_MAX_LIGHTS);

	// The local shadow cache is declared once and follows its settings through the frame revisions.
	if (localShadowsAtStartup)
		ORGLocalShadows::Get().Setup(static_cast<uint32_t>(sizeof(LocalShadowData)), MAX_LOCAL_SHADOW_SLOTS);
}

void LightLimitFix::SaveSettings(json& o_json)
{
	o_json = settings;
}

void LightLimitFix::LoadSettings(json& o_json)
{
	settings = o_json;
}

void LightLimitFix::RestoreDefaultSettings()
{
	settings = {};
}

RE::NiNode* GetParentRoomNode(RE::NiAVObject* object)
{
	if (object == nullptr) {
		return nullptr;
	}

	static const auto* roomRtti = REL::Relocation<const RE::NiRTTI*>{ RE::NiRTTI_BSMultiBoundRoom }.get();
	static const auto* portalRtti = REL::Relocation<const RE::NiRTTI*>{ RE::NiRTTI_BSPortalSharedNode }.get();

	const auto* rtti = object->GetRTTI();
	if (rtti == roomRtti || rtti == portalRtti) {
		return static_cast<RE::NiNode*>(object);
	}

	return GetParentRoomNode(object->parent);
}

int LightLimitFix::GetRoomIndex(RE::NiAVObject* a_object) const
{
	return GetRoomIndexForRoom(GetRoomNode(a_object));
}

RE::NiNode* LightLimitFix::GetRoomNode(RE::NiAVObject* a_object) const
{
	return GetParentRoomNode(a_object);
}

int LightLimitFix::GetRoomIndexForRoom(const RE::NiNode* a_room) const
{
	if (a_room && !roomNodes.empty())
		if (auto it = roomNodes.find(const_cast<RE::NiNode*>(a_room)); it != roomNodes.cend())
			return it->second;
	return -1;
}

void LightLimitFix::SetLightPosition(LightLimitFix::LightData& a_light, RE::NiPoint3 a_initialPosition)
{
	const auto worldPos = a_initialPosition - eyePositionCached;
	a_light.positionWS.data.x = worldPos.x;
	a_light.positionWS.data.y = worldPos.y;
	a_light.positionWS.data.z = worldPos.z;
}

void LightLimitFix::Prepass()
{
	ZoneScoped;
	UpdateLights();
}

bool LightLimitFix::IsValidLight(RE::BSLight* a_light)
{
	return a_light && !a_light->light->GetFlags().any(RE::NiAVObject::Flag::kHidden);
}

bool LightLimitFix::IsGlobalLight(RE::BSLight* a_light)
{
	return !(a_light->portalStrict || !a_light->portalGraph);
}

void LightLimitFix::PostPostLoad()
{
	particleLightConfigs.Load();
	LightAttach::Install();
	localShadowsAtStartup = settings.EnableLocalShadows;

	stl::detour_thunk<CreatePointLight>(REL::RelocationID(17208, 17610));
	stl::detour_thunk<BSLight_GetLuminance>(REL::RelocationID(101303, 108292));
}

RE::NiPointLight* LightLimitFix::CreatePointLight::thunk(RE::TESObjectLIGH* ligh, RE::TESObjectREFR* refr, RE::NiAVObject* root, bool forceDynamic, bool useLightRadius, bool affectRequesterOnly)
{
	const auto niLight = func(ligh, refr, root, forceDynamic, useLightRadius, affectRequesterOnly);

	if (ligh && root && niLight)
		SetExtLightData(niLight, ligh);
	// GenDynamic writes the light's fade and attenuation after it queued the light, and the extension data above: the scene family's
	// record of it is read again here, on the creating thread.
	if (niLight)
		SceneRenderer::ScenePublish::NoteLightWritten(niLight);

	return niLight;
}

void LightLimitFix::SetExtLightData(RE::NiLight* niLight, const RE::TESObjectLIGH* ligh)
{
	const auto runtimeData = LLFCommon::RuntimeLightDataExt::Get(niLight);
	runtimeData->flags.set(LightFlags::Initialised);
	if (ligh->data.flags.any(static_cast<RE::TES_LIGHT_FLAGS>(LLFCommon::TES_LIGHT_FLAGS_EXT::kInverseSquare)))
		runtimeData->flags.set(LightFlags::InverseSquare);
	if (ligh->data.flags.any(static_cast<RE::TES_LIGHT_FLAGS>(LLFCommon::TES_LIGHT_FLAGS_EXT::kLinear)))
		runtimeData->flags.set(LightFlags::Linear);
	runtimeData->cutoffOverride = std::clamp(ligh->data.fallofExponent, 0.01f, 1.f);
	runtimeData->lighFormId = ligh->formID;
	const float size = ligh->data.fov >= 50.0f ? std::numbers::sqrt2_v<float> : ligh->data.fov;
	runtimeData->size = std::clamp(size, 0.01f, 50.0f);
}

LightLimitFix::LightData LightLimitFix::ProcessLight(RE::BSLight* bsLight, RE::NiLight* niLight, const PublishedLightValues* a_published) const
{
	const auto runtimeData = LLFCommon::RuntimeLightDataExt::Get(niLight);

	if (runtimeData->flags.none(LightFlags::Initialised)) {
		const auto userData = niLight->GetUserData();
		logger::debug("[LLF] FormID: 0x{:08X} | Light*: {:p} | Name: {} - light uninitialised", userData ? userData->formID : 0, static_cast<void*>(niLight), niLight->name.c_str());
		runtimeData->flags.set(LightFlags::Initialised);
	}

	const auto& editorRef = EditorWindow::GetSingleton()->lightEditor;
	editorRef.ApplyOverrides(niLight, runtimeData);

	LightData light{};
	light.lightFlags = runtimeData->flags;
	const auto workingColor = globals::features::linearLighting.LightColorToWorking(niLight, false, a_published ? &a_published->diffuse : nullptr);
	light.color = float3{ workingColor.red, workingColor.green, workingColor.blue };
	light.radius = a_published ? a_published->radius : runtimeData->radius;
	light.fade = a_published ? a_published->fade : runtimeData->fade;

	const bool isInvSq = light.lightFlags.any(LightFlags::InverseSquare);
	if (bsLight->pointLight && ((isInvSq && editorRef.disableInvSqLights) || (!isInvSq && editorRef.disableRegularLights)))
		light.lightFlags.set(LightFlags::Disabled);

	if (bsLight->pointLight && isInvSq) {
		light.fade *= 4;
		light.radius = CalculateRadius(light.fade, bsLight->IsShadowLight(), runtimeData->cutoffOverride, runtimeData->size);
		runtimeData->radius = light.radius;
		light.fadeZone = 1.f / (light.radius * std::clamp(FadeZoneBase / light.radius, 0.f, 1.f));
		light.sizeBias = ScaledUnitsSq * runtimeData->size * runtimeData->size * 0.5f;
	}
	light.invRadius = 1.f / light.radius;
	return light;
}

float LightLimitFix::CalculateRadius(const float intensity, const bool shadowCaster, const float cutoffOverride, const float size)
{
	float cutoff = shadowCaster ? DefaultShadowCasterCutoff : DefaultCutoff;
	cutoff = cutoffOverride == 1.f ? cutoff : cutoffOverride;
	const float radius = std::sqrt(ScaledUnitsSq * ((2 * intensity - cutoff * size * size) / (2 * cutoff)));
	return radius > 0.f ? radius : 1.f;
}

inline float LightLimitFix::SmoothStep(const float edge0, const float edge1, const float x)
{
	const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
	return t * t * (3.0f - 2.0f * t);
}

float LightLimitFix::GetAttenuation(const float distance, const float radius, const float size)
{
	const float attenuation = ScaledUnitsSq / (distance * distance + ScaledUnitsSq * size * size / 2);
	const float fadeZone = std::clamp(FadeZoneBase / radius, 0.0f, 1.0f);
	const float fade = SmoothStep(0, radius * fadeZone, radius - distance);
	return attenuation * fade;
}

float LightLimitFix::BSLight_GetLuminance::thunk(RE::BSLight* bsLight, RE::NiPoint3* targetPosition, RE::NiLight* refLight)
{
	auto* niLight = bsLight->light.get();
	if (!niLight)
		return func(bsLight, targetPosition, refLight);

	const auto runtimeData = LLFCommon::RuntimeLightDataExt::Get(niLight);

	if (refLight == niLight || runtimeData->flags.any(LightFlags::Disabled))
		return 0.0f;

	if (!bsLight->pointLight || runtimeData->flags.none(LightFlags::InverseSquare))
		return func(bsLight, targetPosition, refLight);

	const float dist = niLight->world.translate.GetDistance(*targetPosition);
	const float attenuation = GetAttenuation(dist, runtimeData->radius, runtimeData->size);
	const float luminance = (runtimeData->diffuse.red + runtimeData->diffuse.green + runtimeData->diffuse.blue) * runtimeData->fade * 4 * attenuation * (1.0f / 3.0f);
	bsLight->luminance = luminance;

	return luminance;
}

void LightLimitFix::DataLoaded()
{
	auto iMagicLightMaxCount = CS_ENGINE_READ(Ini, Other, globals::game::gameSettingCollection)->GetSetting("iMagicLightMaxCount");
	iMagicLightMaxCount->data.i = MAXINT32;
	logger::info("[LLF] Unlocked magic light limit");
}

void LightLimitFix::ReadLights(RE::ShadowSceneNode* a_node, std::vector<CapturedLight>& a_out)
{
	a_out.clear();
	if (!a_node)
		return;
	const auto& shadows = globals::features::screenSpaceShadows;
	const bool contactShadows = shadows.loaded && shadows.localContact.LocalContactEnable;
	// A held torch's light hangs under the player's third- or first-person 3D. Only the local contact shadows ask.
	const RE::NiAVObject* playerRoots[2]{};
	if (auto* player = CS_ENGINE_READ(Player, RecordTime, RE::PlayerCharacter::GetSingleton())) {
		playerRoots[0] = player->Get3D(false);
		playerRoots[1] = player->Get3D(true);
	}
	auto add = [&](const RE::NiPointer<RE::BSLight>& e) {
		auto* bsLight = e.get();
		auto* niLight = bsLight ? bsLight->light.get() : nullptr;
		if (!niLight)
			return;
		// A light the simulation's step writes takes its values from the scene family's record at the last seal. The main thread's lights
		// (the player's, projectiles') are read here on it.
		SceneRenderer::ScenePublish::LightRecord record{};
		const bool published = SceneRenderer::ScenePublish::ReadLight(*bsLight, record);
		if (published ? record.hidden : !IsValidLight(bsLight))
			return;
		auto& light = a_out.emplace_back();
		light.light = bsLight;
		if (published) {
			const PublishedLightValues values{ { record.diffuse[0], record.diffuse[1], record.diffuse[2] }, record.radius, record.fade };
			light.data = ProcessLight(bsLight, niLight, &values);
			light.position = { record.position[0], record.position[1], record.position[2] };
			// The LOD dimmer is the main thread's (BSLight::CullAndFade, once a drawn frame), read here on it.
			light.lodDimmer = bsLight->lodDimmer;
			// An inverse-square light's radius is the one ProcessLight computes and stores in the NiLight; the record holds the engine's.
			light.lightRadius = light.data.lightFlags.any(LightFlags::InverseSquare) && bsLight->pointLight ? light.data.radius : record.radius;
			light.clock = static_cast<std::uint8_t>(Simulation::Publication::Clock::Lane);
		} else {
			light.data = ProcessLight(bsLight, niLight);
			light.position = niLight->world.translate;
			light.lodDimmer = bsLight->lodDimmer;
			light.lightRadius = niLight->GetLightRuntimeData().radius.x;
			light.clock = static_cast<std::uint8_t>(Simulation::Publication::Clock::Main);
		}
		// The presentation measurement: a light the player or the watched NPC carries (its first reference up the tree).
		if (StallProbe::On())
			for (const RE::NiAVObject* at = niLight; at; at = at->parent)
				if (const auto* reference = at->GetUserData()) {
					const auto formID = reference->GetFormID();
					light.probe = static_cast<std::uint8_t>(formID == 0x14 ? 1 : formID && formID == StallProbe::WatchedNpc() ? 2 : 0);
					break;
				}
		light.lodFade = bsLight->lodFade;
		light.affectWater = bsLight->affectWater;
		if (contactShadows) {
			// A light the player carries would shadow everything it lights with the player's body. The player's lights are the main
			// thread's, never the simulation step's.
			bool playerAttached = false;
			if (!published)
				for (const RE::NiAVObject* parent = niLight->parent; parent && !playerAttached; parent = parent->parent)
					playerAttached = parent == playerRoots[0] || parent == playerRoots[1];
			if (!playerAttached)
				ReadContactLight(light, *bsLight, *niLight, published ? record.fade : LLFCommon::RuntimeLightDataExt::Get(niLight)->fade);
		}
		light.global = IsGlobalLight(bsLight);
		if (!light.global) {
			for (const auto& roomPtr : bsLight->rooms)
				if (roomPtr)
					light.rooms.push_back(roomPtr);
			for (const auto& portalPtr : bsLight->portals)
				if (auto* node = portalPtr->portalSharedNode.get())
					light.rooms.push_back(node);
		}
		if (bsLight->IsShadowLight()) {
			auto* shadowLight = static_cast<RE::BSShadowLight*>(bsLight);
			light.shadowLight = true;
			light.frustum = shadowLight->GetIsFrustumLight();
			light.maskIndex = GetShadowMaskIndex(shadowLight);
			light.shadowMapRendered = IsShadowMapRendered(a_node, shadowLight);
		}
	};
	for (auto& e : a_node->GetRuntimeData().activeLights)
		add(e);
	for (auto& e : a_node->GetRuntimeData().activeShadowLights)
		add(e);
	eastl::erase_if(contactLightFades, [](auto& entry) { return !std::exchange(entry.second.seen, false); });
}

void LightLimitFix::ReadContactLight(CapturedLight& a_out, RE::BSLight& a_light, RE::NiLight& a_niLight, float a_fade)
{
	if (a_out.data.lightFlags.any(LightFlags::Disabled))
		return;
	// Intensity and radius decide which light a ray is traced to, so their flicker would shuffle the rays.
	const float restScale = GetFlickerRestScale(&a_niLight, a_fade);
	float radius = a_out.data.radius;
	if (a_light.pointLight && a_out.data.lightFlags.any(LightFlags::InverseSquare)) {
		const auto* runtimeData = LLFCommon::RuntimeLightDataExt::Get(&a_niLight);
		radius = CalculateRadius(4.0f * a_fade * restScale, a_light.IsShadowLight(), runtimeData->cutoffOverride, runtimeData->size);
	}
	if (!(radius < CONTACT_MAX_LIGHT_RADIUS))
		return;
	a_out.contactRadius = radius;
	a_out.contactRestScale = restScale;
	// At a shallow angle the jitter of a flickering light would sweep its shadows across the surface.
	a_out.contactPinned = GetShadowRestPosition(a_niLight, a_out.contactRest);
}

float LightLimitFix::GetFlickerRestScale(const RE::NiLight* a_niLight, float a_fade)
{
	static constexpr float kSeconds = 2.0f;  // Well above the period of a candle's flicker
	auto [it, isNew] = contactLightFades.try_emplace(a_niLight, AverageFade{ a_fade, true });
	auto& average = it->second;
	average.seen = true;
	// Far from the average the light was switched or replaced, not flickering.
	if (isNew || !(a_fade > 0.5f * average.fade && a_fade < 2.0f * average.fade))
		average.fade = a_fade;
	else
		average.fade += (a_fade - average.fade) * std::clamp(CS_ENGINE_READ(Timer, RecordTime, Simulation::FrameSeconds()) / kSeconds, 0.0f, 1.0f);
	return a_fade > 0.0f ? average.fade / a_fade : 1.0f;
}

std::shared_ptr<const LightLimitFixLights> LightLimitFix::CaptureLights(const Snapshot::FrameSnapshot& a_snapshot)
{
	const Snapshot::EngineReads::CaptureScope scope;
	auto captured = std::make_shared<LightLimitFixLights>();
	// A light's scene record is the newest step's (ScenePublish::ReadLight), the step this snapshot took.
	captured->id = a_snapshot.id;
	captured->times[static_cast<std::size_t>(Simulation::Publication::Clock::Main)] = Snapshot::PresentationClock::MainTime(a_snapshot);
	if (a_snapshot.sim)
		captured->times[static_cast<std::size_t>(Simulation::Publication::Clock::Lane)] = Snapshot::PresentationClock::LaneTime(*a_snapshot.sim);
	if (auto* smState = CS_ENGINE_READ(ShaderManagerState, CapturePoint, globals::game::smState)) {
		ReadLights(smState->shadowSceneNode[0], captured->lights);
		if (localShadowsAtStartup) {
			captured->casterInputs = true;
			ReadCasterInputs(smState->shadowSceneNode[0], captured->actors, captured->shadowLights);
		}
	}
	return captured;
}

void LightLimitFix::ReadCasterInputs(RE::ShadowSceneNode* a_node, std::vector<CapturedActor>& a_actors, std::vector<CapturedShadowLight>& a_lights)
{
	a_actors.clear();
	a_lights.clear();
	auto addActor = [&](RE::Actor* a_actor) {
		if (a_actor && a_actor->Get3D())
			a_actors.push_back({ a_actor->GetPosition(), a_actor->GetFormID(), a_actor->IsDead(), a_actor->IsPlayerRef() });
	};
	addActor(CS_ENGINE_READ(Player, CapturePoint, RE::PlayerCharacter::GetSingleton()));
	if (auto processLists = CS_ENGINE_READ(Data, CapturePoint, RE::ProcessLists::GetSingleton())) {
		for (auto& handle : processLists->highActorHandles) {
			if (auto actor = handle.get())
				addActor(actor.get());
		}
	}
	if (!a_node)
		return;
	for (auto& entry : a_node->GetRuntimeData().activeShadowLights) {
		auto* light = entry.get();
		auto* niLight = light ? light->light.get() : nullptr;
		if (!niLight)
			continue;
		RE::NiPoint3 origin = niLight->world.translate;
		// Drawcall Limit Fix's shadow views always draw a flickering light from its rest position.
		const bool pinned = GetShadowRestPosition(*niLight, origin);
		a_lights.push_back({ niLight->world.rotate, origin, niLight->GetLightRuntimeData().radius.x, light, niLight,
			niLight->GetFlags().any(RE::NiAVObject::Flag::kHidden), pinned });
	}
}

float LightLimitFix::GetFlickerAmplitude(RE::NiLight* a_niLight)
{
	const auto* runtimeData = LLFCommon::RuntimeLightDataExt::Get(a_niLight);
	if (runtimeData->flags.none(LightFlags::Initialised) || !runtimeData->lighFormId)
		return 0.0f;
	const auto* ligh = RE::TESForm::LookupByID<RE::TESObjectLIGH>(runtimeData->lighFormId);
	// The game never moves a kFlickerSlow light.
	if (!ligh || !ligh->data.flags.any(RE::TES_LIGHT_FLAGS::kFlicker, RE::TES_LIGHT_FLAGS::kPulse, RE::TES_LIGHT_FLAGS::kPulseSlow))
		return 0.0f;
	const float amplitude = std::abs(ligh->data.flickerMovementAmplitude);
	return std::isfinite(amplitude) ? amplitude : 0.0f;
}

bool LightLimitFix::GetShadowRestPosition(RE::NiLight& a_niLight, RE::NiPoint3& a_position)
{
	if (!a_niLight.parent)
		return false;
	const float amplitude = GetFlickerAmplitude(&a_niLight);
	if (!(amplitude > 0.0f))
		return false;
	const auto& parentWorld = a_niLight.parent->world;
	// A light further from its parent than its flicker reaches was placed there, so the parent is not its rest position.
	const float reach = amplitude * LOCAL_SHADOW_FLICKER_REACH * parentWorld.scale + 1.0f;
	if (parentWorld.translate.GetSquaredDistance(a_niLight.world.translate) > reach * reach)
		return false;
	a_position = parentWorld.translate;
	return true;
}

using LLFDetail::BlendedPosition;
using LLFDetail::LightKey;
using LLFDetail::SyncLightTrack;

void LightLimitFix::UpdateLights()
{
	const auto& prepared = RenderGraph::Engine::Native::Scene::Current();
	if (!prepared.valid || !prepared.pointLights)
		return;
	const bool blendLights = SyncLightTrack(*prepared.pointLights);
	// The shadow lights this render picked from the game half's candidates: their channels are the render's, and a candidate it did not
	// pick has no shadow map.
	const auto* pickedSet = DCLF::Features::Shadows::Native::RenderSet();

	{
		auto eyePosition = Snapshot::FrameCamera::Main().GetCameraPosAdjust();
		eyePositionCached = { eyePosition.x, eyePosition.y, eyePosition.z };
		if (IsLocalShadowsEnabled())
			strictLightData.WorldEyePosition = float4{ eyePosition.x, eyePosition.y, eyePosition.z, 0.0f };
	}

	// Under CS_DCLF_STATS: the plain lights in the drawn view whose engine dimmer is not the drawn eye's.
	static const bool dimmerStats = ::Switches::On("CS_DCLF_STATS");
	DCLF::ShadowCameras::Planes drawnPlanes{};
	if (dimmerStats) {
		const auto& drawn = Snapshot::FrameCamera::View();
		if (drawn.valid) {
			RE::NiTransform world;
			world.rotate = drawn.rotation;
			world.translate = drawn.position;
			world.scale = 1.0f;
			DCLF::ShadowCameras::FrustumPlanes(drawn.frustum, world, drawnPlanes);
		}
	}
	std::uint32_t staleDimmers = 0;

	static eastl::vector<LightData> lightsData;
	lightsData.clear();
	lightsData.reserve(MAX_LIGHTS);
	contactLights.clear();

	// Process point lights

	nextRoomNodes.clear();

	// The rooms each kept light reaches, by its index in lightsData. Their bits are set once every room has its number (below).
	static eastl::vector<std::pair<uint32_t, RE::NiNode*>> lightRooms;
	static eastl::vector<RE::NiNode*> currentLightRooms;
	lightRooms.clear();

	auto addRoom = [&](RE::NiNode* node) {
		if (!node)
			return;
		nextRoomNodes.insert(eastl::make_pair(node, kNoRoomNumber));
		currentLightRooms.push_back(node);
	};

	auto addLight = [&](const CapturedLight& a_captured) {
		currentLightRooms.clear();
		auto light = a_captured.data;
		// Native: at the presentation time, as the body or object it rides on is drawn.
		const RE::NiPoint3 position = blendLights ? BlendedPosition(LightKey(a_captured.light), a_captured.position) : a_captured.position;
		if (a_captured.probe) {
			const bool player = a_captured.probe == 1;
			StallProbe::OnDrawnPoint(player ? StallProbe::WatchedPoint::PlayerLight : StallProbe::WatchedPoint::NpcLight, position);
			StallProbe::OnDrawnPoint(player ? StallProbe::WatchedPoint::PlayerLightNewest : StallProbe::WatchedPoint::NpcLightNewest, a_captured.position);
		}

		light.lightFlags.reset(LightFlags::Shadow, LightFlags::ShadowCaster, LightFlags::LocalShadow, LightFlags::NoWater, LightFlags::ContactShadow);
		if (!a_captured.affectWater)
			light.lightFlags.set(LightFlags::NoWater);
		// A shadow light's lodDimmer is zeroed past the shadow distance, which would drop demoted lights; use the light LOD fade instead.
		if (a_captured.shadowLight && IsLocalShadowCacheActive()) {
			const float radius = a_captured.lightRadius;
			light.fade *= GetLightLODDimmer(position.GetSquaredDistance(eyePositionCached) - radius * radius);
		} else if (!a_captured.shadowLight) {
			// A plain light dims by its distance from the drawn eye. The engine's dimmer (BSLight::CullAndFade, AE 0x141508eb0) is written
			// only for lights in the game camera's frustum, so a light late look turns into view would keep a stale value.
			// CullAndFade's dimmer without its view test: 1, or the LOD fade by the distance from the drawn eye.
			const float radius = a_captured.lightRadius;
			const float dimmer = a_captured.lodFade ? GetLightLODDimmer(position.GetSquaredDistance(eyePositionCached) - radius * radius) : 1.0f;
			if (drawnPlanes.mask && std::abs(dimmer - a_captured.lodDimmer) > 0.05f) {
				const float centre[3] = { position.x, position.y, position.z };
				staleDimmers += DCLF::ShadowCameras::SphereInside(centre, radius, drawnPlanes) ? 1u : 0u;
			}
			light.fade *= dimmer;
		} else {
			light.fade *= a_captured.lodDimmer;
		}

		auto& effects11 = globals::features::effects11;
		if (effects11.enableEffect)
			effects11.OverridePointLightColor(light.color);

		if (!a_captured.global) {
			// The BSMultiBoundRooms and BSPortals the light reaches
			for (auto* room : a_captured.rooms)
				addRoom(room);
			light.lightFlags.set(LightFlags::PortalStrict);
		}

		if (a_captured.shadowLight) {
			auto* shadowLight = static_cast<RE::BSShadowLight*>(a_captured.light);
			light.lightFlags.set(LightFlags::ShadowCaster);
			uint32_t maskIndex = a_captured.maskIndex;
			bool shadowMapRendered = a_captured.shadowMapRendered;
			if (pickedSet) {
				const auto* kept = pickedSet->Find(shadowLight);
				maskIndex = kept ? kept->maskIndex : NO_SHADOW_MASK_INDEX;
				shadowMapRendered = kept && kept->maskIndex < SHADOW_MASK_CHANNEL_COUNT;
			}
			if (!IsLocalShadowCacheActive()) {
				AssignShadowMask(light, maskIndex);
			} else if (const auto* caster = FindCachedLocalShadow(shadowLight)) {
				light.localShadowIndex = static_cast<uint32_t>(caster->slice);
				light.lightFlags.set(LightFlags::LocalShadow);
				// Shadowless spots were dropped, so they fade in whole; other casters fade in their shadow instead.
				if (a_captured.frustum)
					light.fade *= GetLocalShadowFadeIn(*caster, localShadowFrame);
			} else if (shadowMapRendered) {
				// Lights without a cached slice (cache full or not yet copied) fall back to the engine shadow mask.
				AssignShadowMask(light, maskIndex);
			}
			// Shadowless spots would light their whole radius, so drop them; with the cache, other casters render unshadowed.
			if (light.lightFlags.none(LightFlags::LocalShadow, LightFlags::Shadow) && (!IsLocalShadowCacheActive() || a_captured.frustum))
				return;
		}

		SetLightPosition(light, position);

		if ((light.color.x + light.color.y + light.color.z) * light.fade > 1e-4 && light.radius > 1e-4) {
			for (auto* room : currentLightRooms)
				lightRooms.push_back({ static_cast<uint32_t>(lightsData.size()), room });
			if (a_captured.contactRadius > 0.0f && lightsData.size() < MAX_LIGHTS) {
				light.lightFlags.set(LightFlags::ContactShadow);
				const RE::NiPoint3 contact = (a_captured.contactPinned ? a_captured.contactRest : position) - eyePositionCached;
				contactLights.push_back({ { contact.x, contact.y, contact.z }, a_captured.contactRadius,
					light.color.Dot({ 0.2126f, 0.7152f, 0.0722f }) * light.fade * a_captured.contactRestScale });
			}
			lightsData.push_back(light);
		}
	};

	for (const auto& captured : prepared.pointLights->lights)
		addLight(captured);
	if (drawnPlanes.mask) {
		static std::uint32_t renders = 0, stale = 0, staleLights = 0;
		stale += staleDimmers ? 1u : 0u;
		staleLights += staleDimmers;
		if (++renders >= 600) {
			logger::info("[LLF] light dimmers: {} of {} renders drew a plain light whose engine dimmer (from the game camera's cull) is not the drawn eye's, {} lights in all",
				stale, renders, staleLights);
			renders = stale = staleLights = 0;
		}
	}
	// A room keeps its number while any light reaches it. DCLF's objects carry the number from its copy of this map, which reaches
	// their draws a few frames late: a renumbered room would gate them as another room until then. A newly reached room takes the
	// lowest free number. The shader's room flags hold 128 rooms: a room past them has no number, and its objects are not gated (-1).
	{
		std::bitset<kRoomNumbers> taken;
		for (auto& [node, number] : nextRoomNodes)
			if (const auto kept = roomNodes.find(node); kept != roomNodes.end() && kept->second < kRoomNumbers) {
				number = kept->second;
				taken.set(number);
			}
		std::size_t free = 0;
		for (auto& [node, number] : nextRoomNodes) {
			if (number != kNoRoomNumber)
				continue;
			while (free < kRoomNumbers && taken.test(free))
				++free;
			if (free == kRoomNumbers)
				break;
			number = static_cast<uint8_t>(free);
			taken.set(free);
		}
		for (auto it = nextRoomNodes.begin(); it != nextRoomNodes.end();) {
			if (it->second == kNoRoomNumber)
				it = nextRoomNodes.erase(it);
			else
				++it;
		}
		for (const auto& [light, room] : lightRooms)
			if (const auto it = nextRoomNodes.find(room); it != nextRoomNodes.end())
				lightsData[light].roomFlags.SetBit(it->second, 1);
	}
	// The mapping often stands across thousands of frames. Only an actual mapping change invalidates DCLF's identity-to-index bindings.
	bool roomMapChanged = nextRoomNodes.size() != roomNodes.size();
	if (!roomMapChanged)
		for (const auto& [node, index] : nextRoomNodes)
			if (const auto it = roomNodes.find(node); it == roomNodes.end() || it->second != index) {
				roomMapChanged = true;
				break;
			}
	if (roomMapChanged) {
		roomNodes.swap(nextRoomNodes);
		++roomMapGeneration;
	}

	AddParticleLightsToBuffer(lightsData);
	const auto& flash = globals::features::physicalSky.cbData;
	if (flash.enabled && flash.lightningControl.w > 0.f && flash.lightningColorIntensity.w > 0.f) {
		for (uint32_t i = 0; i < 2 && lightsData.size() < MAX_LIGHTS; ++i) {
			const auto source = i == 0 ? flash.lightningPositionRadius : flash.lightningChannelEmitter;
			if (source.w <= 0.f)
				continue;
			LightData light{};
			const float luminance = (i == 0 ? flash.lightningPhotometry.x : flash.lightningPhotometry.y) * flash.lightningColorIntensity.w;
			if (luminance <= 0.f)
				continue;
			light.color = float3(flash.lightningColorIntensity.x, flash.lightningColorIntensity.y, flash.lightningColorIntensity.z) *
			              luminance;
			if (!globals::features::linearLighting.IsLinearLightingActive())
				light.color = float3{ Util::ColorSpace::LinearToGameGamma(light.color.x), Util::ColorSpace::LinearToGameGamma(light.color.y), Util::ColorSpace::LinearToGameGamma(light.color.z) };
			light.sizeBias = source.w * source.w;  // equivalent emitter radius squared, game units
			// Cull only below 0.1 lux; attenuation itself stays photometric.
			light.radius = source.w * std::sqrt(std::max(std::numbers::pi_v<float> * luminance / 0.1f - 1.f, 1.f));
			light.invRadius = 1.f / light.radius;
			light.lightFlags.set(LightFlags::PortalStrict, LightFlags::Lightning);
			SetLightPosition(light, { source.x, source.y, source.z });
			lightsData.push_back(light);
		}
	}

	lightCount = std::min((uint)lightsData.size(), MAX_LIGHTS);

	reach.spheres.clear();
	reach.bounded = true;
	for (std::uint32_t i = 0; i < lightCount; ++i) {
		const auto& light = lightsData[i];
		if (light.lightFlags.any(LightFlags::Lightning))
			reach.bounded = false;
		// The added part covers the rounding of the two positions and of invRadius.
		reach.spheres.push_back({ light.positionWS.data.x + eyePositionCached.x, light.positionWS.data.y + eyePositionCached.y, light.positionWS.data.z + eyePositionCached.z,
			light.radius * 1.001f + 1.0f });
	}
	reach.frame = globals::state->frameCount;

	UpdateClusterParameters();
	CullOnRenderGraph(lightsData);
}

void LightLimitFix::UpdateClusterParameters()
{
	lightsNear = Snapshot::Core().cameraNear;
	lightsFar = Snapshot::Core().cameraFar;

	// The grid is the adopted revision's, so the culling and this frame's readers agree on it.
	std::array<uint32_t, 3> adoptedGrid{};
	if (ORGLightCulling::Get().AdoptedClusterGrid(adoptedGrid)) {
		std::copy(adoptedGrid.begin(), adoptedGrid.end(), clusterSize);
		return;
	}

	auto renderSize = Util::RenderSize();
	clusterSize[0] = ((uint)renderSize.x + 63) / 64;
	clusterSize[1] = ((uint)renderSize.y + 63) / 64;
	clusterSize[2] = 32;
}

void LightLimitFix::CullOnRenderGraph(const eastl::vector<LightData>& a_lightsData)
{
	ORGLightCulling::FrameInputs inputs{};
	inputs.lights = a_lightsData.data();
	inputs.lightCount = lightCount;
	std::copy(clusterSize, clusterSize + 3, inputs.clusterSize);
	inputs.lightsNear = lightsNear;
	inputs.lightsFar = lightsFar;
	// The same matrices the shaders read from the FrameBuffer block (row-major).
	std::memcpy(inputs.cameraProjInverse.data(), &Snapshot::FrameCamera::Main().GetCameraProjInverse(), sizeof(float) * 16);
	std::memcpy(inputs.cameraView.data(), &Snapshot::FrameCamera::Main().GetCameraView(), sizeof(float) * 16);

	// The Prepass anchor's commit writes these into its run. Its passes report their own GPU time (RenderGraphRuntime::ProfilerName).
	ORGLightCulling::Get().SetFrame(inputs);
}

float LightLimitFix::GetLightLODDimmer(float a_distanceSquared)
{
	static float& lightFadeStart = *reinterpret_cast<float*>(REL::RelocationID(527668, 414582).address());
	static float& lightFadeEnd = *reinterpret_cast<float*>(REL::RelocationID(527669, 414583).address());

	if (a_distanceSquared < lightFadeStart || lightFadeEnd == 0.0f || lightFadeEnd <= lightFadeStart)
		return 1.0f;
	return a_distanceSquared <= lightFadeEnd ? 1.0f - (a_distanceSquared - lightFadeStart) / (lightFadeEnd - lightFadeStart) : 0.0f;
}

#undef I18N_KEY_PREFIX
