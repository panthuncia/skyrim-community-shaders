// HistogramAutoExposure::AutoExposureCB, as a struct for a LATCH entry (Common/OrgResources.hlsli). The members keep the offsets a
// cbuffer would give them; the padding is a vector, not an array, so the struct packs tightly for the latch.
struct AutoExposureConstants
{
	float2 AdaptArea;
	float2 AdaptationRange;
	float AdaptLerp;
	float ExposureCompensation;
	float PurkinjeStartEV;
	float PurkinjeMaxEV;
	float PurkinjeStrength;
	float ExposureTarget;

	float2 pad;
};
