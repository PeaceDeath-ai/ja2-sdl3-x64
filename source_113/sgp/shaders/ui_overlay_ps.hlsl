Texture2D<float4> src_tex : register(t0, space2);
SamplerState      src_smp : register(s0, space2);

float4 ps_main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    float4 c = src_tex.Sample(src_smp, uv);
    // Sentinel 0x0021 in B5G6R5 (R=0, G=1/63, B=1/31) marks untouched world-viewport canvas pixels
    if (c.r < 0.01f && abs(c.g - (1.0f / 63.0f)) < 0.008f && abs(c.b - (1.0f / 31.0f)) < 0.015f) {
        discard;
    }
    return float4(c.rgb, 1.0f);
}
