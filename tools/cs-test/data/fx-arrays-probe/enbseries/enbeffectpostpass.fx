// Shader array test preset: the frame is copied to a render target, and an array element reads that target as its argument.
#include "arrays_common.fxh"

Texture2D TextureColor;
Texture2D RenderTargetRGBA64;
Texture2D RenderTargetRGBA64F;

float4 PS_Copy(VertexShaderOutput IN) : SV_Target
{
	return TextureColor.Sample(Smp, IN.uv);
}

// The second target is never drawn, so its element is black.
float4 PS_GaussBlur(VertexShaderOutput IN, uniform Texture2D source, uniform float gain = 1.0) : SV_Target
{
	return float4(source.Sample(Smp, IN.uv).rgb * gain, 1.0);
}

PixelShader Blurs[] = { CompileShader(ps_5_0, PS_GaussBlur(RenderTargetRGBA64)), CompileShader(ps_5_0, PS_GaussBlur(RenderTargetRGBA64F)) };

technique11 Draw < string RenderTarget = "RenderTargetRGBA64"; >
{
	pass p0
	{
		SetVertexShader(Quads[Right]);
		SetPixelShader(CompileShader(ps_5_0, PS_Copy()));
	}
}

technique11 Draw1
{
	pass p0
	{
		SetVertexShader(Quads[1]);
		SetPixelShader(Blurs[0]);
	}
}
