// Shared by the shader array test preset. Every array has one right element; the others paint magenta, so a wrong element shows.
struct UiItem
{
	float4 tint;
	float2 corner;
};

struct VertexShaderOutput
{
	float4 pos : SV_POSITION;
	float2 uv : TEXCOORD0;
	UiItem UITM : TEXCOORD1;
	nointerpolation UiItem items[2] : ITEM;
};

VertexShaderOutput VS_Quad(float3 pos : POSITION, float2 uv : TEXCOORD0, uniform float2 scale, uniform float4 tint)
{
	VertexShaderOutput o = (VertexShaderOutput)0;
	o.pos = float4(pos.xy * scale, pos.z, 1.0);
	o.uv = uv;
	o.UITM.tint = tint;
	o.UITM.corner = uv;
	o.items[1].tint = 1.0;
	return o;
}

float4 PS_Wrong(VertexShaderOutput IN) : SV_Target
{
	return float4(1.0, 0.0, 1.0, 1.0);
}

SamplerState Smp
{
	Filter = MIN_MAG_MIP_LINEAR;
	AddressU = Clamp;
	AddressV = Clamp;
};

BlendState Blends[2]
{
	{ BlendEnable[0] = FALSE; },
	{ BlendEnable[0] = TRUE; SrcBlend = ONE; DestBlend = ONE; }
};

static const int Right = 1;
uint Choice = 1;

VertexShader Quads[2] = { CompileShader(vs_5_0, VS_Quad(float2(0.1, 0.1), float4(1.0, 0.0, 1.0, 1.0))),
	CompileShader(vs_5_0, VS_Quad(float2(1.0, 1.0), float4(1.0, 1.0, 1.0, 1.0))) };
