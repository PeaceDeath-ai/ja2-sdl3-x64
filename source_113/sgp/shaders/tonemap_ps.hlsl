Texture2D<float4> scene_tex : register(t0, space2);
SamplerState      scene_smp : register(s0, space2);
Texture2D<float4> bloom_tex : register(t1, space2);
SamplerState      bloom_smp : register(s1, space2);
Texture2D<float>  depth_tex : register(t2, space2);
SamplerState      depth_smp : register(s2, space2);

cbuffer TonemapParams : register(b0, space3) {
    float bloomIntensity;
    float exposure;
    float enableACES;
    float aoStrength;
};

float3 ACESFilm(float3 x) {
    float a = 2.51f;
    float b = 0.03f;
    float c = 2.43f;
    float d = 0.59f;
    float e = 0.14f;
    return saturate((x * (a * x + b)) / (x * (c * x + d) + e));
}

float ComputeScreenSpaceAO(float2 uv, float4 pos) {
    float dC = depth_tex.SampleLevel(depth_smp, uv, 0);
    if (dC <= 0.0001f || dC >= 0.9999f) {
        return 1.0f;
    }

    uint dw = 1u, dh = 1u;
    depth_tex.GetDimensions(dw, dh);
    float2 texel = 1.0f / float2(max(1u, dw), max(1u, dh));

    // Interleaved gradient noise rotates the 8-tap kernel per pixel to eliminate banding
    float ang = frac(52.9829189f * frac(dot(pos.xy, float2(0.06711056f, 0.00583715f)))) * 6.2831853f;
    float ca = cos(ang);
    float sa = sin(ang);

    static const float2 kOffsets[8] = {
        float2( 1.00f,  0.00f) * 4.5f,
        float2(-1.00f,  0.00f) * 4.5f,
        float2( 0.00f,  1.00f) * 4.5f,
        float2( 0.00f, -1.00f) * 4.5f,
        float2( 0.71f,  0.71f) * 9.5f,
        float2(-0.71f,  0.71f) * 9.5f,
        float2( 0.71f, -0.71f) * 9.5f,
        float2(-0.71f, -0.71f) * 9.5f
    };

    float occ = 0.0f;
    [unroll]
    for (int i = 0; i < 8; ++i) {
        float2 o = kOffsets[i];
        float2 rot = float2(o.x * ca - o.y * sa, o.x * sa + o.y * ca);
        float dS = depth_tex.SampleLevel(depth_smp, uv + rot * texel, 0);
        float diff = dC - dS;
        if (diff > 0.0004f && diff < 0.032f) {
            float rangeFade = 1.0f - smoothstep(0.010f, 0.032f, diff);
            occ += smoothstep(0.0004f, 0.0055f, diff) * rangeFade;
        }
    }

    return 1.0f - saturate((occ * (1.0f / 8.0f)) * aoStrength);
}

float3 ApplyCAS(float2 uv, float3 center) {
    uint sw = 1u, sh = 1u;
    scene_tex.GetDimensions(sw, sh);
    float2 texel = 1.0f / float2(max(1u, sw), max(1u, sh));

    float3 n = scene_tex.SampleLevel(scene_smp, uv + float2(0.0f, -texel.y), 0).rgb;
    float3 s = scene_tex.SampleLevel(scene_smp, uv + float2(0.0f,  texel.y), 0).rgb;
    float3 w = scene_tex.SampleLevel(scene_smp, uv + float2(-texel.x, 0.0f), 0).rgb;
    float3 e = scene_tex.SampleLevel(scene_smp, uv + float2( texel.x, 0.0f), 0).rgb;

    float3 minRGB = min(center, min(min(n, s), min(w, e)));
    float3 maxRGB = max(center, max(max(n, s), max(w, e)));
    float3 ampRGB = saturate(min(minRGB, 2.0f - maxRGB) / max(maxRGB, float3(1e-4f, 1e-4f, 1e-4f)));
    // Mild CAS (-0.07) damped on extreme 1px UI text edges to prevent shimmer over animated world backgrounds
    float edgeSpan = max(maxRGB.r - minRGB.r, max(maxRGB.g - minRGB.g, maxRGB.b - minRGB.b));
    float uiDamp = 1.0f - smoothstep(0.35f, 0.75f, edgeSpan) * 0.75f;
    float3 weight = sqrt(ampRGB) * (-0.07f * uiDamp);
    return saturate((center + (n + s + w + e) * weight) / (1.0f + 4.0f * weight));
}

float4 ps_main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    float3 scene = scene_tex.Sample(scene_smp, uv).rgb;
    scene = ApplyCAS(uv, scene);
    float3 bloom = bloom_tex.Sample(bloom_smp, uv).rgb;

    if (aoStrength > 0.01f) {
        scene *= ComputeScreenSpaceAO(uv, pos);
    }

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

    // Subtle cinematic split-toning: cool shadow depth + warm sunlit highlights
    float luma = dot(hdr, float3(0.299f, 0.587f, 0.114f));
    float3 shadowTint = float3(0.95f, 0.98f, 1.05f);
    float3 hiTint     = float3(1.03f, 1.01f, 0.96f);
    hdr *= lerp(shadowTint, hiTint, smoothstep(0.15f, 0.75f, luma));

    return float4(saturate(hdr), 1.0f);
}
