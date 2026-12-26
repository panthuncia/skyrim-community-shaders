#include "LightLimitFix/Common.hlsli"

// LLF_ORG_BINDLESS: the OpenRenderGraph build (SPIR-V, push constants and descriptor-heap
// resources). Otherwise the D3D11 build with register bindings and the FrameBuffer cbuffer.
#include "LightLimitFix/OrgBindless.hlsli"
#define GetPositionVS LLFGetPositionVS
#define LLF_DECLARE_RESOURCES                                                         \
	LLFLoadLatch();                                                                   \
	RWStructuredBuffer<ClusterAABB> clusters = ResourceDescriptorHeap[ClustersIndex]; \
	RWStructuredBuffer<uint> lightIndexCounter = ResourceDescriptorHeap[LightIndexCounterIndex];

//reference
//https://github.com/Angelo1211/HybridRenderingEngine/

float3 IntersectionZPlane(float3 B, float z_dist)
{
	//Because this is a Z based normal this is fixed
	float3 normal = float3(0.0, 0.0, -1.0);
	float3 d = B;
	//Computing the intersection length for the line and the plane
	float t = z_dist / d.z;  //dot(normal, d);

	//Computing the actual xyz position of the point along the line
	float3 result = t * d;

	return result;
}

[numthreads(64, 1, 1)] void main(uint3 dispatchThreadId : SV_DispatchThreadID) {
	LLF_DECLARE_RESOURCES

	uint clusterIndex = dispatchThreadId.x;

	// The ORG graph has no separate clear pass: building runs before culling, so it
	// resets the culling pass's append counter.
	if (clusterIndex == 0)
		lightIndexCounter[0] = 0;

	if (clusterIndex >= ClusterSize.x * ClusterSize.y * ClusterSize.z)
		return;

	uint sliceSize = ClusterSize.x * ClusterSize.y;
	uint3 groupId = uint3(clusterIndex % ClusterSize.x, (clusterIndex % sliceSize) / ClusterSize.x, clusterIndex / sliceSize);

	float2 clusterSize = rcp(float2(ClusterSize.x, ClusterSize.y));

	float2 texcoordMax = (groupId.xy + 1) * clusterSize;
	float2 texcoordMin = groupId.xy * clusterSize;
	float3 maxPointVS = GetPositionVS(texcoordMax, 1.0f);
	float3 minPointVS = GetPositionVS(texcoordMin, 1.0f);

	float clusterNear = LightsNear * pow(abs(LightsFar / LightsNear), groupId.z / float(ClusterSize.z));
	float clusterFar = LightsNear * pow(abs(LightsFar / LightsNear), (groupId.z + 1) / float(ClusterSize.z));

	float3 minPointNear = IntersectionZPlane(minPointVS, clusterNear);
	float3 minPointFar = IntersectionZPlane(minPointVS, clusterFar);
	float3 maxPointNear = IntersectionZPlane(maxPointVS, clusterNear);
	float3 maxPointFar = IntersectionZPlane(maxPointVS, clusterFar);

	float3 minPointAABB = min(min(minPointNear, minPointFar), min(maxPointNear, maxPointFar));
	float3 maxPointAABB = max(max(minPointNear, minPointFar), max(maxPointNear, maxPointFar));

	clusters[clusterIndex].minPoint = float4(minPointAABB, 0.0);
	clusters[clusterIndex].maxPoint = float4(maxPointAABB, 0.0);
}