// Meshes of --mesh-stream-test (ImPlatform_DrawMesh): positions in HLSL's clip space moved by the vertex constants, the
// vertex color times the fragment constants' tint and the texture.
cbuffer meshVertex : register(b0)
{
    float4 Offset;
};
cbuffer meshPixel : register(b0)
{
    float4 Tint;
};

SamplerState sampler0 : register(s0);
Texture2D texture0 : register(t0);

struct VS_INPUT
{
    float3 pos : POSITION;
    float4 col : COLOR0;
};
struct PS_INPUT
{
    float4 pos : SV_POSITION;
    float4 col : COLOR0;
};

PS_INPUT vs_main(VS_INPUT input)
{
    PS_INPUT output;
    output.pos = float4(input.pos + Offset.xyz, 1.0);
    output.col = input.col;
    return output;
}

float4 ps_main(PS_INPUT input) : SV_Target
{
    return input.col * Tint * texture0.Sample(sampler0, float2(0.5, 0.5));
}
