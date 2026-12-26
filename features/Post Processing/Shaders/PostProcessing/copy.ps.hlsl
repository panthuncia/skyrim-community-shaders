#include "Common/OrgResources.hlsli"
#include "PostProcessing/ConvertColor.hlsli"
#include "PostProcessing/fullscreen.hlsli"

// The chain (ORGPostProcessing.cpp) gives heap handles in the push block and the constants (PostProcessing::CopyCB) from
// its latch.
struct CopyConstants
{
	uint inputGamut;
	uint outputGamut;
	float gamma;
	float scale;  // divides out the scene pre-exposure when Composite did not run
	uint source;  // 1 reads texSrcAlt instead of texSrc.
};

// The chain's input pass declares both main targets and picks one per frame through Copy.source, so its recording
// stays the same whichever target the tonemap hands over.
#define COPY_RESOURCES(X)                   \
	X(SRV, Texture2D<float4>, texSrc, 0)    \
	X(SRV, Texture2D<float4>, texSrcAlt, 1) \
	X(LATCH, CopyConstants, Copy, 1)
ORG_PUSH_BLOCK(COPY_RESOURCES(ORG_HANDLE))
COPY_RESOURCES(ORG_RESOURCE)

float4 main(FullscreenTriangleVSOutput input) : SV_Target
{
	const int3 pixel = int3(input.Position.xy, 0);
	float4 color;
	if (Copy.source != 0)
		color = texSrcAlt.Load(pixel);
	else
		color = texSrc.Load(pixel);
	return ConvertColor(color, Copy.inputGamut, Copy.outputGamut, Copy.gamma, Copy.scale);
}
