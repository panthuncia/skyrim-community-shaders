// Shader array test preset: ghosts in the left half of the lens, each quad an element of a vertex shader array, added up.
#include "arrays_common.fxh"

float4 VS_GhostsBypass(float3 pos : POSITION, uniform float2 scale, uniform float2 offset) : SV_Position
{
	return float4(pos.xy * scale + offset, 0.0, 1.0);
}

float4 PS_Ghost(uniform float3 color) : SV_Target
{
	return float4(color, 1.0);
}

VertexShader Ghosts[3] = { CompileShader(vs_5_0, VS_GhostsBypass(float2(1.0, 1.0), float2(0.0, 0.0))),
	CompileShader(vs_5_0, VS_GhostsBypass(float2(0.2, 0.2), float2(-0.5, 0.5))), CompileShader(vs_5_0, VS_GhostsBypass(float2(0.2, 0.2), float2(-0.5, -0.5))) };

technique11 Draw
{
	pass p0
	{
		SetVertexShader(Ghosts[0]);
		SetPixelShader(CompileShader(ps_5_0, PS_Ghost(float3(0.0, 0.0, 0.0))));
		SetBlendState(Blends[0], float4(0, 0, 0, 0), 0xFFFFFFFF);
	}
	pass p1
	{
		SetVertexShader(Ghosts[Right]);
		SetPixelShader(CompileShader(ps_5_0, PS_Ghost(float3(0.2, 0.0, 0.0))));
		SetBlendState(Blends[Choice], float4(0, 0, 0, 0), 0xFFFFFFFF);
	}
	pass p2
	{
		SetVertexShader(Ghosts[Right + 1]);
		SetPixelShader(CompileShader(ps_5_0, PS_Ghost(float3(0.0, 0.2, 0.0))));
		SetBlendState(Blends[1], float4(0, 0, 0, 0), 0xFFFFFFFF);
	}
}
