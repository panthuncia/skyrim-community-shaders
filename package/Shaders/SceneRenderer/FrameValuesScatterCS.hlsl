// Copies the frame values' staged rows into the scene set's frame value buffers, in place. A staging area larger than one region is split
// (FrameValuesScatter::kStagingPartBytes), so each chunk names the region holding its rows. This batch waits for the frame wait, which
// the frame's upload job signals once it has written them.
// Only the frame's first committed run copies: every other run's latch is zeroed (FrameValues::LatchScatter).
//
// Must match FrameValuesScatter.h and FrameValuesScatter.cpp's Constants.
#include "Common/DeviceRef.hlsli"

cbuffer FrameValuesScatterConstants : register(b0)
{
	uint LatchIndex;   // ByteAddressBuffer, the scatter's latch block
	uint LatchOffset;  // this run's region: the header's view, then its offset
	uint2 Padding;
}

// Header: chunk count, the view holding the chunk table, the table's byte in it, the target count, then one DeviceRef per
// target (FrameValueBuffer order).
static const uint kHeaderTargets = 16;  // Mirrors sizeof(FrameValuesScatter::Header)
// Chunks: { target, dstByte, srcByte, bytes, view, 3 words of padding }, each at most kChunkBytes. srcByte counts from the view's start.
static const uint kChunkStride = 32;  // Mirrors sizeof(FrameValuesScatter::Chunk)
static const uint kGroups = 256;      // Mirrors FrameValuesScatter::kGroups
static const uint kThreads = 64;

[numthreads(64, 1, 1)] void main(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID) {
	ByteAddressBuffer latch = ResourceDescriptorHeap[LatchIndex];
	const uint2 headerAt = latch.Load2(LatchOffset);
	if (headerAt.x == 0)
		return;  // another run of the frame copies, or nothing was kicked
	ByteAddressBuffer header = ResourceDescriptorHeap[headerAt.x];
	const uint3 counts = header.Load3(headerAt.y);
	// A header the job wrote nothing into has no view. The count stays 0 rather than an early return on two conditions.
	const uint chunks = counts.y != 0 ? counts.x : 0;
	ByteAddressBuffer table = ResourceDescriptorHeap[counts.y];
	[loop] for (uint c = group.x; c < chunks; c += kGroups)
	{
		const uint4 chunk = table.Load4(counts.z + c * kChunkStride);
		// Uniform for the group, as c is.
		ByteAddressBuffer rows = ResourceDescriptorHeap[table.Load(counts.z + c * kChunkStride + 16)];
		const DeviceRef target = header.Load2(headerAt.y + kHeaderTargets + chunk.x * 8);
		[loop] for (uint at = thread.x * 16; at < chunk.w; at += kThreads * 16)
			DeviceStore(uint4, DeviceRefAdd(target, chunk.y + at), rows.Load4(chunk.z + at), 16);
	}
}
