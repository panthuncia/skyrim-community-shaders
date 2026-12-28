#ifndef __LANDSCAPE_SEAMS_HLSLI__
#define __LANDSCAPE_SEAMS_HLSLI__

#include "Common/Permutation.hlsli"

// A page's texel height-blends the borrowed layers like the engine's six (EM_TERRAIN_BORROWED_LAYERS). Without pages, shading
// blends their color, normal and material by vertex weight, and its parallax height stays on the engine's six layers.
// Seams are a runtime branch rather than a permutation: every landscape pixel shader carries this code and
// runs it only on draws whose pass set the seams descriptor bit, which halves the landscape pixel shaders
// to compile. Every use is gated on IsActive(), so other draws take the same arithmetic as without seams.
namespace LandscapeSeams
{
	struct QuadData
	{
		float2 Origin;
		uint Flags;
		uint ExtraCount;
		float2 IsSnow;
		float2 SpecPower;
		float4 PBRParams[2];
		float4 GlintParams[2];
	};

	static const uint FlagPbr = 1u << 0;
	static const uint FlagGlint = 1u << 8;
	static const uint FlagDisplacement = 1u << 16;
	static const uint FlagValid = 1u << 31;

	static const float QuadSize = 2048.0;
	static const float GridCells = 16.0;

#if defined(DCLF_BINDLESS_DRAW)
	// Drawcall Limit Fix's quad table (Features/Landscape/LandscapeSeams.cpp), a frame binding. A quad is QuadPairs elements: its
	// QuadData, then the packed weights of its 17x17 vertices. The shading row's slot 1 names its last element, 0 for no quad.
	StructuredBuffer<uint2> DCLFSeamQuads : register(t39);
	static const uint DataPairs = 12;   // Mirrors Landscape::kDataPairs
	static const uint QuadPairs = 301;  // Mirrors Landscape::kQuadPairs

	// Each of the row's texture words holds a descriptor in its low DescriptorBits. A borrowed layer's first two words hold the descriptor
	// of its height map above those, HeightBits in each (Features/Landscape/LandscapeSeams.cpp, PackHeights).
	static const uint DescriptorBits = 20;  // Mirrors kDescriptorBits
	static const uint HeightBits = 10;      // Mirrors kHeightBits
	static const uint DescriptorMask = (1u << DescriptorBits) - 1u;

	uint RowWord(uint index)
	{
		return DCLFShading[DCLFObjectIndex].LandscapeSeamsTextures[index >> 2][index & 3];
	}
	uint Descriptor(uint index)
	{
		return RowWord(index) & DescriptorMask;
	}
	// A heap index that stays in the heap on a row with no seam data (zero). A compiler may load a descriptor before the branch that
	// guards its use, and 0xFFFFFFFF reads past the heap: a GPU page fault on AMD.
	uint HeapIndex(uint index)
	{
		return max(Descriptor(index), 1u) - 1u;
	}
	// A pulled build's waves can hold lanes of several quads' draws, so its indices are marked as the material row's are.
#	if defined(DCLF_PULLED)
#		define DCLF_SEAM_INDEX(a_index) DCLF_ROW_INDEX(a_index)
#	else
#		define DCLF_SEAM_INDEX(a_index) (a_index)
#	endif
	Texture2D<float4> Borrowed(uint layer, uint texture)
	{
		return ResourceDescriptorHeap[DCLF_SEAM_INDEX(HeapIndex(2 + layer * 3 + texture))];
	}
	Texture2D<float4> ColorOf(uint layer)
	{
		return Borrowed(layer, 0);
	}
	Texture2D<float4> DisplacementOf(uint layer)
	{
		const uint word = 2 + layer * 3;
		const uint descriptor = (RowWord(word) >> DescriptorBits) | ((RowWord(word + 1) >> DescriptorBits) << HeightBits);
		const uint index = max(descriptor, 1u) - 1u;
		return ResourceDescriptorHeap[DCLF_SEAM_INDEX(index)];
	}

	/**
	 * @brief True when this draw's quad has seam data: its shading row names the quad's data. One DCLF pipeline draws
	 * seamed and plain quads alike, so its descriptors cannot say which a draw is.
	 */
	bool IsActive()
	{
		return RowWord(1) != 0u;
	}
#else
	/** @brief Never: the ORG menu scenes' Lighting build (the local map's land) binds none of the seam resources. */
	bool IsActive()
	{
		return false;
	}
#endif

#if !defined(DCLF_BINDLESS_DRAW)
	Texture2D<float4> Color0 : register(t119);
	Texture2D<float4> Normal0 : register(t120);
	Texture2D<float4> Rmaos0 : register(t121);

	Texture2D<float4> Color1 : register(t122);
	Texture2D<float4> Normal1 : register(t123);
	Texture2D<float4> Rmaos1 : register(t124);
#endif

	static QuadData Data;
	static float2 ExtraWeights = 0;

	bool HasFlag(uint flag, uint layer)
	{
		return (Data.Flags & (flag << layer)) != 0;
	}

#if defined(DCLF_BINDLESS_DRAW)
	QuadData FetchData(uint first)
	{
		QuadData data;
		data.Origin = asfloat(DCLFSeamQuads[first]);
		const uint2 flags = DCLFSeamQuads[first + 1];
		data.Flags = flags.x;
		data.ExtraCount = flags.y;
		data.IsSnow = asfloat(DCLFSeamQuads[first + 2]);
		data.SpecPower = asfloat(DCLFSeamQuads[first + 3]);
		data.PBRParams[0] = float4(asfloat(DCLFSeamQuads[first + 4]), asfloat(DCLFSeamQuads[first + 5]));
		data.PBRParams[1] = float4(asfloat(DCLFSeamQuads[first + 6]), asfloat(DCLFSeamQuads[first + 7]));
		data.GlintParams[0] = float4(asfloat(DCLFSeamQuads[first + 8]), asfloat(DCLFSeamQuads[first + 9]));
		data.GlintParams[1] = float4(asfloat(DCLFSeamQuads[first + 10]), asfloat(DCLFSeamQuads[first + 11]));
		return data;
	}

	float4 UnpackWeights(uint packed)
	{
		return float4((packed >> uint4(0, 8, 16, 24)) & 255u) / 255.0;
	}
#endif

	void Load(float2 worldXY, inout float4 weights1, inout float4 weights2)
	{
		ExtraWeights = 0;
		Data = (QuadData)0;
#if defined(DCLF_BINDLESS_DRAW)
		const uint last = RowWord(1);
		if (last == 0u)
			return;
		const uint first = last - (QuadPairs - 1);
		Data = FetchData(first);
		[branch] if ((Data.Flags & FlagValid) != 0)
		{
			float2 grid = saturate((worldXY - Data.Origin) / QuadSize) * GridCells;
			float2 cellF = min(floor(grid), GridCells - 1.0);
			float2 blend = grid - cellF;
			int2 cell = int2(cellF);

			const uint vertex = first + DataPairs + uint(cell.y) * 17 + uint(cell.x);
			const uint2 w00 = DCLFSeamQuads[vertex];
			const uint2 w10 = DCLFSeamQuads[vertex + 1];
			const uint2 w01 = DCLFSeamQuads[vertex + 17];
			const uint2 w11 = DCLFSeamQuads[vertex + 18];

			weights1 = lerp(lerp(UnpackWeights(w00.x), UnpackWeights(w10.x), blend.x), lerp(UnpackWeights(w01.x), UnpackWeights(w11.x), blend.x), blend.y);
			const float4 upper = lerp(lerp(UnpackWeights(w00.y), UnpackWeights(w10.y), blend.x), lerp(UnpackWeights(w01.y), UnpackWeights(w11.y), blend.x), blend.y);
			weights2.xy = upper.xy;
			ExtraWeights = upper.zw;
		}
#endif
	}
}

#if defined(TRUE_PBR)
#	define LANDSCAPE_SEAMS_BLEND_EXTRA(INDEX, COLOR_TEX, NORM_TEX, RMAOS_TEX, WEIGHT)                                                                                                     \
		[branch] if ((WEIGHT) > 0.01)                                                                                                                                                      \
		{                                                                                                                                                                                  \
			float weight = WEIGHT;                                                                                                                                                         \
			float4 landColor = SampleTerrainColor(COLOR_TEX, SampColorSampler, uv, sharedOffset, LandscapeSeams::HasFlag(LandscapeSeams::FlagPbr, INDEX));                                 \
			float3 landColorRGB = landColor.rgb;                                                                                                                                           \
			[branch] if (!LandscapeSeams::HasFlag(LandscapeSeams::FlagPbr, INDEX) && !LandscapeLayers::LinearLighting)                                                                     \
			{                                                                                                                                                                              \
				landColorRGB = TransferFunctions::Gamma22ToLinear(landColorRGB / Color::PBRLightingScale);                                                                                 \
			}                                                                                                                                                                              \
			float landAlpha = landColor.a;                                                                                                                                                 \
			float4 landNormal = SampleTerrain(NORM_TEX, SampColorSampler, uv, sharedOffset);                                                                                               \
			float3 landNormalRGB = Math::ReconstructTwoChannelNormal(landNormal.rgb);                                                                                                      \
			float landNormalAlpha = landNormal.a;                                                                                                                                          \
			float4 landRMAOS;                                                                                                                                                              \
			[branch] if (LandscapeSeams::HasFlag(LandscapeSeams::FlagPbr, INDEX))                                                                                                          \
			{                                                                                                                                                                              \
				landRMAOS = SampleTerrain(RMAOS_TEX, SampColorSampler, uv, sharedOffset) * float4(LandscapeSeams::Data.PBRParams[INDEX].x, 1, 1, LandscapeSeams::Data.PBRParams[INDEX].z); \
				[branch] if (LandscapeSeams::HasFlag(LandscapeSeams::FlagGlint, INDEX))                                                                                                    \
				{                                                                                                                                                                          \
					glintParameters += weight * LandscapeSeams::Data.GlintParams[INDEX];                                                                                                   \
				}                                                                                                                                                                          \
			}                                                                                                                                                                              \
			else                                                                                                                                                                           \
			{                                                                                                                                                                              \
				landRMAOS = float4(1 - landNormalAlpha, 0, 1, 0);                                                                                                                          \
			}                                                                                                                                                                              \
			blendedRMAOS += landRMAOS * weight;                                                                                                                                            \
			blendedRGB += landColorRGB * weight;                                                                                                                                           \
			blendedAlpha += landAlpha * weight;                                                                                                                                            \
			blendedNormalRGB += landNormalRGB * weight;                                                                                                                                    \
			blendedNormalAlpha += landNormalAlpha * weight;                                                                                                                                \
		}
#else
#	define LANDSCAPE_SEAMS_BLEND_EXTRA(INDEX, COLOR_TEX, NORM_TEX, RMAOS_TEX, WEIGHT) \
		LIGHTING_LANDSCAPE_BLEND_ONE_LAYER(INDEX, COLOR_TEX, SampColorSampler, NORM_TEX, SampColorSampler, WEIGHT)
#endif

#if defined(DCLF_BINDLESS_DRAW)
#	define LANDSCAPE_SEAMS_BLEND_EXTRAS                                                                                                                               \
		LANDSCAPE_SEAMS_BLEND_EXTRA(0, LandscapeSeams::Borrowed(0, 0), LandscapeSeams::Borrowed(0, 1), LandscapeSeams::Borrowed(0, 2), LandscapeSeams::ExtraWeights.x) \
		LANDSCAPE_SEAMS_BLEND_EXTRA(1, LandscapeSeams::Borrowed(1, 0), LandscapeSeams::Borrowed(1, 1), LandscapeSeams::Borrowed(1, 2), LandscapeSeams::ExtraWeights.y)
#else
#	define LANDSCAPE_SEAMS_BLEND_EXTRAS                                                                                                        \
		LANDSCAPE_SEAMS_BLEND_EXTRA(0, LandscapeSeams::Color0, LandscapeSeams::Normal0, LandscapeSeams::Rmaos0, LandscapeSeams::ExtraWeights.x) \
		LANDSCAPE_SEAMS_BLEND_EXTRA(1, LandscapeSeams::Color1, LandscapeSeams::Normal1, LandscapeSeams::Rmaos1, LandscapeSeams::ExtraWeights.y)
#endif

#endif
