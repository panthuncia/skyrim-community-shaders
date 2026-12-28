#ifndef __DCLF_FRAME_RECORD_DEPENDENCY_HLSL__
#define __DCLF_FRAME_RECORD_DEPENDENCY_HLSL__

// Drawcall Limit Fix's frame record (DrawPipelines.h, DrawBindings) as a stage reads it itself, by its buffer view ref.
//
// On Vulkan the pipeline layout maps each register to its entry in the pass's frame record through VK_EXT_descriptor_heap, from the
// record's device address in the pass's push data. Those addresses, and the block addresses in the record and in a draw's sequence,
// stay device addresses: the layout reads them. A stage that reads through one turns it into a ref with the record's backings
// (DCLFRefFromBacking): each is a buffer such an address points into, by its ref and its address.
//
// D3D12's layouts hold root constants and tables of the pass's views, so DCLF's FrameSource rewrite (DrawcallLimitFix, SceneRenderer/Gpu/Pipelines/FrameSource.h) turns
// every register declaration a pulled build has left into one of these: a texture in the pass's bound texture table (space11,
// FrameTextureTables), a sampler from the heap at the record's index, a constant buffer as the pass's view of its block. A shadow view's
// layout has no tables, so its textures are read from the heap at the record's index. ShaderPrograms puts this header first in the source of a D3D12 pulled build,
// before it preprocesses and rewrites it.

#include "Common/DeviceRef.hlsli"

// The pass's push data after the draw's (DrawPipelines.h, kFramePushBinding): the frame record's device address in words 0 and 1
// (kFramePushRecord, kShadowPushFrameRecord: the layout's), its ref in words 2 and 3 (kFramePushRecordRef, kShadowPushFrameRecordRef).
// Only the first row is declared: the shadow views' push words are fewer than the main layout's. A D3D12 shadow view's build
// (DCLF_D3D12_SHADOW_FRAME) declares its other push words too (DrawPipelines.h, kShadowPushWords: 14), which name its blocks; D3D12
// checks the block against the layout's root constants, so it ends at word 13.
cbuffer DCLFFramePush : register(b191)
{
	uint2 DCLFFrameRecordWords : packoffset(c0.x);
	uint2 DCLFFrameRecordRef : packoffset(c0.z);
#if defined(DCLF_D3D12_SHADOW_FRAME)
	// ShadowViewPass on D3D12: the view block's ref (PerTechnique, b0) and its VS_PerFrame copy's (b12), words 4-7.
	uint4 DCLFShadowPushViewBlocks : packoffset(c1);
	// The zero block's ref, SharedData's constant buffer view (b5), then the frame record's, words 8-11.
	uint4 DCLFShadowPushArena : packoffset(c2);
	// FeatureData's constant buffer view (b6; the second word 0), words 12-13.
	uint2 DCLFShadowPushFeatureData : packoffset(c3.x);
#endif
};

// DrawBindings' parts (DrawPipelines.h): 14 VS and 14 PS block addresses, 128 texture indices, 16 sampler indices, the pass-wide
// blocks' view indices, then the backings (RecordBacking: ref, address, bytes; 32 bytes each).
static const uint kDCLFRecordVertexConstants = 0;   // Mirrors offsetof(DrawBindings, vertexConstants)
static const uint kDCLFRecordPixelConstants = 112;  // Mirrors offsetof(DrawBindings, pixelConstants)
static const uint kDCLFRecordTextures = 224;        // Mirrors offsetof(DrawBindings, textures)
static const uint kDCLFRecordSamplers = 736;        // Mirrors offsetof(DrawBindings, samplers)
static const uint kDCLFRecordBackings = 864;        // Mirrors offsetof(DrawBindings, backings)
// RecordBackingIndex (DrawPipelines.h).
static const uint kDCLFBackingFrameConstants = 0;  // Mirrors kBackingFrameConstants
static const uint kDCLFBackingPipelineRows = 1;    // Mirrors kBackingPipelineRows
static const uint kDCLFBackingMaterialRows = 2;    // Mirrors kBackingMaterialRows
static const uint kDCLFBackingAnimatedRows = 3;    // Mirrors kBackingAnimatedRows
static const uint kDCLFBackingShadowRows = 4;      // Mirrors kBackingShadowRows

#if defined(DCLF_D3D12_FRAME) && !defined(__spirv__)
// A D3D12 build reads the record as a constant buffer: a main layout's is bound, after the pass-wide blocks in their table
// (DrawPipelines.h, kFrameTableRecord), and a shadow view's is in the heap at a push word's index (kShadowPushRecordView). Its heap
// indices are then constants of the draw: a raw load of each would hold a register from the stage's start to the texture's last read,
// and a shadow view's alpha-tested pixel stage would wait for it before its only sample.
struct DCLFFrameRecordBlock
{
	uint4 Rows[64];  // DrawBindings
};
#	if defined(DCLF_D3D12_SHADOW_FRAME)
static ConstantBuffer<DCLFFrameRecordBlock> DCLFFrameRecordView = ResourceDescriptorHeap[DCLFShadowPushArena.w];
#	else
ConstantBuffer<DCLFFrameRecordBlock> DCLFFrameRecordView : register(b16, space9);
#	endif
// a_byte and a_backing are literals, or uniform.
uint DCLFFrameRecordWord(uint a_byte) { return DCLFFrameRecordView.Rows[a_byte >> 4][(a_byte >> 2) & 3u]; }

// Backing a_backing's ref (xy) and device address (zw).
uint4 DCLFRecordBacking(uint a_backing) { return DCLFFrameRecordView.Rows[(kDCLFRecordBackings >> 4) + 2 * a_backing]; }
#else
// The record is the pass's (its ref pushed), the same for every lane: its loads are uniform (DeviceLoadUniform).
uint DCLFFrameRecordWord(uint a_byte) { return DeviceLoadUniform(uint, DeviceRefAdd(DCLFFrameRecordRef, a_byte)); }

// Backing a_backing's ref (xy) and device address (zw).
uint4 DCLFRecordBacking(uint a_backing) { return DeviceLoadUniform(uint4, DeviceRefAdd(DCLFFrameRecordRef, kDCLFRecordBackings + 32 * a_backing)); }
#endif
// A device address into backing a_backing as a ref (the null ref for 0).
DeviceRef DCLFRefFromBacking(uint a_backing, uint2 a_address)
{
	const uint4 backing = DCLFRecordBacking(a_backing);
	return DeviceRefFromVA(backing.xy, backing.zw, a_address);
}
// Whether a_address is in backing a_backing (its bytes after its address).
bool DCLFInBacking(uint a_backing, uint2 a_address)
{
	const uint4 backing = DCLFRecordBacking(a_backing);
	const uint bytes = DCLFFrameRecordWord(kDCLFRecordBackings + 32 * a_backing + 16);
	const uint64_t at = ((uint64_t(a_address.y) << 32) | uint64_t(a_address.x)) - ((uint64_t(backing.w) << 32) | uint64_t(backing.z));
	return any(backing.zw != 0) && at < uint64_t(bytes);
}
// A material row's device address (a sequence's: BuildDrawsCS's MaterialRowAddress) as a ref: in the frame's copy of the animated rows
// when it is there, else in the installed material rows.
DeviceRef DCLFMaterialRowRef(uint2 a_address)
{
	return DCLFRefFromBacking(DCLFInBacking(kDCLFBackingAnimatedRows, a_address) ? kDCLFBackingAnimatedRows : kDCLFBackingMaterialRows, a_address);
}

#if !defined(__spirv__)

uint DCLFFrameTextureIndex(uint a_register) { return DCLFFrameRecordWord(kDCLFRecordTextures + 4 * a_register); }
uint DCLFFrameSamplerIndex(uint a_register) { return DCLFFrameRecordWord(kDCLFRecordSamplers + 4 * a_register); }

// A block the pass gives by address only (DrawBindings' vertexConstants or pixelConstants, in the frame constants): its ref.
DeviceRef DCLFFrameBlockSpan(bool a_pixel, uint a_register)
{
	const uint at = (a_pixel ? kDCLFRecordPixelConstants : kDCLFRecordVertexConstants) + 8 * a_register;
	return DCLFRefFromBacking(kDCLFBackingFrameConstants, uint2(DCLFFrameRecordWord(at), DCLFFrameRecordWord(at + 4)));
}
float4 DCLFSpanRegister(DeviceRef a_block, uint a_register)
{
	// A pass block's ref, from the record: uniform.
	return asfloat(DeviceLoadUniform(uint4, DeviceRefAdd(a_block, 16 * a_register)));
}

// A block read register by register (its members placed with packoffset): the largest constant buffer.
struct DCLFRawBlock
{
	float4 r[4096];
};

#	if defined(DCLF_D3D12_SHADOW_FRAME)
// A shadow view's blocks (FrameSource's shadow rewrite), as its layout maps them on Vulkan (ShadowLayoutRanges): PerTechnique (b0) the
// view block, VS_PerFrame (b12) its copy, any other register the zero block, by ref; SharedData (b5) and FeatureData (b6) by view.
// The register is a literal, so each folds to one push word.
DeviceRef DCLFShadowBlockRef(uint a_register)
{
	return a_register == 0 ? DCLFShadowPushViewBlocks.xy : (a_register == 12 ? DCLFShadowPushViewBlocks.zw : DCLFShadowPushArena.xy);
}
uint DCLFShadowBlockView(uint a_register) { return a_register == 5 ? DCLFShadowPushArena.z : DCLFShadowPushFeatureData.x; }
#	endif

#endif

#endif  // __DCLF_FRAME_RECORD_DEPENDENCY_HLSL__
