#ifndef SCENERENDERER_LIGHTINGVERTEXSTAGES_HLSLI
#define SCENERENDERER_LIGHTINGVERTEXSTAGES_HLSLI

// Lighting.hlsl's vertex entry points, around its DCLFShade.

// Drawcall Limit Fix's draws have no input assembly: every vertex stage loads its vertex's attributes itself, decoded as the
// engine's input layout for the draw's vertex layout has them (VertexInput.cpp, BuildVertexElements; DCLFDrawVertexLayout, set
// first), then shades them as the input assembler's (DCLFShade). One function for the Z-prepass's build and the colour pass's, so
// the two compute the same positions (the colour pass tests EQUAL against the prepass's depth). The draw is indexed from the index
// pool (IndexPool) with no vertex offset, so a_index is the geometry's own vertex index.
// The attributes read here must match the mask the pipelines check the geometry's layout against (ShaderPrograms.cpp,
// VertexAttributesOf: Lighting's), or a pipeline is built for a layout that lacks one and draws its defaults.
VS_INPUT DCLFPulledInput(uint a_index, DCLFStream a_first, DCLFStream a_second)
{
	DCLFStreamsAt(a_index, a_first, a_second);
	VS_INPUT input;
	input.Position = DCLFPullPosition(a_first, a_second);
	input.TexCoord0 = DCLFPullHalf2(1, a_first, a_second);
#if !defined(MODELSPACENORMALS)
	input.Normal = DCLFPullUnorm4(3, 0, a_first, a_second);
	input.Bitangent = DCLFPullUnorm4(4, 0, a_first, a_second);
#endif
#if defined(VC)
	input.Color = DCLFPullUnorm4(5, 0, a_first, a_second);
#	if defined(LANDSCAPE)
	input.LandBlendWeights1 = DCLFPullUnorm4(7, 0, a_first, a_second);
	input.LandBlendWeights2 = DCLFPullUnorm4(7, 4, a_first, a_second);
#	endif
#endif
#if defined(SKINNED)
	input.BoneWeights = DCLFPullHalf4(6, a_first, a_second);
	input.BoneIndices = DCLFPullUnorm4(6, 8, a_first, a_second);
#endif
#if defined(EYE)
	input.EyeParameter = DCLFPullFloat(8, a_first, a_second);
#endif
	return input;
}

#if defined(DCLF_PULLED)
// Drawcall Limit Fix's Z-prepass draws with plain indirect draws (MainOpaquePass): one per pipeline, which cannot bind a vertex
// buffer, or push data, per draw. So this stage reads its draw's sequence (BuildDrawsCS: DrawSequence, at DCLFSequencesAddress
// plus its instance's stride), and through it the draw's object word, material row and geometry, whose attributes it pulls
// (DCLFPulledInput).
// The draw's rows (refs, from its sequence's: the pipeline row's, then the material row's), and the blocks the pulled source reads
// from them (ShaderPrograms.cpp, PulledLightingSource), before anything reads them.
void DCLFRowStatics(uint4 a_rows)
{
	DCLFPipelineRowAddress = a_rows.xy;
	DCLFMaterialRowAddress.ref = a_rows.zw;
	DCLFPerTechniqueStatics();
	DCLFPerMaterialStatics();
	DCLFPerGeometryStatics();
	DCLFPermutationStatics();
}

VS_OUTPUT DCLFPulledVertex(uint index, uint a_instance)
{
	const DeviceRef sequence = DCLFDrawSequence(a_instance);
	DCLFObjectWord = DCLFSequenceObjectWord(sequence);
	DCLFRowStatics(DCLFSequenceRows(sequence));  // the pipeline row's ref, the material row's
	DCLFDrawVertexLayout = DCLFPipelineVertexLayout();
	const uint4 vertexBuffer = DeviceLoad(uint4, DeviceRefAdd(sequence, 24));  // ref, size, stride
	const uint4 streamBuffer = DeviceLoad(uint4, DeviceRefAdd(sequence, 40));
	DCLFStream first, second;
	first.address = vertexBuffer.xy;
	first.stride = vertexBuffer.w;
	second.address = streamBuffer.xy;
	second.stride = streamBuffer.w;
	const VS_INPUT input = DCLFPulledInput(index, first, second);

	DCLFVertexObjectStatics();
#	if defined(TREE_WIND_VS)
	DCLFVertexIndex = index;
#	endif
	VS_OUTPUT vsout = DCLFShade(input);
	// Terrain Blending's depth offset (Utility.hlsl, OFFSET_DEPTH) for a near terrain block's draw into the main depth, pushed per
	// call in the word a shadow view's vertex layout takes (DrawPipelines.h, kZDrawPushOffsetDepth): 0 for every other Z-prepass call.
	if (DCLFVertexLayout.x != 0)
		vsout.Position.z += 10.0;
	vsout.DCLFDrawInstance = a_instance;
#	if defined(DCLF_DEPTH_TEX)
	vsout.DCLFDepthTex = uint2(DCLFMaterialTextureIndex(0), DCLFMaterialSamplerIndex(0));
#	endif
	return vsout;
}

#	if defined(DCLF_DEPTH_ONLY)
// The Z-prepass's build for a depth pipeline without a pixel stage (DCLF_DEPTH_ONLY): the clip position alone. It is
// DCLFPulledVertex's, the colour pass's expression to the bit (the colour pass tests EQUAL against it); everything else that
// computes is compiled away, PreviousWorld, the previous palette, the TBN and the fog with it.
struct DCLF_DEPTH_VS_OUTPUT
{
	float4 Position: SV_POSITION0;
};
#		define DCLF_PULLED_VS_OUTPUT DCLF_DEPTH_VS_OUTPUT
#	elif defined(DCLF_DEPTH_ALPHA)
#		define DCLF_PULLED_VS_OUTPUT DCLF_DEPTH_ALPHA_VS_OUTPUT
#	else
#		define DCLF_PULLED_VS_OUTPUT VS_OUTPUT
#	endif

// The draw's lookups (its sequence, rows, statics, object and geometry) by each lane's own instance, with no loop keying them on a
// wave-uniform draw. A wave can hold lanes of several draws, so the material descriptors are indexed with NonUniformResourceIndex
// (PulledSource.cpp, PulledTexture).
#	if !defined(DCLF_FOLIAGE)
DCLF_PULLED_VS_OUTPUT main(uint index : SV_VertexID, uint a_instance : SV_InstanceID DCLF_START_INSTANCE_INPUT)
{
	DCLF_ADD_START_INSTANCE(a_instance);
	DCLF_PULLED_VS_OUTPUT vsout;
#		if defined(DCLF_DEPTH_ONLY)
	vsout.Position = DCLFPulledVertex(index, a_instance).Position;
#		elif defined(DCLF_DEPTH_ALPHA)
	const VS_OUTPUT full = DCLFPulledVertex(index, a_instance);
	vsout.Position = full.Position;
	vsout.Surface = float3(full.TexCoord0.xy, full.Color.w);
	vsout.DCLFDraw = uint4(full.DCLFDepthTex, DCLFObjectWord, a_instance);
	if (Permutation::PixelShaderDescriptor & Permutation::LightingFlags::AdditionalAlphaMask)
		vsout.DCLFDraw.y |= kDCLFDepthAlphaMask;
#			if defined(DCLF_FOLIAGE_ID)
	const uint number = DeviceLoad(uint, DCLFDrawSequence(a_instance));  // plus one (BuildDrawsCS)
	vsout.DCLFFoliageId = number != 0 ? FoliageIdWord(number - 1, index) : 0;
#			endif
#		else
	vsout = DCLFPulledVertex(index, a_instance);
#		endif
	return vsout;
}
#	endif  // !DCLF_FOLIAGE

#	if defined(DCLF_FOLIAGE_POSE)
// A unit vector in 32 bits (octahedral). An axis of no length stays one of no length no vertex has.
uint FoliagePackAxis(float3 a_axis)
{
	const float3 n = a_axis / max(abs(a_axis.x) + abs(a_axis.y) + abs(a_axis.z), 1e-12);
	const float2 folded = n.z >= 0.0 ? n.xy : (1.0 - abs(n.yx)) * float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
	const int2 packed = int2(round(clamp(folded, -1.0, 1.0) * 32767.0));
	return (uint(packed.x) & 0xFFFFu) | (uint(packed.y) << 16);
}

// The vertices of the bucket's draws whose pixels show, 64 a group.
[numthreads(64, 1, 1)] void main(uint3 a_group : SV_GroupID, uint a_lane : SV_GroupIndex) {
	ByteAddressBuffer tables = ResourceDescriptorHeap[FoliageTablesIndex];
	const uint2 groups = tables.Load2(FoliageBucket * kFoliageBucketStride + kFoliageBucketPoseArgs + kFoliageDispatchFirst);
	const uint order = LinearThread(a_group.xy, 1);
	if (order >= groups.y)
		return;
	const uint word = tables.Load(kFoliagePoses + (groups.x + order) * 4);
	const uint number = word & 0xFFFFu, local = word >> 16;
	const uint4 record = DeviceLoad(uint4, DeviceRefAdd(DCLFSequencesAddress, number * kFoliageRecordStride + kFoliageRecordObject), 4);
	const uint vertex = local * kFoliagePoseGroup + a_lane;
	if (vertex >= record.z)
		return;
	const VS_OUTPUT posed = DCLFPulledVertex(vertex, number);
	RWByteAddressBuffer output = ResourceDescriptorHeap[FoliagePosedIndex];
	const uint base = (record.y * kFoliagePoseGroup + vertex) * kFoliagePosedStride;
	output.Store4(base, asuint(float4(posed.WorldPosition.xyz, posed.PreviousWorldPosition.x)));
	output.Store2(base + 16, asuint(posed.PreviousWorldPosition.yz));
#		if defined(SKINNED) || !defined(MODELSPACENORMALS)
	const float3x3 axes = transpose(float3x3(posed.TBN0, posed.TBN1, posed.TBN2));
	output.Store3(base + 24, uint3(FoliagePackAxis(axes[0]), FoliagePackAxis(axes[1]), FoliagePackAxis(axes[2])));
#		endif
	const uint4 colour = uint4(round(saturate(posed.Color) * 255.0));
	output.Store3(base + 36, uint3(asuint(posed.TexCoord0.xy), colour.x | (colour.y << 8) | (colour.z << 16) | (colour.w << 24)));
}
#	endif  // DCLF_FOLIAGE_POSE
#elif defined(DCLF_PULLED_VERTICES)
// Drawcall Limit Fix's device-generated draws (the colour pass, and the depth variants): one execution set's call switches
// pipelines per draw, and so vertex layouts, which no input assembly can follow (an execution set's pipelines share their vertex
// input state). The draw's push data carries its geometry's buffers (DCLFObjects.hlsli, DCLFPushData) and its pipeline row's
// address, whose row holds the layout; the object statics above keep their initialisers (the object word is pushed too).
VS_OUTPUT main(uint index : SV_VertexID)
{
	DCLFDrawVertexLayout = DCLFPushedVertexLayout();
	DCLFStream first, second;
	first.address = DCLFVertexBuffer.xy;
	first.stride = DCLFVertexStride;
	second.address = DCLFStreamBuffer.xy;
	second.stride = DCLFStreamStride;
#	if defined(TREE_WIND_VS)
	DCLFVertexIndex = index;
#	endif
	return DCLFShade(DCLFPulledInput(index, first, second));
}
#elif defined(LIGHTING_ORG)
// The ORG build's vertex stage: the draw's vertex pulled as the input assembler reads it (its 16-bit index, then its attributes as
// the engine's input layout for the draw's vertex layout decodes them), then the engine's stage (DCLFShade).
VS_OUTPUT main(uint a_vertexID : SV_VertexID)
{
	DCLFDrawVertexLayout = LightingDraw.VertexLayout;
	const uint indexNumber = LightingDraw.FirstIndex + a_vertexID;
	const uint indexWord = DeviceLoad(uint, DeviceRefAdd(LightingDraw.IndexAddress, (indexNumber * 2) & ~3u));
	const uint index = (indexNumber & 1) ? (indexWord >> 16) : (indexWord & 0xFFFF);
	DCLFStream first = { LightingDraw.VertexAddress, LightingDraw.VertexStride };
	DCLFStream second = { DeviceRef(0, 0), 0u };
	VS_INPUT input = DCLFPulledInput(index, first, second);
	// A dynamic shape, such as a face or hair, has no position in its vertex buffer (the layout flags it in the second stream, bit 54).
	// Its draw latches them.
	[branch] if (((DCLFDrawVertexLayout.y >> 12) & 1u) == 0)
		input.Position = asfloat(OrgLatch_LightingDraw.Load4(OrgOffset_LightingDraw + LightingDraw.PositionsOffset + index * 16));
	return DCLFShade(input);
}
#endif  // DCLF_PULLED, DCLF_PULLED_VERTICES, LIGHTING_ORG

#endif
