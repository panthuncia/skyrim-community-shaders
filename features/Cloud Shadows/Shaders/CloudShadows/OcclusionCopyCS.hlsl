#include "Common/OrgResources.hlsli"

// Copies a face and mip of the last cloud layer into the occlusion cubemap. Both views hold the face as their first slice.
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
