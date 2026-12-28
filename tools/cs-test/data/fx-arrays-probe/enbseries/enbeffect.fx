// Shader array test preset: a simple tone map, chosen by a uint uniform, with the lens added.
#include "arrays_common.fxh"

Texture2D TextureColor;
Texture2D TextureLens;

float4 PS_Draw(VertexShaderOutput IN) : SV_Target
{
	// Eight columns, one value each. Rows: the value, then divided by 16, 256 and 4096.
	float2 uv = IN.pos.xy / float2(1920.0, 1080.0);
	int col = (int)(uv.x * 8.0);
	int row = (int)(uv.y * 4.0);
	float3 c = float3(0.0, 0.0, 0.5);
	if (col == 0) c = TextureColor.Sample(Smp, uv).rgb;
	if (col == 1) c = TextureColor.Load(int3(IN.pos.xy, 0)).rgb;
	if (col == 2) c = TextureLens.Sample(Smp, uv).rgb;
	if (col == 3) c = IN.UITM.tint.rgb * 0.5;
	if (col == 4) c = IN.items[1].tint.rgb * 0.5;
	if (col == 5) c = float3(IN.UITM.corner, 0.0);
	if (col == 6) c = float3(IN.uv, 0.0);
	float scale = row == 0 ? 1.0 : row == 1 ? 1.0 / 16.0 : row == 2 ? 1.0 / 256.0 : 1.0 / 4096.0;
	return float4(c * scale, 1.0);
}

PixelShader Draws[2] = { CompileShader(ps_5_0, PS_Wrong()), CompileShader(ps_5_0, PS_Draw()) };

technique11 Draw
{
	pass p0
	{
		SetVertexShader(Quads[Choice]);
		SetPixelShader(Draws[Choice]);
	}
}
