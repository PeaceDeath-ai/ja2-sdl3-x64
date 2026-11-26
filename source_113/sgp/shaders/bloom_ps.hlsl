Texture2D<float4> src_tex : register(t0, space2);
SamplerState      src_smp : register(s0, space2);

cbuffer BloomParams : register(b0, space3) {
    float2 texelSize;
    float  threshold;
    float  passMode; // 0 = bright extract + downsample, 1 = horiz blur, 2 = vert blur
};

float4 ps_main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    if (passMode < 0.5f) {
        // 4-tap box downsample + soft knee bright-pass extraction
        float2 o = texelSize * 0.5f;
        float3 c0 = src_tex.Sample(src_smp, uv + float2(-o.x, -o.y)).rgb;
        float3 c1 = src_tex.Sample(src_smp, uv + float2( o.x, -o.y)).rgb;
        float3 c2 = src_tex.Sample(src_smp, uv + float2(-o.x,  o.y)).rgb;
        float3 c3 = src_tex.Sample(src_smp, uv + float2( o.x,  o.y)).rgb;
        float3 col = (c0 + c1 + c2 + c3) * 0.25f;

        float lum = max(col.r, max(col.g, col.b));
        float soft = saturate((lum - threshold + 0.25f) / 0.5f);
        float weight = max(0.0f, lum - threshold) + 0.15f * soft * soft;
        float3 bloom = col * (weight / max(lum, 0.0001f));
        return float4(min(bloom, float3(8.0f, 8.0f, 8.0f)), 1.0f);
    }

    // 9-tap separable Gaussian blur (sigma ~ 2.0)
    static const float weights[5] = { 0.227027f, 0.1945946f, 0.1216216f, 0.054054f, 0.016216f };
    float2 dir = (passMode < 1.5f) ? float2(texelSize.x, 0.0f) : float2(0.0f, texelSize.y);

    float3 result = src_tex.Sample(src_smp, uv).rgb * weights[0];
    [unroll]
    for (int i = 1; i < 5; ++i) {
        float2 off = dir * (float)i * 1.25f;
        result += src_tex.Sample(src_smp, uv + off).rgb * weights[i];
        result += src_tex.Sample(src_smp, uv - off).rgb * weights[i];
    }
    return float4(result, 1.0f);
}
