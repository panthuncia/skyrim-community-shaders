// Drawcall Limit Fix. Grass draw arguments. One thread per draw slot, bucket * 3 + tier, packs the slot's DrawIndexedInstanced into
// one of the draws buffer's arrays, counted for ExecuteIndirect. Empty slots, and meshes without a range of the index arena, pack
// nothing. The vertex offset carries the draw slot above the 16 bits of a mesh's vertex (RunGrass.hlsl reads it back).
// Mode 1 packs phase 1's depth draws, mode 2 phase 2's, and mode 3 counts the slots each colour program has to resolve. The depth commit zeroes the counts.
// A count is clamped to the bucket's range capacity, as GrassCullCS's Append stores nothing past it.
// firstInstance is the start of the draw's visible range. D3D12's SV_InstanceID does not count from it, so each draw's arguments
// follow a word with its first instance, which D3D12's signature writes into the push data.

#include "DrawcallLimitFix/Features/Grass/GrassLayout.hlsli"

// Must match GrassArgsConstants in GrassTables.h.
cbuffer GrassArgsConstants : register(b0)
{
	uint DrawIndex;     // ByteAddressBuffer, GrassInstances::DrawRow, whose bucketSlots bounds the slots
	uint BucketsIndex;  // ByteAddressBuffer: GrassInstances::BucketRow per bucket slot
	uint MeshesIndex;   // ByteAddressBuffer: GrassInstances::MeshRow per mesh slot
	uint DrawsIndex;    // RWByteAddressBuffer: the draws buffer
	uint Mode;          // 1, 2 or 3
	uint DrawSlots;     // the slots the dispatch covers, buckets times 3
	uint Padding0;
	uint Padding1;
}

// a_mesh: the mesh's index count and first index.
void Pack(RWByteAddressBuffer a_draws, uint a_counter, uint a_array, uint2 a_mesh, uint a_slot, uint a_instances, uint a_first)
{
	uint at;
	a_draws.InterlockedAdd(a_counter, 1u, at);
	const uint record = a_array + at * kDrawArgsBytes;
	a_draws.Store2(record, uint2(a_first, a_mesh.x));
	a_draws.Store4(record + 8, uint4(a_instances, a_mesh.y, a_slot << 16, a_first));
}

[numthreads(64, 1, 1)] void main(uint a_id : SV_DispatchThreadID) {
	ByteAddressBuffer draw = ResourceDescriptorHeap[DrawIndex];
	RWByteAddressBuffer draws = ResourceDescriptorHeap[DrawsIndex];
	if (a_id >= DrawSlots || a_id >= kMaxDrawSlots)
		return;
	const uint bucket = a_id / kTiers;
	const uint tier = a_id % kTiers;
	if (bucket >= draw.Load(kRowBucketSlots))
		return;
	ByteAddressBuffer buckets = ResourceDescriptorHeap[BucketsIndex];
	const uint bucketBase = bucket * kBucketRowBytes;
	const uint mesh = buckets.Load(bucketBase + tier * 4);
	const uint capacity = buckets.Load(bucketBase + kBucketInstanceCount);
	if (min(capacity, mesh ^ kNoMesh) == 0u)
		return;
	const uint count = min(draws.Load(kCountsOffset + a_id * 4), capacity);
	ByteAddressBuffer meshes = ResourceDescriptorHeap[MeshesIndex];
	const uint indexCount = meshes.Load(mesh * kMeshRowBytes + kMeshIndexCount);
	const uint firstIndex = meshes.Load(mesh * kMeshRowBytes + kMeshFirstIndex);
	if (firstIndex == kNoIndices)
		return;
	const uint2 indices = uint2(indexCount, firstIndex);
	// Tiers 0 and 1 fill up from their base, tier 2 down from its own, as GrassCullCS's Append does.
	const uint base = buckets.Load(bucketBase + kBucketVisibleBase + tier * 4);
	const uint first = tier == 2 ? base - count : base;
	if (Mode == 1) {
		draws.Store(kPhaseOneCountsOffset + a_id * 4, count);
		if (count)
			Pack(draws, kPhaseOneDraws, kPhaseOneArgs, indices, a_id, count, first);
	} else if (Mode == 2) {
		const uint phaseOne = draws.Load(kPhaseOneCountsOffset + a_id * 4);
		if (count > phaseOne)
			Pack(draws, kPhaseTwoDraws, kPhaseTwoArgs, indices, a_id, count - phaseOne, tier == 2 ? first : first + phaseOne);
	} else if (count) {
		const uint program = (buckets.Load(bucketBase + kBucketFlags) & kBucketTruePbr) != 0 ? 1u : 0u;
		uint before;
		draws.InterlockedAdd(kColourDraws + program * 4, 1u, before);
	}
}
