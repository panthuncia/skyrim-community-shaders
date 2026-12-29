// Writes the frame's texture transforms into its copy of the animated material rows, since frames in flight share the installed ones.
// Phase 0 copies every animated row whole. Phase 1 stores the frame's TexcoordOffset values into the copies. Every row is written every
// frame, so the copy is right whatever backing the pool gave.

// Must match TextureTransformsPass.cpp's Constants.
#include "Common/DeviceRef.hlsli"

cbuffer TextureTransformsConstants : register(b0)
{
	uint LatchIndex;   // ByteAddressBuffer, the depth segment's BuildDrawsLatch block
	uint LatchOffset;  // its latch in this frame slot
	uint Phase;        // 0 copies the animated rows, 1 stores the entries into the copies
	uint Threads;      // the phase's threads: its groups times numthreads
}

// Row 0 is the header, with the entry count in RowOffset and the animated row count in Mask. Entries follow, then the animated rows.
struct TextureTransformRow
{
	uint RowOffset;  // bytes past the material rows' address
	uint Mask;       // the components to store, bit c
	uint2 RowPadding;
	float4 Values;
};

// BuildDrawsLatch words from GpuLayouts.h.
static const uint kLatchStageWord = 300;        // Mirrors offsetof(BuildDrawsLatch, stageWord)
static const uint kLatchMaterialRowsRef = 384;  // Mirrors offsetof(BuildDrawsLatch, materialRowsRef)
static const uint kLatchAnimatedRowsRef = 392;  // Mirrors offsetof(BuildDrawsLatch, animatedRowsRef)
// DrawPipelines.h's kMaterialRowBytes and kMaterialRowHeader.
static const uint kMaterialRowBytes = 1024;  // Mirrors kMaterialRowBytes
static const uint kMaterialRowHeader = 768;  // Mirrors kMaterialRowHeader
static const uint kNoAnimatedRow = 0xFFFFFFFFu;

[numthreads(64, 1, 1)] void main(uint3 id : SV_DispatchThreadID) {
	ByteAddressBuffer latch = ResourceDescriptorHeap[LatchIndex];
	const uint transformsIndex = latch.Load(LatchOffset + kLatchStageWord);
	if (transformsIndex == 0)
		return;  // no producer this frame, so the draws read the installed rows
	const DeviceRef base = latch.Load2(LatchOffset + kLatchMaterialRowsRef);
	const DeviceRef copyBase = latch.Load2(LatchOffset + kLatchAnimatedRowsRef);
	StructuredBuffer<TextureTransformRow> transforms = ResourceDescriptorHeap[transformsIndex];
	// Null refs make the counts 0. No early return on an `||`: AMD's RDNA2 compiler takes base.x as 0 past it (docs/development/shader-rules.md).
	const bool rowsValid = !DeviceRefIsNull(base) && !DeviceRefIsNull(copyBase);
	const uint count = rowsValid ? transforms[0].RowOffset : 0;
	const uint animated = rowsValid ? transforms[0].Mask : 0;
	if (Phase == 0) {
		const uint kWords = kMaterialRowBytes / 16;
		[loop] for (uint w = id.x; w < animated * kWords; w += Threads)
		{
			const uint k = w / kWords;
			const uint installed = transforms[count + 1 + k].RowOffset;
			if (installed == kNoAnimatedRow)
				continue;  // a free row, no header names it
			const uint at = (w % kWords) * 16;
			DeviceStore(uint4, DeviceRefAdd(copyBase, k * kMaterialRowBytes + at), DeviceLoad(uint4, DeviceRefAdd(base, installed + at), 16), 16);
		}
		return;
	}
	[loop] for (uint i = id.x; i < count; i += Threads)
	{
		const TextureTransformRow row = transforms[i + 1];
		// The entry's row's copy, named by its installed header.
		const uint rowBase = row.RowOffset / kMaterialRowBytes * kMaterialRowBytes;
		const uint k = DeviceLoad(uint, DeviceRefAdd(base, rowBase + kMaterialRowHeader), 4);
		// kNoAnimatedRow is past every count, so this one compare drops it too.
		if (k >= animated)
			continue;
		const DeviceRef at = DeviceRefAdd(copyBase, k * kMaterialRowBytes + (row.RowOffset - rowBase));
		[unroll] for (uint c = 0; c < 4; ++c) if ((row.Mask >> c) & 1)
			DeviceStore(uint, DeviceRefAdd(at, c * 4), asuint(row.Values[c]), 4);
	}
}
