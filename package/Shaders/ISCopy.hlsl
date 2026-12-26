// The pixel stage (EnginePorts/ImageSpace): t0 and s0 from the heap, the shared constants, and PerGeometry from the
// engine-constants capture through the pass's latch. The vertex stage is the graph's fullscreen triangle.
#define ORG_SHARED_CONSTANTS
// FrameBuffer is the PerFrame the engine's draw had bound (captured with PerGeometry), not CS's shared snapshot.
#define ORG_SHARED_FRAMEBUFFER_AT PerGeometryAt
#include "Common/OrgEngineConstants.hlsli"
#include "Common/OrgResources.hlsli"
#if defined(ORG_LOADED_SOURCE)
// t0 is a loaded texture (the book's page), read by the heap index the pass's latch holds (SourcesAt).
#	define ISCOPY_ORG_RESOURCES(X) X(SHARED, ConstantBuffer, Shared, 0) X(SAMPLER, SamplerState, ImageSampler, 0) X(LATCH, OrgEngineConstantsAt, PerGeometryAt, 2) X(LATCH, OrgEngineSourcesAt, SourcesAt, 3)
#else
#	define ISCOPY_ORG_RESOURCES(X) X(SHARED, ConstantBuffer, Shared, 0) X(SRV, Texture2D<float4>, ImageTex, 0) X(SAMPLER, SamplerState, ImageSampler, 0) X(LATCH, OrgEngineConstantsAt, PerGeometryAt, 2)
#endif
ORG_PUSH_BLOCK(ISCOPY_ORG_RESOURCES(ORG_HANDLE))
ISCOPY_ORG_RESOURCES(ORG_RESOURCE)

#include "Common/DummyVSTexCoord.hlsl"
#include "Common/FrameBuffer.hlsli"

typedef VS_OUTPUT PS_INPUT;

struct PS_OUTPUT
{
#if defined(DEPTHBUFFER_COPY)
	float Depth: SV_Depth;
#else
	float4 Color: SV_Target0;
#endif
};

#if defined(PSHADER)
#	if defined(ORG_LOADED_SOURCE)
static Texture2D<float4> ImageTex = ResourceDescriptorHeap[OrgEngineSource(SourcesAt, 0)];
#	endif
static float4 RotationMatrix = OrgEngineRow(PerGeometryAt, 0);
static float4 ColorSelect = OrgEngineRow(PerGeometryAt, 1);
static float4 ScaleBias = OrgEngineRow(PerGeometryAt, 2);

PS_OUTPUT main(PS_INPUT input)
{
	PS_OUTPUT psout;

#	if !defined(DISABLE_DYNAMIC) || (defined(DEPTHBUFFER_COPY) && defined(DEPTHBUFFER_4X_DOWNSAMPLE))
	float2 screenPosition = FrameBuffer::GetDynamicResolutionAdjustedScreenPosition(input.TexCoord);
#	else
	float2 screenPosition = input.TexCoord;
#	endif

	float4 color = ImageTex.Sample(ImageSampler, screenPosition);

#	if defined(GREYSCALE)
	color = float4(dot(color, ColorSelect).xxx, color.w);
#	elif defined(MASK)
	color.w = 1 - color.x;
#	endif
#	if defined(ORG_HDR_UI)
	// The HDR composite reads the alpha as how much of the scene the interface hides, and this copy covers the screen.
	color.w = 1.0;
#	endif

#	if defined(DEPTHBUFFER_COPY)
	psout.Depth = color.x;
#	else
	psout.Color = color;
#	endif

	return psout;
}
#endif
