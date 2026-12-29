// A steady load for the GPU (Testing/GpuLoad.cpp): arithmetic only, so its time depends on nothing in the frame.

#include "Common/OrgResources.hlsli"

// Mirrors LoadValues in GpuLoad.cpp.
struct LoadValues
{
	uint Iterations;
};

#define GPU_LOAD_RESOURCES(X)                    \
	X(UAV, RWStructuredBuffer<uint>, Results, 0) \
	X(LATCH, LoadValues, Values, 0)
ORG_PUSH_BLOCK(GPU_LOAD_RESOURCES(ORG_HANDLE))

GPU_LOAD_RESOURCES(ORG_RESOURCE)

[numthreads(64, 1, 1)] void main(uint a_thread : SV_DispatchThreadID) {
	const uint iterations = Values.Iterations;
	uint state = a_thread * 747796405u + 2891336453u;
	for (uint i = 0; i < iterations; ++i)
		state = (state ^ (state >> 13)) * 1664525u + 1013904223u;
	// Written, so that the compiler keeps the loop.
	Results[a_thread & 63u] = state;
}
