Texture2D<float4> tex : register(t0, space2);
SamplerState smp : register(s0, space2);

cbuffer BaseFadeConstants : register(b0, space3) {
    float alpha;
    float vignetteStrength;
    float2 pad;
};

float4 ps_main(float4 pos : SV_Position, float2 uv : TEXCOORD) : SV_Target {
    float4 col = tex.Sample(smp, uv);
    float2 d = uv - 0.5f;
    float vig = saturate(1.0f - dot(d, d) * 1.45f);
    col.rgb *= lerp(1.0f, vig, vignetteStrength);
    return float4(col.rgb, alpha);
}
