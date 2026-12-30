// Shader array test preset: the frame is copied to a render target, and an array element reads that target as its argument.
#include "arrays_common.fxh"

Texture2D TextureColor;
Texture2D RenderTargetRGBA64;
Texture2D RenderTargetRGBA64F;

// More outputs than Vulkan has locations. FXC packs them into 14 registers. A value that arrives wrong paints magenta.
struct ManyOutputs
{
	float4 pos : SV_POSITION;
	float2 uv : TEXCOORD0;
	float v0 : VALUE0; float v1 : VALUE1; float v2 : VALUE2; float v3 : VALUE3;
	float v4 : VALUE4; float v5 : VALUE5; float v6 : VALUE6; float v7 : VALUE7;
	float v8 : VALUE8; float v9 : VALUE9; float v10 : VALUE10; float v11 : VALUE11;
	float v12 : VALUE12; float v13 : VALUE13; float v14 : VALUE14; float v15 : VALUE15;
	float v16 : VALUE16; float v17 : VALUE17; float v18 : VALUE18; float v19 : VALUE19;
	float v20 : VALUE20; float v21 : VALUE21; float v22 : VALUE22; float v23 : VALUE23;
	float v24 : VALUE24; float v25 : VALUE25; float v26 : VALUE26; float v27 : VALUE27;
	float v28 : VALUE28; float v29 : VALUE29; float v30 : VALUE30; float v31 : VALUE31;
	float v32 : VALUE32; float v33 : VALUE33; float v34 : VALUE34; float v35 : VALUE35;
	float v36 : VALUE36; float v37 : VALUE37; float v38 : VALUE38; float v39 : VALUE39;
	float v40 : VALUE40; float v41 : VALUE41; float v42 : VALUE42; float v43 : VALUE43;
	float v44 : VALUE44; float v45 : VALUE45; float v46 : VALUE46; float v47 : VALUE47;
	float v48 : VALUE48; float v49 : VALUE49; float v50 : VALUE50; float v51 : VALUE51;
};

ManyOutputs VS_Many(float3 pos : POSITION, float2 uv : TEXCOORD0)
{
	ManyOutputs o;
	o.pos = float4(pos, 1.0);
	o.uv = uv;
	o.v0 = 1.0; o.v1 = 2.0; o.v2 = 3.0; o.v3 = 4.0;
	o.v4 = 5.0; o.v5 = 6.0; o.v6 = 7.0; o.v7 = 8.0;
	o.v8 = 9.0; o.v9 = 10.0; o.v10 = 11.0; o.v11 = 12.0;
	o.v12 = 13.0; o.v13 = 14.0; o.v14 = 15.0; o.v15 = 16.0;
	o.v16 = 17.0; o.v17 = 18.0; o.v18 = 19.0; o.v19 = 20.0;
	o.v20 = 21.0; o.v21 = 22.0; o.v22 = 23.0; o.v23 = 24.0;
	o.v24 = 25.0; o.v25 = 26.0; o.v26 = 27.0; o.v27 = 28.0;
	o.v28 = 29.0; o.v29 = 30.0; o.v30 = 31.0; o.v31 = 32.0;
	o.v32 = 33.0; o.v33 = 34.0; o.v34 = 35.0; o.v35 = 36.0;
	o.v36 = 37.0; o.v37 = 38.0; o.v38 = 39.0; o.v39 = 40.0;
	o.v40 = 41.0; o.v41 = 42.0; o.v42 = 43.0; o.v43 = 44.0;
	o.v44 = 45.0; o.v45 = 46.0; o.v46 = 47.0; o.v47 = 48.0;
	o.v48 = 49.0; o.v49 = 50.0; o.v50 = 51.0; o.v51 = 52.0;
	return o;
}

float4 PS_Copy(ManyOutputs IN) : SV_Target
{
	float wrong = 0.0;
	wrong += abs(IN.v0 - 1.0) + abs(IN.v1 - 2.0) + abs(IN.v2 - 3.0) + abs(IN.v3 - 4.0);
	wrong += abs(IN.v4 - 5.0) + abs(IN.v5 - 6.0) + abs(IN.v6 - 7.0) + abs(IN.v7 - 8.0);
	wrong += abs(IN.v8 - 9.0) + abs(IN.v9 - 10.0) + abs(IN.v10 - 11.0) + abs(IN.v11 - 12.0);
	wrong += abs(IN.v12 - 13.0) + abs(IN.v13 - 14.0) + abs(IN.v14 - 15.0) + abs(IN.v15 - 16.0);
	wrong += abs(IN.v16 - 17.0) + abs(IN.v17 - 18.0) + abs(IN.v18 - 19.0) + abs(IN.v19 - 20.0);
	wrong += abs(IN.v20 - 21.0) + abs(IN.v21 - 22.0) + abs(IN.v22 - 23.0) + abs(IN.v23 - 24.0);
	wrong += abs(IN.v24 - 25.0) + abs(IN.v25 - 26.0) + abs(IN.v26 - 27.0) + abs(IN.v27 - 28.0);
	wrong += abs(IN.v28 - 29.0) + abs(IN.v29 - 30.0) + abs(IN.v30 - 31.0) + abs(IN.v31 - 32.0);
	wrong += abs(IN.v32 - 33.0) + abs(IN.v33 - 34.0) + abs(IN.v34 - 35.0) + abs(IN.v35 - 36.0);
	wrong += abs(IN.v36 - 37.0) + abs(IN.v37 - 38.0) + abs(IN.v38 - 39.0) + abs(IN.v39 - 40.0);
	wrong += abs(IN.v40 - 41.0) + abs(IN.v41 - 42.0) + abs(IN.v42 - 43.0) + abs(IN.v43 - 44.0);
	wrong += abs(IN.v44 - 45.0) + abs(IN.v45 - 46.0) + abs(IN.v46 - 47.0) + abs(IN.v47 - 48.0);
	wrong += abs(IN.v48 - 49.0) + abs(IN.v49 - 50.0) + abs(IN.v50 - 51.0) + abs(IN.v51 - 52.0);
	return wrong < 0.01 ? TextureColor.Sample(Smp, IN.uv) : float4(1.0, 0.0, 1.0, 1.0);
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
		SetVertexShader(CompileShader(vs_5_0, VS_Many()));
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
