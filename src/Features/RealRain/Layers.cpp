#include "Features/RealRain.h"

#include "Features/RealRain/RealRainPasses.h"

void RealRain::ClearShaderCache()
{
	layerRecompileRequested = true;
}

void RealRain::Prepass()
{
	auto& port = RealRainPasses::Get();
	if (layerRecompileRequested.exchange(false))
		port.ClearShaderCache();
	port.Prepass();
}

void RealRain::UpdateDriftTable(const PerFrame& a_data)
{
	const float since = std::max(a_data.MotionHistory.x, 1e-4f);  // Real s from now to the newest sample
	const float rate = std::max(a_data.MotionHistory.y, 1e-3f);
	const float count = a_data.MotionHistory.z;
	// Current drop motion relative to the camera, which predicts the drops ahead of now
	const float2 predicted{ a_data.DropVelocity.x + a_data.GustPush.z - a_data.CameraVelocity.x, a_data.DropVelocity.y + a_data.GustPush.w - a_data.CameraVelocity.y };
	// The drops' travel since tau real s ago, linear between the history samples
	const auto driftSince = [&](float a_tau) -> float2 {
		if (a_tau <= 0.0f)
			return predicted * a_tau;
		const float index = a_tau < since ? a_tau / since : 1.0f + (a_tau - since) * rate;
		if (index >= count)
			return motionHistoryUpload[static_cast<UINT>(count)];
		const UINT i = static_cast<UINT>(index);
		return float2::Lerp(motionHistoryUpload[i], motionHistoryUpload[i + 1], index - static_cast<float>(i));
	};
	// The table times hold every bend of the travel and of its averaged rate past the newest sample, so the shader's
	// linear lookup between them returns both exactly; before it, the shader takes the travel itself (DriftAt)
	const float step = 0.5f / rate;
	for (UINT j = 0; j < kDriftTableSize; ++j) {
		const float tau = j == 0 ? -kSlopeWindow : since - kSlopeWindow + static_cast<float>(j - 1) * step;
		const float2 path = driftSince(tau);
		const float2 slope = (driftSince(tau + kSlopeWindow) - driftSince(tau - kSlopeWindow)) / (2.0f * kSlopeWindow);
		driftTableUpload[j] = float4{ path.x, path.y, slope.x, slope.y };
	}
}

std::span<const float4> RealRain::BuildDriftTable()
{
	UpdateDriftTable(perFrameCache);
	return driftTableUpload;
}
