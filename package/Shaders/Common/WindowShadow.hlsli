#ifndef WINDOW_SHADOW_HLSLI
#define WINDOW_SHADOW_HLSLI

#if !defined(INTERIOR_SUN_WINDOWS)
// The builds without window shadows (no Interior Sun): there are no window entry maps. Every cascade reads as an unwritten map does:
// inactive, and fully visible.
namespace WindowShadow
{
	bool Active(uint cascade) { return false; }
	bool AnyActive() { return false; }
	float Visibility(uint cascade, float3 positionLS, bool filtered = true) { return 1; }
	float ActiveVisibility(uint cascade, float3 positionLS, bool filtered = true) { return 0; }
}
#else
// The window entry maps' declarations, by build:
// - Drawcall Limit Fix's Lighting (the includer defines WINDOW_SHADOW_FRAME_TEXTURES): its frame textures t34, t40 and t41
//   (DCLF::Integrations::InteriorSun).
// - The native shadow mask (UTILITY_ORG): heap indices of its draw's spare texture slots t1, t3 and t7.
// - The native volumetric lighting (ISVolumetricLightingAccumulateCS): its own resources.
// - Every other build reads none: every cascade reads as an unwritten map does, inactive and fully visible.
// A cascade the frame wrote no entries for reads as at most one texel: the graph's null texture, or an entry map that does not exist
// (1 by 1). So Active and ReceiverVisibility take a map of one texel or less as none.
// Pulled shadow casters (DCLF_PULLED) take their caster entries from their view (ClipSunwardCaster's argument).
#	if defined(DCLF_BINDLESS) && defined(WINDOW_SHADOW_FRAME_TEXTURES)
#		define WINDOW_SHADOW_RECEIVERS
namespace WindowShadow
{
	Texture2D<float> NearEntry : register(t34);
	Texture2D<float> FarEntry : register(t40);
	Texture2D<float> DistantEntry : register(t41);
}
#	elif defined(UTILITY_ORG) && !defined(UTILITY_ORG_SCENE) && defined(PSHADER)
#		define WINDOW_SHADOW_RECEIVERS
namespace WindowShadow
{
	static Texture2D<float> NearEntry = ResourceDescriptorHeap[ORG_CB(ShadowMaskDraw).Textures[0].y];
	static Texture2D<float> FarEntry = ResourceDescriptorHeap[ORG_CB(ShadowMaskDraw).Textures[0].w];
	static Texture2D<float> DistantEntry = ResourceDescriptorHeap[ORG_CB(ShadowMaskDraw).Textures[1].w];
}
#	elif defined(CS_ORG_BINDLESS) && defined(VL_GENERATE_RESOURCES)
#		define WINDOW_SHADOW_RECEIVERS
namespace WindowShadow
{
	static Texture2D<float> NearEntry = WindowEntriesNear;
	static Texture2D<float> FarEntry = WindowEntriesFar;
	static Texture2D<float> DistantEntry = WindowEntriesDistant;
}
#	endif

namespace WindowShadow
{
	// The graph's entry maps are R16_UNORM, one texel to 2x2 of the cascade's. A texel holds 12 bits of depth over 4 bits of
	// coverage, so MAX blending keeps the furthest pane with its own coverage. Depth 0 is no pane.
	static const float EntryMax = 65535.0;
	static const float DepthCodes = 4095.0;
	// The first codes order the panes sunward of the cascade's near plane; the rest cover its depth range.
	static const float SunwardCodes = 63.0;
	// Coverage codes 0 to 11 are an ordinary pane's, from closed to open. 12 is an opening's, which is open. 12 plus 1 to 3 are a
	// transmit-only pane's, whose own geometry keeps casting; a closed one is code 0, since no light reaches a caster there. The upper
	// half of a pane's levels passes the alpha test.
	static const uint PlainLevels = 11u;
	static const uint OpeningCode = 12u;
	static const uint TransmitOnlyLevels = 3u;

	// A cascade's depth before its casters, where only a detected opening lets the sun in: just short of the far plane, which stays the
	// panes' own. A 24-bit depth holds it too. A depth from ClearOpeningNear to it counts as no caster.
	static const float ClearOpeningDepth = 1.0 - 1.0 / 8388608.0;
	static const float ClearOpeningNear = 1.0 - 1.0 / 4194304.0;

	/// The depth as a code with its fraction, which entries round up: towards the room, so a wall just behind its pane is cut.
	float DepthCode(float depth)
	{
		return depth < 0 ? SunwardCodes * rcp(1.0 - depth) : SunwardCodes + saturate(depth) * (DepthCodes - SunwardCodes);
	}

	uint EntryCode(float entry) { return (uint)round(entry * EntryMax); }
	float EntryDepthCode(float entry) { return float(EntryCode(entry) >> 4u); }

	/// `depth` is the furthest the pane reaches inside the texel.
	float EncodePane(float depth, float alpha, float threshold, bool transmitOnly = false)
	{
		const bool open = alpha < threshold;
		float coverage = float(open);
		if (threshold > 0 && threshold < 1)
			coverage = open ? 1.0 - 0.5 * alpha / threshold : 0.5 * (1.0 - alpha) / (1.0 - threshold);
		const uint levels = transmitOnly ? TransmitOnlyLevels : PlainLevels;
		// A level on the alpha test's side of one half, so the level alone tells whether the pane is open.
		const uint passing = (levels + 1u) / 2u;
		uint level = (uint)round(saturate(coverage) * levels);
		level = open ? max(level, passing) : min(level, passing - 1u);
		const uint code = ((uint)clamp(ceil(DepthCode(depth)), 1.0, DepthCodes) << 4u) | (level + (transmitOnly && level != 0 ? OpeningCode : 0u));
		return float(code) / EntryMax;
	}

	/// An opening is a hole: it is open, and every caster around it still casts.
	float EncodeOpening(float depth)
	{
		const uint code = ((uint)clamp(ceil(DepthCode(depth)), 1.0, DepthCodes) << 4u) | OpeningCode;
		return float(code) / EntryMax;
	}

	bool IsOpening(float entry) { return (EntryCode(entry) & 0xFu) == OpeningCode; }

	float Coverage(float entry)
	{
		const uint code = EntryCode(entry) & 0xFu;
		if (code == OpeningCode)
			return 1.0;
		return code < OpeningCode ? float(code) / PlainLevels : float(code - OpeningCode) / TransmitOnlyLevels;
	}

	bool Open(float entry)
	{
		return Coverage(entry) > 0.5;
	}

	bool ReachesPane(float depth, float entry)
	{
		return DepthCode(depth) >= EntryDepthCode(entry);
	}

	// A transmit-only pane (a trellis or grate) lets its own geometry keep casting shadows, and an opening has none.
	bool KeepCaster(float depth, float entry)
	{
		return (EntryCode(entry) & 0xFu) >= OpeningCode || ReachesPane(depth, entry);
	}

	void ClipSunwardCaster(Texture2D<float> casterEntries, float2 rasterPosition, float casterDepth)
	{
		float entry = casterEntries.Load(int3(int2(rasterPosition.xy), 0));
		if (!KeepCaster(casterDepth, entry))
			discard;
	}

	float TexelVisibility(Texture2D<float> entries, int2 texel, float receiverDepth)
	{
		const float entry = entries.Load(int3(texel, 0));
		return ReachesPane(receiverDepth, entry) ? Coverage(entry) : 0;
	}

	float ReceiverVisibility(Texture2D<float> entries, float3 positionLS, bool filtered)
	{
		uint width, height;
		entries.GetDimensions(width, height);
		if (width <= 1)
			return 1;
		float2 texel = positionLS.xy * float2(width, height);
		if (!filtered) {
			const float entry = entries.Load(int3(int2(floor(texel)), 0));
			return Open(entry) && ReachesPane(positionLS.z, entry);
		}
		// Two texels a side span four of the cascade's, the footprint of the 3x3 filter its shadow gets.
		texel -= 0.5;
		const int2 base = int2(floor(texel));
		const float2 fraction = frac(texel);
		const float2 top = float2(TexelVisibility(entries, base, positionLS.z), TexelVisibility(entries, base + int2(1, 0), positionLS.z));
		const float2 bottom = float2(TexelVisibility(entries, base + int2(0, 1), positionLS.z), TexelVisibility(entries, base + int2(1, 1), positionLS.z));
		const float2 rows = lerp(top, bottom, fraction.y);
		return lerp(rows.x, rows.y, fraction.x);
	}

#	if defined(WINDOW_SHADOW_RECEIVERS)
	float Visibility(uint cascade, float3 positionLS, bool filtered = true)
	{
		float visibility = 1.0;
		if (cascade == 0)
			visibility = ReceiverVisibility(NearEntry, positionLS, filtered);
		else if (cascade == 1)
			visibility = ReceiverVisibility(FarEntry, positionLS, filtered);
		else
			visibility = ReceiverVisibility(DistantEntry, positionLS, filtered);
		return visibility;
	}

	/// True when the cascade's window entry map was written this frame.
	bool Active(uint cascade)
	{
		uint width, height;
		if (cascade == 0)
			NearEntry.GetDimensions(width, height);
		else if (cascade == 1)
			FarEntry.GetDimensions(width, height);
		else
			DistantEntry.GetDimensions(width, height);
		return width > 1;
	}
#	else
	float Visibility(uint cascade, float3 positionLS, bool filtered = true) { return 1; }
	bool Active(uint cascade) { return false; }
#	endif

	/// With no window entry map written, the sun keeps its legacy unmasked path.
	bool AnyActive()
	{
		return Active(0) || Active(1) || Active(2);
	}

	/// Once any cascade has window entries, a cascade without them admits no sunlight.
	float ActiveVisibility(uint cascade, float3 positionLS, bool filtered = true)
	{
		return Active(cascade) ? Visibility(cascade, positionLS, filtered) : 0;
	}
}
#endif  // no INTERIOR_SUN_WINDOWS
#endif
