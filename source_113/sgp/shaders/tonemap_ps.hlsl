Texture2D<float4> scene_tex : register(t0, space2);
SamplerState      scene_smp : register(s0, space2);
Texture2D<float4> bloom_tex : register(t1, space2);
SamplerState      bloom_smp : register(s1, space2);

cbuffer TonemapParams : register(b0, space3) {
    float bloomIntensity;
    float exposure;
    float enableACES;
    float pad;
};

float3 ACESFilm(float3 x) {
    float a = 2.51f;
    float b = 0.03f;
    float c = 2.43f;
    float d = 0.59f;
    float e = 0.14f;
    return saturate((x * (a * x + b)) / (x * (c * x + d) + e));
}

float4 ps_main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    float3 scene = scene_tex.Sample(scene_smp, uv).rgb;
    float3 bloom = bloom_tex.Sample(bloom_smp, uv).rgb;

    float3 hdr = scene + bloom * bloomIntensity;

    // Preserve crisp 2D UI / pixel-art colors in [0..1] without darkening them,
    // while smoothly compressing HDR highlights (> 1.0) from fireballs, sparks,
    // and dynamic point lights via ACES Filmic curve.
    float peak = max(hdr.r, max(hdr.g, hdr.b));
    if (peak > 1.0f || enableACES > 0.5f) {
        float3 lin = pow(max(float3(0.0f, 0.0f, 0.0f), hdr), 2.2f);
        float3 mapped = pow(ACESFilm(lin * exposure), 1.0f / 2.2f);
        float blend = (enableACES > 0.5f) ? 1.0f : smoothstep(0.95f, 1.45f, peak);
        hdr = lerp(saturate(hdr), mapped, blend);
    }

    return float4(saturate(hdr), 1.0f);
}
