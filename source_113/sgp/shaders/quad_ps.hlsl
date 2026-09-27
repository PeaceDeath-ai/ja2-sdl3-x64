Texture2D<float4> tex : register(t0, space2);
SamplerState smp : register(s0, space2);

float4 ps_main(float4 pos : SV_Position, float2 uv : TEXCOORD) : SV_Target {
    return tex.Sample(smp, uv);
}
