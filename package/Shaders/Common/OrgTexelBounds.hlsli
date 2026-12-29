#ifndef __ORG_TEXEL_BOUNDS_DEPENDENCY_HLSL__
#define __ORG_TEXEL_BOUNDS_DEPENDENCY_HLSL__

// D3D's rules outside a texture on every backend: a load reads 0 and a store is dropped. Vulkan promises neither, and some of the engine's
// effects rely on them at their edges.
//
//   const float4 fetched = ORG_LOAD_OR_ZERO(InputTex, int3(x, y, mip));
//   ORG_STORE_INSIDE(OutputTex, uint2(x, y), value);

float4 OrgLoadOrZero(Texture2D<float4> a_texture, int3 a_texel)
{
	uint width, height, levels;
	a_texture.GetDimensions(0, width, height, levels);
	if (uint(a_texel.z) >= levels)
		return 0.0.xxxx;
	a_texture.GetDimensions(uint(a_texel.z), width, height, levels);
	if (any(uint2(a_texel.xy) >= uint2(width, height)))
		return 0.0.xxxx;
	return a_texture.Load(a_texel);
}

void OrgStoreInside(RWTexture2D<float4> a_texture, uint2 a_texel, float4 a_value)
{
	uint width, height;
	a_texture.GetDimensions(width, height);
	if (all(a_texel < uint2(width, height)))
		a_texture[a_texel] = a_value;
}

#define ORG_LOAD_OR_ZERO(TEXTURE, TEXEL) OrgLoadOrZero(TEXTURE, TEXEL)
#define ORG_STORE_INSIDE(TEXTURE, TEXEL, VALUE) OrgStoreInside(TEXTURE, TEXEL, VALUE)

#endif  // __ORG_TEXEL_BOUNDS_DEPENDENCY_HLSL__
