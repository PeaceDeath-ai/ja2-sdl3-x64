Texture2D<float4> src_tex : register(t0, space2);
SamplerState      src_smp : register(s0, space2);

bool IsSentinel0021(float4 c) {
    return (c.r < 0.01f && abs(c.g - (1.0f / 63.0f)) < 0.008f && abs(c.b - (1.0f / 31.0f)) < 0.015f);
}

float4 ps_main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    uint w = 1u, h = 1u;
    src_tex.GetDimensions(w, h);
    float2 texSize = float2(max(1u, w), max(1u, h));
    float2 texPos = uv * texSize;

    // Nearest texel check for untouched world-viewport sentinel 0x0021
    int2 centerIdx = clamp(int2(floor(texPos)), int2(0, 0), int2((int)w - 1, (int)h - 1));
    float4 cCenter = src_tex.Load(int3(centerIdx, 0));
    if (IsSentinel0021(cCenter)) {
        discard;
    }

    // Sharp-Bilinear pixel-art upscaling: crisp texel interiors + 1px screen-space AA on edges
    float2 texelCenter = floor(texPos - 0.5f) + 0.5f;
    float2 f = texPos - texelCenter;
    float2 pxWidth = max(float2(0.001f, 0.001f), fwidth(texPos));
    float2 fSharp = saturate((f - 0.5f) / pxWidth + 0.5f);
    float2 sharpUV = (texelCenter + fSharp) / texSize;

    // Guard against bleeding sentinel 0x0021 into HUD borders
    int2 i0 = clamp(int2(floor(texelCenter)), int2(0, 0), int2((int)w - 1, (int)h - 1));
    int2 i1 = clamp(i0 + int2(1, 1), int2(0, 0), int2((int)w - 1, (int)h - 1));
    if (IsSentinel0021(src_tex.Load(int3(i0.x, i0.y, 0))) ||
        IsSentinel0021(src_tex.Load(int3(i1.x, i0.y, 0))) ||
        IsSentinel0021(src_tex.Load(int3(i0.x, i1.y, 0))) ||
        IsSentinel0021(src_tex.Load(int3(i1.x, i1.y, 0)))) {
        return float4(cCenter.rgb, 1.0f);
    }

    float4 c = src_tex.SampleLevel(src_smp, sharpUV, 0);
    return float4(c.rgb, 1.0f);
}
