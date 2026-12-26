#include "Common/OrgResources.hlsli"

// Cloud Shadows' occlusion copy on the render graph (src/Features/CloudShadows/CloudShadowsPasses.cpp): one mip of the last cloud
// layer's six faces into the occlusion cubemap, one face a dispatch. Both views hold the face as their first slice. A dispatch goes
// through the client's run gate, so a run that does not copy dispatches no groups.
#define OCCLUSION_COPY_RESOURCES(X)        \
	X(SRV, Texture2DArray<float>, Face, 0) \
	X(UAV, RWTexture2DArray<float>, Occlusion, 0)
ORG_PUSH_BLOCK(OCCLUSION_COPY_RESOURCES(ORG_HANDLE))
OCCLUSION_COPY_RESOURCES(ORG_RESOURCE)

[numthreads(8, 8, 1)] void main(uint3 dispatchThreadID : SV_DispatchThreadID) {
	uint width, height, faces;
	Occlusion.GetDimensions(width, height, faces);
	if (dispatchThreadID.x >= width || dispatchThreadID.y >= height)
		return;

	Occlusion[dispatchThreadID] = Face.Load(int4(dispatchThreadID.xy, 0, 0));
}
