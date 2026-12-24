#include "ENBAdaptation.h"
#include "Features/Upscaling/LegacyRenderScale.h"
#include "Snapshot/FrameCamera.h"
#include "Snapshot/Publication.h"

#include "../SettingManager.h"
#include "Features/Effects11.h"
#include "Globals.h"

namespace
{
	constexpr float kSunMaskMarginRadians = DirectX::XMConvertToRadians(0.75f);
}

void ENBAdaptation::Unload()
{
	hasHistory = false;
	EffectBase::Unload();
}

bool ENBAdaptation::SunMaskConstants(SunMaskCB& a_out) const
{
	const auto& frame = Snapshot::FrameCamera::Post();
	a_out.CameraViewProj = frame.GetCameraViewProj();
	a_out.CameraViewProjInverse = frame.GetCameraViewProjInverse();
	// The part of the screen the image covers: all of it after the upscale, and always in native.
	const auto area = LegacyRenderScale::Addressing();
	a_out.DynamicResolution = float4{ area.Width(), area.Height(), 1.0f / area.Width(), 1.0f / area.Height() };
	// No pixel is nearer the sun than a cosine above 1: the shader returns every pixel as it is.
	a_out.SunDirection = float4{ 0.0f, 0.0f, 1.0f, 0.0f };
	a_out.MaskParams = float4{ 2.0f, 0.0f, 0.0f, 0.0f };

	auto& settingManager = SettingManager::GetSingleton();
	const auto& effects11 = globals::features::effects11;
	if (!effects11.enableEffect || !settingManager.GetValue<bool>("EnableProceduralSun", "EFFECT"))
		return false;

	// Adaptation runs after the world pass, so gate on an exterior sky rather than State::inWorld
	const auto& game = Effects11::FrameBlock();
	if (!game.hasSky || game.skyMode != static_cast<std::uint32_t>(RE::Sky::Mode::kFull) || !game.hasSun || !game.sunPlaced)
		return false;
	if (game.sunVisibility <= 0.0f)
		return false;

	const auto sunDirection = game.sunDirection;
	const float maskAngle = effects11.proceduralSunAngularRadius + kSunMaskMarginRadians;
	const float sampleAngle = maskAngle + kSunMaskMarginRadians;
	a_out.SunDirection = float4{ sunDirection.x, sunDirection.y, sunDirection.z, 0.0f };
	a_out.MaskParams = float4{ std::cos(maskAngle), std::cos(sampleAngle), std::sin(sampleAngle), 0.0f };
	return true;
}

void ENBAdaptation::UpdateEffectVariables()
{
	auto& settingManager = SettingManager::GetSingleton();

	if (!idsCached) {
		idForceMinMax = settingManager.GetSettingID("ForceMinMaxValues", "ADAPTATION");
		idAdaptTime = settingManager.GetSettingID("AdaptationTime", "ADAPTATION");
		idAdaptMin = settingManager.GetSettingID("AdaptationMin", "ADAPTATION");
		idAdaptMax = settingManager.GetSettingID("AdaptationMax", "ADAPTATION");
		idAdaptSens = settingManager.GetSettingID("AdaptationSensitivity", "ADAPTATION");
		idsCached = true;
	}

	auto forceMinMaxValues = settingManager.GetValue<bool>(idForceMinMax);

	float adaptationTime = settingManager.GetValue<float>(idAdaptTime);
	// Visual-only: the eye adapts by the render delta (0 while paused).
	float deltaTime = Snapshot::VisualDelta();

	float4 adaptationParameters{};
	adaptationParameters.x = !forceMinMaxValues ? 0.0f : settingManager.GetValue<float>(idAdaptMin);
	adaptationParameters.y = !forceMinMaxValues ? 65535.0f : settingManager.GetValue<float>(idAdaptMax);
	adaptationParameters.z = settingManager.GetValue<float>(idAdaptSens);
	adaptationParameters.w = hasHistory && adaptationTime > 0.0f ? std::clamp(deltaTime / adaptationTime, 0.0f, 1.0f) : 1.0f;

	SetVectorVariable("AdaptationParameters", &adaptationParameters, sizeof(adaptationParameters));
}
