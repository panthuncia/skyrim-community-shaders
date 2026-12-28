#ifndef __DCLF_OBJECTS_DEPENDENCY_HLSL__
#define __DCLF_OBJECTS_DEPENDENCY_HLSL__

#include "Common/DeviceRef.hlsli"

// Drawcall Limit Fix draws its permutations indirectly. The values that differ between the objects sharing one pipeline come from a
// GPU table indexed by the draw's object index, not from per-draw constant buffers, so the PerGeometry buffer is per pipeline and a
// binding record is per (material, pipeline) pair.
//
// In a header of its own because Color.hlsli reads the emissive multiplier and is included early in Lighting.hlsl.
#if defined(DCLF_BINDLESS)

// The frame record's backings, by which a stage turns a row's device address into a ref (DCLFRefFromBacking).
#	include "Common/DCLFFrameRecord.hlsli"

// The object's structure (LightingConstants.h, BindlessObject); its placement and its shading are rows of their own
// (DCLFPlacement, DCLFShadingRow, below).
struct DCLFObjectRecord
{
	// Light Limit Fix's room index and shadow bit mask, and the alpha test reference, which an engine draw takes from constant
	// buffers (b3 and b11). Only read when DCLF_BINDLESS_DRAW is also defined. The record carries them either way, so the two builds
	// share one layout.
	int RoomIndex;
	uint DCLFRecordFlags;  // kDCLFRecord* bits, by the kind of draw
	float AlphaTestRef;
	// The specular and envmap LOD fades the pass applies (bit 4 specular, 5 envmap, 6 SSRParams.w with specular), made by the
	// draw from the frame's camera (Lighting.hlsl, DCLFFrameLighting c6-c12) while the placement's fade node has them apply
	// (DCLFLodFadeFlagsFrom).
	uint DCLFLodFades;
	// Tree animation (technique 12). Per object: under DCLF_BINDLESS the PerGeometry buffer is one
	// block for the whole pipeline, and a tree's wind amplitude and clock are its own.
	// The record's own words here carry table families' references instead: xy a water object's row (Water.hlsl), z an object
	// LOD tree shape's block in the tree LOD wind buffer (DCLFTreeLodWindStartOf).
	float4 DCLFTreeParams;
	float4 DCLFWindTimers;  // xy used; zw the tree slot and its listing's generation (DCLFTreeWind)
	// Skinning: this object's bone palette rows in DCLFPalettes (three float4 rows a bone, current palette
	// at DCLFBoneOffset, the previous frame's at DCLFPreviousBoneOffset), absolute like World.
	uint DCLFBoneOffset;
	uint DCLFPreviousBoneOffset;
	uint DCLFBoneRows;
	// The object's rows of further per-object PerGeometry values in DCLFExtras: LandBlendParams, the three rows of
	// TextureProj, then ProjectedUVParams, 2 and 3.
	uint DCLFExtraOffset;
};

// The object's shading (LightingConstants.h, BindlessShading), by the same index: the frame's (FrameValues, sampled at its start).
struct DCLFShadingRow
{
	float4 MaterialData;
	float4 EmitColor;  // emissive in xyz, the per-object w of SSRParams in w
	// Advanced Skin's SkinPerGeometry (b7): the owning actor's wetness, zero for everything else. Only read when
	// DCLF_BINDLESS_DRAW is also defined (Skin.hlsli).
	float4 SkinPerGeometry;
	uint DCLFShadingWritten;  // the CPU's (which components the pass writes)
	uint SkinMaterial;        // Advanced Skin's material table row (Skin.hlsli), 0 for the disabled profile
	uint WaterMaterial;       // the water material pool's row (DCLF Features/Water/Scene), 0 for none
	uint DCLFShadingPadding;
	// TreeParams and WindTimers (xy) for a TreeAnim property, from its tree node as the frame has it: what a member draws with
	// until TreeWindCS's entry of its tree's listing (DCLFTreeParamsOf).
	float4 DCLFShadingTreeParams;
	float4 DCLFShadingWindTimers;
	uint4 LandscapeSeamsTextures[2];  // Weight/data views and six borrowed layer views, each descriptor index + 1 in the low 20 bits (LandscapeSeams.hlsli).
};

#	include "Common/DCLFPlacement.hlsli"
#	include "SceneRenderer/FadeRows.hlsli"

#	if defined(DCLF_PULLED)
// A plain indirect draw's push data (DrawPipelines.h, kZDrawPush* and kDirectDrawPush*): pushed once per draw call, so nothing in it is a draw's
// own. The draw's sequence (its first one's buffer view ref here, indexed by the draw's instance) holds its object word, its rows'
// device addresses and its geometry's buffers' refs, which the vertex stage reads (Utility.hlsl, the shadow views; LightingVertexStages.hlsli, the
// Z-prepass). The second word pair is a device address the layout reads: the shadow views' material rows. The CPU-driven
// pipeline's direct draws (DrawPipelines.h, kDirectDrawPush*: one draw a sequence) also push the draw's object word and a flag taking
// it in place of the sequence's (DCLFSequenceObjectWord); the GPU path's draws push both 0.
#		if defined(DCLF_FOLIAGE)
// The foliage's compute stages (Lighting's, DCLF_FOLIAGE_POSE and DCLF_FOLIAGE_LIGHT; FoliagePasses.cpp fills it): their sequences are
// the foliage records, never a direct draw's.
cbuffer DCLFPushData : register(b190)
{
	uint2 DCLFSequencesAddress : packoffset(c0.x);
	uint FoliagePosedIndex : packoffset(c0.z);  // ByteAddressBuffer (RWByteAddressBuffer for the pose): the posed vertices
	uint FoliageBucket : packoffset(c0.w);      // the dispatch's main bucket
	uint FoliageTablesIndex : packoffset(c1.x);
	uint FoliageFrontCCW : packoffset(c1.y);
	uint FoliagePixelsIndex : packoffset(c1.z);
	uint FoliageIdsIndex : packoffset(c1.w);
	uint4 FoliageTargetIndices[2] : packoffset(c2);
	float2 FoliageDepthRange : packoffset(c4.x);
	uint FoliageCountsIndex : packoffset(c4.z);  // DCLF_FOLIAGE_CHECK: the main view's draw counts
	uint FoliageDepthIndex : packoffset(c5.z);
	uint FoliageViewport : packoffset(c5.w);  // the width, and the height from bit 16
};
static const uint2 DCLFVertexLayout = uint2(0, 0);
static const uint DCLFObjectWordOverride = 0;
static const uint DCLFDirectFlags = 0;
static const uint4 DCLFRowBases = uint4(0, 0, 0, 0);
static const uint2 DCLFAnimatedRows = uint2(0, 0);
static const uint2 DCLFDrawRecords = uint2(0, 0);
static const uint DCLFAnimatedRowCount = 0;
static const uint DCLFInstanceWord = 0;
#		else
cbuffer DCLFPushData : register(b190)
{
	uint2 DCLFSequencesAddress : packoffset(c0.x);
	uint2 DCLFMaterialRowsAddress : packoffset(c0.z);
	uint2 DCLFVertexLayout : packoffset(c1.x);
	uint DCLFObjectWordOverride : packoffset(c1.z);
	uint DCLFDirectFlags : packoffset(c1.w);       // bit 0: kDirectFlagObjectWord; bit 1: kDirectFlagRelativeRows; bit 2: kDirectFlagDrawRecords
	uint4 DCLFRowBases : packoffset(c2);           // kDirectFlagRelativeRows: the rows' bases' refs (xy: the pipeline rows', zw: the material rows')
	uint2 DCLFAnimatedRows : packoffset(c3.x);     // kDirectFlagRelativeRows: the frame's copy of the animated material rows' ref (null: none)
	uint2 DCLFDrawRecords : packoffset(c3.z);      // kDirectFlagDrawRecords: the frame's draw buffer's ref
	uint DCLFAnimatedRowCount : packoffset(c4.x);  // kDirectFlagRelativeRows: the rows DCLFAnimatedRows holds
#			if !defined(__spirv__) && !defined(DCLF_START_INSTANCE)
	// D3D12: SV_InstanceID does not count the draw's first instance. The plain draws' command signature writes the draw's instance
	// into this word per draw instead (DrawPipelines, kDrawPushInstance; BuildDrawsCS stores it before the draw's arguments).
	// With Shader Model 6.8 (DCLF_START_INSTANCE) the vertex stage adds SV_StartInstanceLocation instead (DCLF_START_INSTANCE_ADD).
	uint DCLFInstanceWord : packoffset(c5.w);
#			endif
};
#		endif  // DCLF_FOLIAGE

// The object word (below), set by the stage's main from the draw's sequence (the vertex stage) or its vertex stage's output
// (the pixel stage) before anything reads it.
static uint DCLFObjectWord;
#		define DCLFObjectIndex (DCLFObjectWord & 0x03FFFFFFu)
#		define DCLFLocalShadowMask ((DCLFObjectWord >> 26) & 0xFu)
#		define DCLFSunMiss ((DCLFObjectWord & 0x80000000u) != 0)
#	else
// The indirect draw's push data (DrawPipelines.h, kDrawPushWords): its sequence's bytes 4-99 (Records.h, DrawSequence), one
// Constant argument. The first four words are its rows' device addresses (the pipeline row's, then the material row's), which the
// pipeline layout consumes to resolve this draw's buffers and descriptors; then the object word and the geometry's two vertex
// buffer views (ref, size, stride), which the vertex stage pulls its attributes through (DCLF_PULLED_VERTICES:
// no DCLF pipeline has input assembly). The words after them (a pad, the rows' other blocks' addresses) only the layout reads, so they
// are not declared. No vector straddles a register, so every member sits where the words are.
cbuffer DCLFPushData : register(b190)
{
	uint2 DCLFPipelineRowAddress : packoffset(c0.x);
	uint2 DCLFMaterialRowAddress : packoffset(c0.z);
	uint DCLFObjectWord : packoffset(c1.x);
	uint3 DCLFVertexBuffer : packoffset(c1.y);  // buffer view ref, size (unread)
	uint DCLFVertexStride : packoffset(c2.x);
	uint3 DCLFStreamBuffer : packoffset(c2.y);  // slot 1: a face shape's positions, else slot 0 again
	uint DCLFStreamStride : packoffset(c3.x);
};

// The object word (Records.h): the object's index in bits 0-25; the local shadow lights BuildDrawsCS selected for the draw
// in bits 26-29 (Light Limit Fix's ShadowBitMask, whose lights are shadow mask channels 0-3); and in the top bit
// kObjectSunMiss, which BuildDrawsCS sets on a pass carrying the sun's bits whose bound meets none of this frame's cascades.
static const uint DCLFObjectIndex = DCLFObjectWord & 0x03FFFFFFu;
static const uint DCLFLocalShadowMask = (DCLFObjectWord >> 26) & 0xFu;
static const bool DCLFSunMiss = (DCLFObjectWord & 0x80000000u) != 0;
#	endif

// The object rows, by the draw's object index. A structured buffer, because a per-draw constant buffer address reads no faster on
// NVIDIA (dclf-architecture.md, "Object rows").
StructuredBuffer<DCLFObjectRecord> DCLFObjects : register(t127);
// The placement rows, by the same index (DrawPipelines.h: kPlacementBufferRegister).
StructuredBuffer<DCLFPlacement> DCLFPlacements : register(t123);
// The frame's bone palettes (DrawPipelines.h: kPaletteBufferRegister; FrameValues): a skinned object's block holds its
// current palette, then the previous frame's (DCLFBoneOffset, DCLFPreviousBoneOffset).
StructuredBuffer<float4> DCLFPalettes : register(t122);
// The per-object extras rows (DrawPipelines.h: kExtrasBufferRegister), at DCLFExtraOffset.
StructuredBuffer<float4> DCLFExtras : register(t126);
// The frame's shading rows (DrawPipelines.h: kShadingBufferRegister; FrameValues), by the object index: both stages (the vertex stage's
// for a tree's wind until its entry).
StructuredBuffer<DCLFShadingRow> DCLFShading : register(t121);
// The trees' wind (TreeWindCS.hlsl): three rows an entry, TreeParams, WindTimers and the
// listing's generation (x), the
// nodeless entry first and tree slot s at entry s + 1, as the compute queue made them the frame before (it writes this
// frame's into the other buffer). An entry is the object's only for the tree listing its record names (DCLFWindTimers.zw:
// the tree slot and that listing's generation, never 0); otherwise the record's own values, those it joined with, are drawn.
StructuredBuffer<float4> DCLFTreeWind : register(t124);

// Runs a_statement with drawInstance set to a_instance, for the lanes of one draw at a time, so that the draw's rows, statics and object
// are the draw's (scalar), not each lane's. a_statement is an assignment from the stage's one function.
// The loop takes at most the largest wave's lanes of passes. On the last, every lane still waiting takes its own draw, unkeyed, rather
// than loop until the device is lost (a miscompiled exit). There is one call site: a second inlined copy of the stage makes the pass many
// times slower on NVIDIA D3D12. The exit is one unsigned compare: an `||` of equalities around it miscompiles on AMD RDNA2.
#	define DCLF_MAX_WAVE_LANES 64u
#	define DCLF_FOR_EACH_DRAW(a_instance, a_statement)                                                  \
		[loop] for (uint pass = 0; pass < DCLF_MAX_WAVE_LANES; ++pass)                                   \
		{                                                                                                \
			const uint firstInstance = WaveReadLaneFirst(a_instance);                                    \
			[branch] if (min(firstInstance ^ a_instance, DCLF_MAX_WAVE_LANES - 1u - pass) == 0u)         \
			{                                                                                            \
				const uint drawInstance = pass == DCLF_MAX_WAVE_LANES - 1u ? a_instance : firstInstance; \
				a_statement;                                                                             \
				break;                                                                                   \
			}                                                                                            \
		}

#	if defined(DCLF_PULLED) || defined(DCLF_PULLED_VERTICES)
// Every DCLF vertex stage pulls its attributes (no DCLF pipeline has input assembly): the pulled builds (DCLF_PULLED) through
// their sequence, the CPU pipeline's pushed draws' (DCLF_PULLED_VERTICES) through their push data. The decoders (DCLFDrawVertexLayout,
// DCLFStream, DCLFAttribute, DCLFPull*) are their own header's, which binds nothing.
#		include "Common/DCLFVertexPull.hlsli"
#		if defined(DCLF_PULLED)
// A pulled draw's own (its vertex stage reads them from its sequence, DCLF_PULLED above).
static const uint kDCLFSequenceStride = 136;  // Mirrors sizeof(DrawSequence). BuildDrawsCS's DrawSequence

// A pulled draw's sequence, by its instance: the vertex stage's SV_InstanceID, or the pixel stage's flat copy of it.
// An indirect run's draw (kDirectFlagDrawRecords; Direct/Recorder.h, IndirectDraw): its instance names its record in the frame's draw
// buffer, which holds its sequence's index and its object word (DCLFSequenceObjectWord, after this). A record's bytes before its
// draw differ (DrawPipelinesRhi.h, IndirectDrawPrefix), so the ref names the first record's draw and the stride is a define.
#			if !defined(DCLF_DRAW_RECORD_STRIDE)
#				define DCLF_DRAW_RECORD_STRIDE 32
#			endif
static uint DCLFDrawRecordWord;
DeviceRef DCLFDrawSequence(uint a_instance)
{
#			if !defined(__spirv__) && !defined(DCLF_START_INSTANCE)
	a_instance += DCLFInstanceWord;  // D3D12: the draw's instance from its push word (DCLFPushData)
#			endif
#			if defined(VSHADER) && defined(DCLF_VERTEX_WAVE_ONE_DRAW)
	// Says that the wave's lanes are one draw's (ShaderPrograms.cpp), so the compiler reads the draw's rows once a wave, not once a vertex.
	a_instance = WaveReadLaneFirst(a_instance);
#			endif
	if ((DCLFDirectFlags & 4u) != 0) {
		const uint2 record = DeviceLoad(uint2, DeviceRefAdd(DCLFDrawRecords, a_instance * DCLF_DRAW_RECORD_STRIDE + 20), 4);
		DCLFDrawRecordWord = record.y;
		return DeviceRefAdd(DCLFSequencesAddress, record.x * kDCLFSequenceStride);
	}
	return DeviceRefAdd(DCLFSequencesAddress, a_instance * kDCLFSequenceStride);
}
// A pulled draw's object word (DrawSequence::objectIndex, byte 20): a direct draw's pushed one (its per-frame bits the CPU's; the
// resident sequence's are 0), else its sequence's.
uint DCLFSequenceObjectWord(DeviceRef a_sequence)
{
	if ((DCLFDirectFlags & 4u) != 0)
		return DCLFDrawRecordWord;
	return (DCLFDirectFlags & 1u) != 0 ? DCLFObjectWordOverride : DeviceLoad(uint, DeviceRefAdd(a_sequence, 20));
}

// A pulled draw's vertex stream (DrawSequence's two vertex buffer views at bytes 24 and 40: ref, size, stride).
DCLFStream DCLFSequenceStream(DeviceRef a_sequence, uint a_stream)
{
	const uint4 view = DeviceLoad(uint4, DeviceRefAdd(a_sequence, 24 + a_stream * 16));
	DCLFStream stream;
	stream.address = view.xy;
	stream.stride = view.w;
	return stream;
}

// A pulled draw's rows as refs (xy the pipeline row's, zw the material row's), from DrawSequence bytes 4-19: the pipeline row's device
// address, then the material row's, which the frame record's backings turn into refs (DCLFRefFromBacking, DCLFMaterialRowRef). A
// direct draw with kDirectFlagRelativeRows holds offsets from the rows' bases its list pushes (DCLFRowBases, refs): the CPU pipeline's
// resident sequences then outlive the payload's row versions (Snapshot/SceneLists). The GPU path's draws push 0 and hold addresses.
uint4 DCLFSequenceRows(DeviceRef a_sequence)
{
	const uint4 rows = DeviceLoad(uint4, DeviceRefAdd(a_sequence, 4));
	if ((DCLFDirectFlags & 2u) != 0) {
		// An offset is under 4 GiB: its low word.
		const DeviceRef pipelineRow = DeviceRefAdd(DCLFRowBases.xy, rows.x);
		DeviceRef materialRow = DeviceRefAdd(DCLFRowBases.zw, rows.z);
		// A row a frame patch writes (its header's animatedRow, MaterialRowHeader word 0 at byte 768) is drawn from its row of the
		// frame's copy, as BuildDrawsCS's MaterialRowAddress points the GPU path's draws (kMaterialRowBytes 1024 a row). A row past
		// the copy's count has no copy this frame and draws the installed row. The no-row value 0xFFFFFFFF is past every count, and a
		// null copy pushes count 0, so one unsigned compare covers all three.
		const uint animatedRow = DeviceLoad(uint, DeviceRefAdd(materialRow, 768), 4);
		if (animatedRow < DCLFAnimatedRowCount)
			materialRow = DeviceRefAdd(DCLFAnimatedRows, animatedRow * 1024);
		return uint4(pipelineRow, materialRow);
	}
	return uint4(DCLFRefFromBacking(kDCLFBackingPipelineRows, rows.xy), DCLFMaterialRowRef(rows.zw));
}
// A shadow sequence's: its key slot's vertex layout (no address), then its material row's ref (relative as DCLFSequenceRows', else a
// device address into the shadow rows).
uint4 DCLFSequenceShadowRows(DeviceRef a_sequence)
{
	const uint4 rows = DeviceLoad(uint4, DeviceRefAdd(a_sequence, 4));
	const DeviceRef materialRow = (DCLFDirectFlags & 2u) != 0 ? DeviceRefAdd(DCLFRowBases.zw, rows.z) : DCLFRefFromBacking(kDCLFBackingShadowRows, rows.zw);
	return uint4(rows.xy, materialRow);
}
#		endif

#		if defined(DCLF_PULLED_VERTICES)
// The draw's vertex layout, from its pipeline row (DrawPipelines.h, PipelineRowHeader::vertexLayout, at kPipelineRowHeader + 56;
// DCLFPipelineVertexLayout's read in a pulled build), whose device address is the draw's push data's.
uint2 DCLFPushedVertexLayout()
{
	return DeviceLoad(uint2, DeviceRefAdd(DCLFRefFromBacking(kDCLFBackingPipelineRows, DCLFPipelineRowAddress), 1536 + 56), 8);
}
#		endif
#	endif  // DCLF_PULLED || DCLF_PULLED_VERTICES

#	if defined(DCLF_BOUND_ROWS)
// Lighting's colour pixel stage where each draw binds its rows as constant buffers (Backend::BoundDrawRows): the draw's command
// signature sets them, so the stage reads them without the draw's instance or a heap index. The two rows are types whose value
// is unused. They pick the accessors' overloads, as the raw reads' refs do, and differ in shape because HLSL converts between equal ones.
cbuffer DCLFBoundPipelineRow : register(b0, space12)
{
	uint4 DCLFPipelineRowWords[128];  // kPipelineRowBytes
};
cbuffer DCLFBoundMaterialRow : register(b1, space12)
{
	uint4 DCLFMaterialRowWords[64];  // kMaterialRowBytes
};
struct DCLFPipelineRow
{
	uint unused;
};
struct DCLFMaterialRow
{
	uint2 unused;
};
static const DCLFPipelineRow DCLFPipelineRowAddress = { 0 };
static const DCLFMaterialRow DCLFMaterialRowAddress = { 0, 0 };
// A constant buffer's vector of n words is in one register, as HLSL packs a block.
#		define DCLF_BOUND_ROW_ACCESSORS(a_type, a_words)                                                                                             \
			uint DCLFRowUint(a_type a_row, uint a_offset) { return a_words[a_offset >> 4][(a_offset >> 2) & 3]; }                                     \
			uint3 DCLFRowUint3(a_type a_row, uint a_offset) { return (a_offset & 4) != 0 ? a_words[a_offset >> 4].yzw : a_words[a_offset >> 4].xyz; } \
			float DCLFRowFloat(a_type a_row, uint a_offset) { return asfloat(DCLFRowUint(a_row, a_offset)); }                                         \
			float2 DCLFRowFloat2(a_type a_row, uint a_offset)                                                                                         \
			{                                                                                                                                         \
				const uint4 words = a_words[a_offset >> 4];                                                                                           \
				return asfloat((a_offset & 8) != 0 ? words.zw : (a_offset & 4) != 0 ? words.yz :                                                      \
																					  words.xy);                                                      \
			}                                                                                                                                         \
			float3 DCLFRowFloat3(a_type a_row, uint a_offset) { return asfloat(DCLFRowUint3(a_row, a_offset)); }                                      \
			float4 DCLFRowFloat4(a_type a_row, uint a_offset) { return asfloat(a_words[a_offset >> 4]); }
DCLF_BOUND_ROW_ACCESSORS(DCLFPipelineRow, DCLFPipelineRowWords)
DCLF_BOUND_ROW_ACCESSORS(DCLFMaterialRow, DCLFMaterialRowWords)
#	endif

#	if defined(DCLF_PULLED)
// The draw's rows (DrawPipelines.h, kMaterialRow*, kPipelineRow*), for a pulled Lighting stage: the material row's PerMaterial
// block (b1), textures and samplers, and the pipeline row's PerTechnique (b0), PerGeometry template (b2) and permutation (b4)
// blocks and its shadow mask (t14, s14), which a pushed draw's layout maps from the rows' addresses in the
// draw's push data. A pulled build reads them itself, from the rows its sequence names (ShaderPrograms.cpp,
// PulledLightingSource, which turns Lighting.hlsl's declarations of them into these reads; Permutation.hlsli, DCLF_PULLED_ROWS).
// The material row's ref, as a type of its own so that its loads differ from the other refs' (DCLFMaterialBuffer).
#		if !defined(DCLF_BOUND_ROWS)
struct DCLFMaterialRow
{
	DeviceRef ref;
};
#			define DCLFPipelineRow DeviceRef
static DCLFMaterialRow DCLFMaterialRowAddress;
static DeviceRef DCLFPipelineRowAddress;  // a ref
// A material row is in one of two buffers: the installed rows, or the frame's copy of the animated ones (DCLFSequenceRows). A wave
// can hold lanes of draws of both, so the buffer's index is non-uniform, even where DEVICE_REF_ASSUME_UNIFORM makes other refs
// uniform. A stage that shades one draw of the wave at a time defines DCLF_KEYED_DRAWS or DCLF_KEYED_MATERIAL_ROWS.
ByteAddressBuffer DCLFMaterialBuffer(DCLFMaterialRow a_row)
{
#			if defined(DCLF_KEYED_DRAWS) || defined(DCLF_KEYED_MATERIAL_ROWS)
	return DeviceRefBuffer(a_row.ref);
#			else
	return ResourceDescriptorHeap[NonUniformResourceIndex(a_row.ref.x)];
#			endif
}
#			define DCLFMaterialLoad(T, a_row, a_offset) DCLFMaterialBuffer(a_row).Load<T>((a_row).ref.y + (a_offset))
float4 DCLFRowFloat4(DeviceRef a_row, uint a_offset) { return asfloat(DeviceLoad(uint4, DeviceRefAdd(a_row, a_offset), 4)); }
float3 DCLFRowFloat3(DeviceRef a_row, uint a_offset) { return asfloat(DeviceLoad(uint3, DeviceRefAdd(a_row, a_offset), 4)); }
float2 DCLFRowFloat2(DeviceRef a_row, uint a_offset) { return asfloat(DeviceLoad(uint2, DeviceRefAdd(a_row, a_offset), 4)); }
float DCLFRowFloat(DeviceRef a_row, uint a_offset) { return asfloat(DeviceLoad(uint, DeviceRefAdd(a_row, a_offset), 4)); }
uint DCLFRowUint(DeviceRef a_row, uint a_offset) { return DeviceLoad(uint, DeviceRefAdd(a_row, a_offset), 4); }
float4 DCLFRowFloat4(DCLFMaterialRow a_row, uint a_offset) { return asfloat(DCLFMaterialLoad(uint4, a_row, a_offset)); }
float3 DCLFRowFloat3(DCLFMaterialRow a_row, uint a_offset) { return asfloat(DCLFMaterialLoad(uint3, a_row, a_offset)); }
float2 DCLFRowFloat2(DCLFMaterialRow a_row, uint a_offset) { return asfloat(DCLFMaterialLoad(uint2, a_row, a_offset)); }
float DCLFRowFloat(DCLFMaterialRow a_row, uint a_offset) { return asfloat(DCLFMaterialLoad(uint, a_row, a_offset)); }
uint DCLFRowUint(DCLFMaterialRow a_row, uint a_offset) { return DCLFMaterialLoad(uint, a_row, a_offset); }
uint3 DCLFRowUint3(DCLFMaterialRow a_row, uint a_offset) { return DCLFMaterialLoad(uint3, a_row, a_offset); }
#		endif
static const uint kDCLFMaterialRowHeader = 768;   // Mirrors kMaterialRowHeader
static const uint kDCLFPipelineRowHeader = 1536;  // Mirrors kPipelineRowHeader
static const uint kDCLFPermutationBlock = 1280;   // Mirrors kPipelineRowPermutation. One block, both stages
// The reflection view's bit in a view's bits (Features/Reflection/Reflection.h, kViewReflection; the frame lighting block's c14.x).
static const uint kDCLFViewReflection = 1u << 7;  // Mirrors Reflection::kViewReflection
#		if defined(VSHADER)
static const uint kDCLFMaterialBlock = 0;    // Mirrors kMaterialRowVS
static const uint kDCLFTechniqueBlock = 0;   // Mirrors kPipelineRowTechniqueVS
static const uint kDCLFGeometryBlock = 512;  // Mirrors kPipelineRowGeometryVS
#		else
static const uint kDCLFMaterialBlock = 256;   // Mirrors kMaterialRowPS
static const uint kDCLFTechniqueBlock = 256;  // Mirrors kPipelineRowTechniquePS
static const uint kDCLFGeometryBlock = 768;   // Mirrors kPipelineRowGeometryPS
#		endif
#		if defined(DCLF_DEPTH_TEX) && defined(PSHADER)
// The Z-prepass's alpha-tested pixel stage (DCLF_DEPTH_TEX): the diffuse texture's and sampler's heap indices, which its vertex stage
// read from the material row and passes as a flat attribute. Its sample then does not wait on the row's loads.
static uint2 DCLFDepthTexIndices;
#		endif
// How a material texture's or sampler's heap index is marked: non-uniform, as a wave can hold lanes of several draws, unless the stage
// shades one draw of the wave at a time (DCLF_KEYED_DRAWS, ShaderPrograms.cpp).
#		if defined(DCLF_KEYED_DRAWS)
#			define DCLF_ROW_INDEX(a_index) (a_index)
#		else
#			define DCLF_ROW_INDEX(a_index) NonUniformResourceIndex(a_index)
#		endif
uint DCLFMaterialTextureIndex(uint a_register)
{
#		if defined(DCLF_DEPTH_TEX) && defined(PSHADER)
	if (a_register == 0)
		return DCLFDepthTexIndices.x;
#		endif
	// MaterialRowHeader: four words (the animated row, reserved), textures[16], samplers[16], features (TruePBR's t80-t91: Manifest.cpp).
	const uint slot = a_register >= 80 ? 32 + (a_register - 80) : a_register;
	return DCLFRowUint(DCLFMaterialRowAddress, kDCLFMaterialRowHeader + 16 + 4 * slot);
}
uint DCLFMaterialSamplerIndex(uint a_register)
{
#		if defined(DCLF_DEPTH_TEX) && defined(PSHADER)
	if (a_register == 0)
		return DCLFDepthTexIndices.y;
#		endif
	return DCLFRowUint(DCLFMaterialRowAddress, kDCLFMaterialRowHeader + 80 + 4 * a_register);
}
#		if defined(DCLF_FOLIAGE_LIGHT)
// FoliageFeature.cpp's SamplerTable: five rows of an engine sampler's index and, from bit 16, that of its twin with the frame's mip bias;
// then the bias the twins leave out, as a scale of the gradients.
StructuredBuffer<uint4> FoliageSamplers : register(t44);
uint FoliageBiasedSampler(uint a_index)
{
	uint biased = 0;
	[unroll] for (uint row = 0; row < 5; ++row)
	{
		const uint4 twins = FoliageSamplers[row];
		const uint4 found = (twins >> 16) * uint4((twins & 0xFFFFu) == a_index);
		biased |= found.x | found.y | found.z | found.w;
	}
	return biased;
}
float FoliageGradientScale() { return asfloat(FoliageSamplers[5].x); }
#		endif
// PipelineRowHeader: six reserved addresses, the shadow mask's texture and sampler, the vertex layout.
uint DCLFPipelineTextureIndex() { return DCLFRowUint(DCLFPipelineRowAddress, kDCLFPipelineRowHeader + 48); }
uint DCLFPipelineSamplerIndex() { return DCLFRowUint(DCLFPipelineRowAddress, kDCLFPipelineRowHeader + 52); }
#		if !defined(DCLF_BOUND_ROWS)
uint2 DCLFPipelineVertexLayout() { return DeviceLoad(uint2, DeviceRefAdd(DCLFPipelineRowAddress, kDCLFPipelineRowHeader + 56), 8); }
#		endif
// The permutation block's runtime descriptors (Permutation::VertexShaderDescriptor, PixelShaderDescriptor). DCLF compiles a pulled
// stage for its pipeline key's values (ShaderPrograms.cpp, DCLF_RUNTIME_VS_DESCRIPTOR and DCLF_RUNTIME_PS_DESCRIPTOR), so the
// compiler folds the permutation branches away. Without the define, the stage reads the pipeline row's word.
uint DCLFPermutationVertexDescriptor()
{
#		if defined(DCLF_RUNTIME_VS_DESCRIPTOR)
	return DCLF_RUNTIME_VS_DESCRIPTOR;
#		else
	return DCLFRowUint(DCLFPipelineRowAddress, kDCLFPermutationBlock);
#		endif
}
uint DCLFPermutationPixelDescriptor()
{
#		if defined(DCLF_RUNTIME_PS_DESCRIPTOR)
	return DCLF_RUNTIME_PS_DESCRIPTOR;
#		else
	return DCLFRowUint(DCLFPipelineRowAddress, kDCLFPermutationBlock + 4);
#		endif
}
// A row_major matrix: a register per row.
float3x4 DCLFRowFloat3x4(DCLFPipelineRow a_row, uint a_offset)
{
	return float3x4(DCLFRowFloat4(a_row, a_offset), DCLFRowFloat4(a_row, a_offset + 16), DCLFRowFloat4(a_row, a_offset + 32));
}
float4x4 DCLFRowFloat4x4(DCLFPipelineRow a_row, uint a_offset)
{
	return float4x4(DCLFRowFloat4(a_row, a_offset), DCLFRowFloat4(a_row, a_offset + 16), DCLFRowFloat4(a_row, a_offset + 32), DCLFRowFloat4(a_row, a_offset + 48));
}
float3x3 DCLFRowFloat3x3(DCLFPipelineRow a_row, uint a_offset)
{
	return float3x3(DCLFRowFloat3(a_row, a_offset), DCLFRowFloat3(a_row, a_offset + 16), DCLFRowFloat3(a_row, a_offset + 32));
}
float3x4 DCLFRowFloat3x4(DCLFMaterialRow a_row, uint a_offset)
{
	return float3x4(DCLFRowFloat4(a_row, a_offset), DCLFRowFloat4(a_row, a_offset + 16), DCLFRowFloat4(a_row, a_offset + 32));
}
float4x4 DCLFRowFloat4x4(DCLFMaterialRow a_row, uint a_offset)
{
	return float4x4(DCLFRowFloat4(a_row, a_offset), DCLFRowFloat4(a_row, a_offset + 16), DCLFRowFloat4(a_row, a_offset + 32), DCLFRowFloat4(a_row, a_offset + 48));
}
float3x3 DCLFRowFloat3x3(DCLFMaterialRow a_row, uint a_offset)
{
	return float3x3(DCLFRowFloat3(a_row, a_offset), DCLFRowFloat3(a_row, a_offset + 16), DCLFRowFloat3(a_row, a_offset + 32));
}
#	endif                                          // DCLF_PULLED
static const uint kDCLFNodelessTree = 0xFFFFFFFEu;  // Mirrors TreeWind::kNodelessTree

// The draw's LOD fade word (LightingDescriptors.h): its fade node's LOD type (bits 0-3) and the fades its pass applies, while
// the node has them apply; 0 when nothing fades and MaterialData's fades are the property's.
uint DCLFLodFadeFlagsFrom(StructuredBuffer<DCLFObjectRecord> a_objects, StructuredBuffer<DCLFPlacement> a_placements, uint a_object)
{
	const uint fades = a_objects[a_object].DCLFLodFades;
	const float node = a_placements[a_object].LodFadeNode.w;
	const uint word = uint(max(node, 0.0f));
	const uint apply = uint(node >= 0.0f) * uint((word & (kLodFadeHeld | kLodFadeNodeless)) == 0u);
	return fades != 0 && apply != 0 ? fades | (word & 0xFu) : 0u;
}

bool DCLFTreeWindEntry(uint a_object, out uint a_entry)
{
	const float4 joined = DCLFObjects[a_object].DCLFWindTimers;
	const uint slot = asuint(joined.z);
	a_entry = slot == kDCLFNodelessTree ? 0u : slot + 1u;
	return asuint(joined.w) != 0u && asuint(DCLFTreeWind[a_entry * 3u + 2u].x) == asuint(joined.w);
}

// Tree Wind's object LOD tree shapes (Features/TreeWind/TreeLodWind.cpp, kLodRecordWord): the record's word 6 is the shape's first
// row in the tree LOD wind buffer (Lighting.hlsl, DCLFTreeLodWind at t99), 0 for every other object.
uint DCLFTreeLodWindStartOf(uint a_object)
{
	return asuint(DCLFObjects[a_object].DCLFTreeParams.z);
}

float4 DCLFTreeParamsOf(uint a_object)
{
	uint entry;
	return DCLFTreeWindEntry(a_object, entry) ? DCLFTreeWind[entry * 3u] : DCLFShading[a_object].DCLFShadingTreeParams;
}

float2 DCLFWindTimersOf(uint a_object)
{
	uint entry;
	return DCLFTreeWindEntry(a_object, entry) ? DCLFTreeWind[entry * 3u + 1u].xy : DCLFShading[a_object].DCLFShadingWindTimers.xy;
}

// A decal's draw (LightingConstants.h, kRecordDecalNudge: bit 8): its clip position moved toward the eye by kDCLFDecalDepthNudge of the
// depth range, on top of the engine's decal depth bias, which is pipeline state and covers grazing views with its slope term. Where the
// engine's bias is none (interiors' modes 7 and 11) the decal sits on its host by an exact depth tie, which DCLF's two vertex
// modules (the host's pulled Z-prepass, the decal's colour draw) do not keep to the bit. 2^-20: 16 steps of a D24 depth.
// That is too little up close and far from the origin, where a decal and its host can sit several float steps apart: each loses up to
// 1.5 steps, so a pair can differ by 4 once each is rounded. The nudge is at least that
// distance, in world units, along the view. Depth is about 1 - near / w, so a distance d is near * d / w of clip z. a_near is the view's
// near plane.
static const uint kDCLFRecordDecalNudge = 1u << 8;  // Mirrors kRecordDecalNudge

// The other bits of DCLFRecordFlags. A bit's meaning is its kind of draw's: a refraction draw has kDCLFRefraction* in bits 2 to 7.
static const uint kDCLFRecordBeastRace = 1u << 0;          // Mirrors kRecordBeastRace. Subsurface Scattering's, per actor
static const uint kDCLFRecordAlphaBlended = 1u << 1;       // Mirrors kRecordAlphaBlended
static const uint kDCLFRecordMeshVariation = 1u << 3;      // Mirrors kRecordMeshVariation. Terrain Variation's
static const uint kDCLFRecordNoGroundBlend = 1u << 4;      // Mirrors kRecordNoGroundBlend. Extended Materials'
static const uint kDCLFRecordSuppressEmittance = 1u << 3;  // Mirrors kRecordEffectSuppressEmittance. An effect draw's
static const float kDCLFDecalDepthNudge = 1.0 / 1048576.0;
static const float kDCLFDecalFloatSteps = 4.0;
float4 DCLFDecalNudged(float4 a_position, uint a_object, float a_near)
{
	if (!(DCLFObjects[a_object].DCLFRecordFlags & kDCLFRecordDecalNudge))
		return a_position;
	const DCLFPlacement placement = DCLFPlacements[a_object];
	const float largest = max(abs(placement.World[0].w), max(abs(placement.World[1].w), abs(placement.World[2].w)));
	// The float step at that size: its exponent alone, less the 23 mantissa bits.
	const float floatStep = asfloat(asuint(largest) & 0x7F800000u) / 8388608.0;
	precise float offset = max(kDCLFDecalDepthNudge * a_position.w, a_near * kDCLFDecalFloatSteps * floatStep / max(a_position.w, a_near));
	precise float4 position = a_position;
	position.z -= offset;
	return position;
}

// The world bound radius of an object (Community Shaders' EffectRadius: the geometry's world bound radius).
float DCLFWorldBoundRadius(uint a_object) { return DCLFPlacements[a_object].Bound.w; }

// What GetRenderPasses and SetupGeometry put on a pass's alpha (MaterialData.z): the property's alpha times its fade node's
// currentFade, and for a LOD cross-fade's copy (the draw's object word bit 30: BuildDrawsCS, kObjectCrossfadeCopy) the
// cross-fade factor (+0x14C) instead. Read from the object's fade root (DCLFRecordFlags bits 9-31, its slot + 1) in
// FadeStateCS's state, else (a generation it has not updated yet) its seed, else its row's, read as 0 when no fade update has
// reached the node (FadeUnreached); 1 without a root, or with a row the frame does not hold (generation 0: none bound, or freed).
float DCLFAlphaFadeFrom(StructuredBuffer<DCLFObjectRecord> a_objects, StructuredBuffer<FadeRootStatic> a_roots, StructuredBuffer<FadeNodeState> a_states,
	StructuredBuffer<FadeRootStatic> a_seeds, uint a_object, bool a_copy)
{
	const uint root = a_objects[a_object].DCLFRecordFlags >> 9;
	if (root == 0)
		return 1;
	const FadeRootStatic row = a_roots[root - 1];
	if (row.Generation == 0)
		return 1;
	FadeNodeState state = a_states[root - 1];
	if (state.Generation != row.Generation) {
		state = row.Initial;
		uint seeds, stride;
		a_seeds.GetDimensions(seeds, stride);
		const uint at = FadeSeedRow(root - 1, row.Bits);
		if (at < seeds && a_seeds[at].Generation == row.Generation)
			state = a_seeds[at].Initial;
		else if (FadeUnreached(state.CurrentFade, state.Flags))
			state.CurrentFade = 0;
	}
	return a_copy ? state.Blend : state.CurrentFade;
}

// The frame's LOD fade inputs (LightingDescriptors.h, LodFadeFrame; Lighting.hlsl's DCLFFrameLighting c6-c13): what BSFadeNode::OnVisible's
// fade value and GetRenderPasses' fade read. One a frame (FrameGlobals), the main camera's in every view.
struct DCLFLodFadeFrameData
{
	float4 Eye;          // the main camera's world position, its lodAdjust in w
	float4 Thresholds;   // specular start and end, envmap start and end
	float4 Metric;       // metric scale, default scale, the override metric, 1 when overridden
	float4 Divisors[4];  // per LOD type
	float4 State;        // x: 1 when the engine updates the metric at all (else the property's fades stand)
	uint4 ViewBits;      // unread: the view's bits (FrameSlots.h, kViewBitsPixelFrameOffset)
	float4 Decals;       // the decals' start and end (LodFade.h, DecalFadeFrame)
};
// The fade node's LOD metric under the frame's camera (AE 105506's +0x144): the distance to its bound centre, scaled by
// lodAdjust over its LOD type's divisor (the default scale when that is not positive), times the metric scale.
float DCLFLodMetric(DCLFLodFadeFrameData a_frame, float3 a_node, uint a_type)
{
	if (a_frame.Metric.w != 0)
		return a_frame.Metric.z;
	const float divisor = a_frame.Divisors[a_type >> 2][a_type & 3];
	const float scale = divisor > 0 ? a_frame.Eye.w / divisor : a_frame.Metric.y;
	return length(a_node - a_frame.Eye.xyz) * scale * a_frame.Metric.x;
}
// GetRenderPasses' fade at a metric (AE 105554): 1 up to the start, 0 past the end, where the engine drops the feature.
float DCLFLodFadeAt(float a_metric, float a_start, float a_end)
{
	if (a_end < a_metric)
		return 0;
	if (a_metric <= a_start)
		return 1;
	return saturate((a_metric - a_end) / (a_start - a_end));
}

// What GetRenderPasses multiplies a decal's alpha by (LodFade.h, DecalLodFade): the fade at its fade node's metric, or without a fade
// node at a metric of the distance to its own bound (AE 254670: 1 / 30000 a unit). 1 for what does not fade as a decal.
static const float kDCLFDecalBoundMetric = 1.0 / 30000.0;  // Mirrors kDecalBoundMetric
float DCLFDecalLodFade(DCLFLodFadeFrameData a_frame, float4 a_node, float4 a_bound)
{
	const uint word = uint(max(a_node.w, 0.0f));
	if ((word & kLodFadeDecal) == 0u)
		return 1;
	float metric = 0;
	if ((word & kLodFadeNodeless) != 0u)
		metric = saturate((length(a_bound.xyz - a_frame.Eye.xyz) - a_bound.w) * kDCLFDecalBoundMetric);
	else if (a_frame.State.x != 0)
		metric = DCLFLodMetric(a_frame, a_node.xyz, word & 0xFu);
	else
		return 1;
	return DCLFLodFadeAt(metric, a_frame.Decals.x, a_frame.Decals.y);
}

// An object's pixel-stage values for the frame (Features/Fades' PixelRowsCS, once a frame first in the depth segment; the pixel stages'
// DCLFPixelObjects, t116): what Lighting.hlsl's pixel stages computed per pixel from the object's rows, its LOD fade and its fade root,
// which are the draw's. MaterialData with the LOD fades and the alpha fade applied (z: the alpha with currentFade), EmitColor with
// SSRParams.w (only its w is per object), a LOD cross-fade copy's alpha (z with the cross-fade factor) and the alpha test's reference.
struct DCLFPixelObjectRow
{
	float4 MaterialData;
	float4 EmitColorSSR;
	float CopyAlpha;
	float AlphaTestRef;
	float2 Padding;
};
DCLFPixelObjectRow DCLFPixelObjectRowOf(StructuredBuffer<DCLFObjectRecord> a_objects, StructuredBuffer<DCLFShadingRow> a_shading,
	StructuredBuffer<DCLFPlacement> a_placements, StructuredBuffer<FadeRootStatic> a_roots, StructuredBuffer<FadeNodeState> a_states,
	StructuredBuffer<FadeRootStatic> a_seeds, DCLFLodFadeFrameData a_frame, uint a_object)
{
	const DCLFShadingRow shading = a_shading[a_object];
	const uint fades = a_frame.State.x != 0 ? DCLFLodFadeFlagsFrom(a_objects, a_placements, a_object) : 0u;
	const float metric = fades ? DCLFLodMetric(a_frame, a_placements[a_object].LodFadeNode.xyz, fades & 0xF) : 0;
	const float specular = DCLFLodFadeAt(metric, a_frame.Thresholds.x, a_frame.Thresholds.y);
	DCLFPixelObjectRow row;
	row.MaterialData.x = (fades & (1u << 5)) ? DCLFLodFadeAt(metric, a_frame.Thresholds.z, a_frame.Thresholds.w) : shading.MaterialData.x;
	row.MaterialData.y = (fades & (1u << 4)) ? specular : shading.MaterialData.y;
	row.MaterialData.z = shading.MaterialData.z * DCLFAlphaFadeFrom(a_objects, a_roots, a_states, a_seeds, a_object, false) *
	                     DCLFDecalLodFade(a_frame, a_placements[a_object].LodFadeNode, a_placements[a_object].Bound);
	row.MaterialData.w = shading.MaterialData.w;
	row.EmitColorSSR = float4(shading.EmitColor.xyz, (fades & (1u << 4)) ? ((fades & (1u << 6)) ? specular : 0) : shading.EmitColor.w);
	row.CopyAlpha = shading.MaterialData.z * DCLFAlphaFadeFrom(a_objects, a_roots, a_states, a_seeds, a_object, true);
	// The engine's reference is the threshold times the property's alpha, which carries the fade (AE 108317: int(threshold * alpha)
	// / 255), so a fading cut-out keeps its shape while its alpha drops.
	row.AlphaTestRef = floor(round(a_objects[a_object].AlphaTestRef * 255.0) * row.MaterialData.z) / 255.0;
	row.Padding = 0;
	return row;
}

#	if defined(PSHADER)
// The pixel stages' (Effect.hlsl's PropertyColor.w; Lighting.hlsl's through DCLFPixelObjects): the vertex stages bind no t116-t120.
// The frame record's t120 and t119 (DrawPipelines.h, kFadeStatesRegister, kFadeRootsRegister): the states the frame's builds read,
// and the roots' static rows.
StructuredBuffer<FadeNodeState> DCLFFadeStates : register(t120);
StructuredBuffer<FadeRootStatic> DCLFFadeRoots : register(t119);
// The fade roots' seeds (Features/Fades' "fade-seeds" pool, two rows a root slot: FadeSeedRow): a root's state, the node as the frame's
// start had it, until FadeStateCS's first update of its generation reaches t120 (BuildDrawsCS's SeedState). Unbound: none.
StructuredBuffer<FadeRootStatic> DCLFFadeSeeds : register(t117);
float DCLFAlphaFade(uint a_object, bool a_copy)
{
	return DCLFAlphaFadeFrom(DCLFObjects, DCLFFadeRoots, DCLFFadeStates, DCLFFadeSeeds, a_object, a_copy);
}
// The frame's object rows (DCLFPixelObjectRow; DrawPipelines.h, kPixelObjectsRegister): a frame binding of Features/Fades' pool.
StructuredBuffer<DCLFPixelObjectRow> DCLFPixelObjects : register(t116);
#	endif  // PSHADER

#endif  // DCLF_BINDLESS
#endif  // __DCLF_OBJECTS_DEPENDENCY_HLSL__
