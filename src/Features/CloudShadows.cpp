#include "CloudShadows.h"
#include "Snapshot/CoreFrame.h"
#include "Snapshot/EngineReads.h"
#include "Snapshot/Publication.h"

#include "../I18n/I18n.h"
#include "Effects11.h"
#include "Effects11/SettingManager.h"
#include "Features/CloudShadows/CloudShadowsPasses.h"
#include "Globals.h"
#include "Utils/D3D.h"

#define I18N_KEY_PREFIX "feature.cloud_shadows."

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	CloudShadows::Settings,
	Opacity)

void CloudShadows::DrawSettings()
{
	const bool managedByEffects11 = globals::features::effects11.OwnsFeature(E11Handoff::Feature::CloudShadows);
	const Util::LockedSection enbLock(managedByEffects11,
		T("common.settings_managed_by_enb", "This setting is managed by Effects 11."));
	const Util::DefaultsWhileActive<Settings> shownDefaults(settings, managedByEffects11);

	ImGui::SliderFloat(T(TKEY("opacity"), "Opacity"), &settings.Opacity, 0.0f, 4.0f, "%.1f");
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("opacity_tooltip"),
							  "Higher values make cloud shadows darker."));
	}
}

#undef I18N_KEY_PREFIX

void CloudShadows::LoadSettings(json& o_json)
{
	settings = o_json;
}

void CloudShadows::SaveSettings(json& o_json)
{
	o_json = settings;
}

void CloudShadows::RestoreDefaultSettings()
{
	settings = {};
}

CloudShadows::Settings CloudShadows::GetCommonBufferData()
{
	if (!loaded)
		return settings;

	const bool managedByEffects11 = globals::features::effects11.OwnsFeature(E11Handoff::Feature::CloudShadows);
	Settings data = managedByEffects11 ? Settings{} : settings;

	if (managedByEffects11) {
		auto& settingManager = SettingManager::GetSingleton();
		if (settingManager.GetValue<bool>("EnableCloudShadows", "EFFECT")) {
			data.Opacity = settingManager.GetInterpolatedTimeOfDayValue("Amount", "CLOUDSHADOWS");
		} else {
			data.Opacity = 0.0f;
		}
	}

	return data;
}

void CloudShadows::ClearLayerFace(int a_layer, int a_face, LayerOpPoint a_point)
{
	const CloudShadowsPasses::LayerOp op{ static_cast<std::uint8_t>(a_layer), CloudShadowsPasses::kClearOp, static_cast<std::uint8_t>(a_face) };
	CloudShadowsPasses::Get().QueueLayerOp(a_point, op);
}

void CloudShadows::CopyLayerFace(int a_to, int a_from, int a_face, LayerOpPoint a_point)
{
	const CloudShadowsPasses::LayerOp op{ static_cast<std::uint8_t>(a_to), static_cast<std::uint8_t>(a_from), static_cast<std::uint8_t>(a_face) };
	CloudShadowsPasses::Get().QueueLayerOp(a_point, op);
}

void CloudShadows::CheckResourcesSide(int side)
{
	if (!frame_checker[side].IsNewFrame())
		return;

	drawnSides |= 1u << side;

	ClearLayerFace(0, side, LayerOpPoint::SkyReflections);
	renderedLayersMask[side] = 0;
	occlusionChanged = true;
}

void CloudShadows::PropagateToCompletion(int side)
{
	uint32_t mask = renderedLayersMask[side];
	unsigned long highBit;
	int fromLayer = _BitScanReverse(&highBit, mask) ? static_cast<int>(highBit) : 0;

	uint32_t newLayers = mask & ~globalRenderedMask;
	if (newLayers) {
		unsigned long bit;
		uint32_t remaining = newLayers;
		while (_BitScanForward(&bit, remaining)) {
			int newLayer = static_cast<int>(bit);
			for (int otherSide = 0; otherSide < 6; otherSide++) {
				if (otherSide == side)
					continue;
				if (renderedLayersMask[otherSide] & (1u << newLayer))
					continue;
				uint32_t belowMask = renderedLayersMask[otherSide] & ((1u << newLayer) - 1);
				unsigned long nearestBit;
				int srcLayer = _BitScanReverse(&nearestBit, belowMask) ? static_cast<int>(nearestBit) : 0;
				CopyLayerFace(newLayer, srcLayer, otherSide, LayerOpPoint::EarlyPrepass);
				renderedLayersMask[otherSide] |= (1u << newLayer);
			}
			remaining &= ~(1u << bit);
		}
		globalRenderedMask |= mask;
	}

	if (fromLayer < kMaxCloudLayers - 1)
		CopyLayerFace(kMaxCloudLayers - 1, fromLayer, side, LayerOpPoint::EarlyPrepass);
	occlusionChanged = true;
}

void CloudShadows::NoteGraphCloudLayer(int side, int layer)
{
	if (side < 0 || side >= 6 || layer < 0 || layer >= kMaxCloudLayers)
		return;
	// The layer starts empty, and the graph draws the face's earlier layers into it again. The clears are layer operations of the
	// SkyReflections run that draws this face, before its draws.
	CheckResourcesSide(side);
	ClearLayerFace(layer, side, LayerOpPoint::SkyReflections);
	renderedLayersMask[side] |= (1u << layer);
	captureWindow.Record(CaptureFrame());
	occlusionChanged = true;
}

void CloudShadows::Capture(Snapshot::Builder& a_builder)
{
	if (!globals::features::cloudShadows.loaded)
		return;
	Block block{};
	if (const auto* sky = CS_ENGINE_READ(Sky, CapturePoint, globals::game::sky)) {
		block.climate = sky->currentClimate != nullptr;
		if (const auto* clouds = sky->clouds) {
			// Slots past numLayers can still hold a previous weather's cloud geometry
			block.layerCount = static_cast<std::uint32_t>(std::min(static_cast<int>(clouds->numLayers), kMaxCloudLayers));
			for (std::uint32_t i = 0; i < block.layerCount; ++i)
				block.layers[i] = Snapshot::EngineRef(clouds->clouds[i].get());
		}
	}
	a_builder.Set(block);
}

int CloudShadows::FindCloudLayer(const void* a_geometry)
{
	const Block* frame = Snapshot::CurrentBlock<Block>();
	if (!frame)
		return -1;
	for (std::uint32_t i = 0; i < frame->layerCount; i++) {
		if (frame->layers[i].Names(a_geometry))
			return static_cast<int>(i);
	}
	return -1;
}

void CloudShadows::ModifySky(std::uint32_t a_skyObjectType, const void* a_geometry, bool a_reflectionFace)
{
	if (static_cast<RE::BSSkyShaderProperty::SkyObject>(a_skyObjectType) != RE::BSSkyShaderProperty::SkyObject::SO_CLOUDS)
		return;

	int layer = FindCloudLayer(a_geometry);
	if (layer < 0)
		return;

	currentLayerForDraw = layer;
	occlusionClearedWithoutClouds = false;
	if (a_reflectionFace)
		overrideSky = true;
	else
		bindLayerSelfShadow = true;
}

void CloudShadows::ReflectionsPrepass()
{
	if (frameChecker.IsNewFrame()) {
		const Block* frame = Snapshot::CurrentBlock<Block>();
		if (!frame || !Snapshot::Core().fullSky || !frame->climate)
			return;

		// No cloud layer draws, so nothing would overwrite the last weather's occlusion
		if (frame->layerCount == 0) {
			if (!std::exchange(occlusionClearedWithoutClouds, true))
				cloudlessClear.Request();
			if (cloudlessClear.Due()) {
				// Layer operations of the ReflectionsPrepass run that follows, before its occlusion copy.
				for (int face = 0; face < 6; ++face)
					ClearLayerFace(kMaxCloudLayers - 1, face, LayerOpPoint::ReflectionsPrepass);
				CloudShadowsPasses::Get().TakeWithLayerOps(cloudlessClear);
				occlusionChanged = true;
			}
		} else {
			occlusionClearedWithoutClouds = false;
		}

		// The ReflectionsPrepass anchor, which follows, copies the last layer into the occlusion cubemap. It copies only a changed
		// occlusion while the window is current, since nothing reads it otherwise.
		if (occlusionChanged && OcclusionCurrent()) {
			CloudShadowsPasses::Get().QueueOcclusionCopy();
			occlusionChanged = false;
		}
	}
}

uint32_t CloudShadows::CaptureFrame()
{
	// A game update's faces are drawn once, and its repeated renders draw none.
	const auto& render = Snapshot::Render();
	if (std::exchange(captureFrameRender, render.frame) != render.frame && !render.repeat)
		++captureFrame;
	return captureFrame;
}

void CloudShadows::PostPostLoad()
{
	Snapshot::RegisterCapture(&CloudShadows::Capture);
}

void CloudShadows::EarlyPrepass()
{
	// Layer operations of the EarlyPrepass run that follows the features' EarlyPrepass. The faces' own stage has no place for them:
	// it runs the layer operations of all its faces before the first face's clouds are drawn.
	for (int side = 0; side < 6; ++side)
		if (drawnSides & (1u << side))
			PropagateToCompletion(side);
	drawnSides = 0;
	globalRenderedMask = 0;
}

void CloudShadows::SetupResources()
{
	D3D11_TEXTURE2D_DESC reflections{};
	REX::W32::AsReal(CS_ENGINE_READ(Renderer, Other, globals::game::renderer)->GetRendererData().cubemapRenderTargets[RE::RENDER_TARGET_CUBEMAP::kREFLECTIONS].texture)->GetDesc(&reflections);
	CloudShadowsPasses::Get().Setup(reflections);

	// The graph's cloud draws read the blend of the occlusion target from this state's description.
	D3D11_BLEND_DESC blendDesc = {};
	blendDesc.RenderTarget[0].BlendEnable = true;
	blendDesc.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
	blendDesc.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
	blendDesc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
	blendDesc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_SRC_ALPHA;
	blendDesc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
	blendDesc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
	blendDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;

	DX::ThrowIfFailed(globals::d3d::device->CreateBlendState(&blendDesc, &cloudShadowBlendState));
	Util::SetResourceName(cloudShadowBlendState, "CloudShadows::BlendState");
}
