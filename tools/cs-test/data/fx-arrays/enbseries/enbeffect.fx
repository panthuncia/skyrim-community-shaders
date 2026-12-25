// Shader array test preset: a simple tone map, chosen by a uint uniform, with the lens added.
#include "arrays_common.fxh"

Texture2D TextureColor;
Texture2D TextureLens;

float4 PS_Draw(VertexShaderOutput IN) : SV_Target
{
	float3 c = TextureColor.Sample(Smp, IN.UITM.corner).rgb * IN.UITM.tint.rgb * IN.items[1].tint.rgb;
	c += TextureLens.Sample(Smp, IN.uv).rgb;
	return float4(c / (1.0 + c), 1.0);
}

PixelShader Draws[2] = { CompileShader(ps_5_0, PS_Wrong()), CompileShader(ps_5_0, PS_Draw()) };

technique11 Draw
{
	pass p0
	{
		SetVertexShader(Quads[Choice]);
		SetPixelShader(Draws[Choice]);
		// A pass keeps the state the pass before it set, across effects too: without this the lens's adding blend stays on.
		SetBlendState(Blends[0], float4(0, 0, 0, 0), 0xFFFFFFFF);
	}
}
