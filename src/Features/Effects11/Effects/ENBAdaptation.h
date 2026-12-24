#pragma once

#include "ExtendedEffect.h"

class ENBAdaptation : public EffectBase
{
public:
	virtual std::string GetName() const override { return "enbadaptation.fx"; }

	virtual void Unload() override;
	virtual void UpdateEffectVariables() override;

	/** @brief Marks whether the ORG FX runtime ran the Draw technique, whose output the next frame adapts from. */
	void MarkHistoryValid(bool a_written) { hasHistory = a_written; }

	/** @brief AdaptationSunMaskPS's constants (SunMaskConstants): the matrices are row-major, as the shader reads their rows. */
	struct alignas(16) SunMaskCB
	{
		Matrix CameraViewProj;
		Matrix CameraViewProjInverse;
		float4 SunDirection;
		float4 DynamicResolution;
		float4 MaskParams;
	};

	/** @brief The side of the sun mask's square texture, that of the smallest downsampled frame it reads. */
	static constexpr uint32_t kSunMaskSize = 256;

	/**
	 * @brief The sun mask's constants for this frame. The camera and resolution are always filled.
	 * @return Whether the [PROCEDURALSUN] disc is to be masked; when not, a_out's mask leaves every pixel as it is.
	 */
	bool SunMaskConstants(SunMaskCB& a_out) const;

private:
	bool hasHistory = false;

	uint32_t idForceMinMax = 0xFFFFFFFF;
	uint32_t idAdaptTime = 0xFFFFFFFF;
	uint32_t idAdaptMin = 0xFFFFFFFF;
	uint32_t idAdaptMax = 0xFFFFFFFF;
	uint32_t idAdaptSens = 0xFFFFFFFF;
	bool idsCached = false;
};
