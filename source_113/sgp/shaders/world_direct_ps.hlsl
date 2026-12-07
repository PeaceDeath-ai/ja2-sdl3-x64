// world_direct_ps.hlsl - pixel stage for the GPU world sprite pass (16bpp "direct" pool).
//
// WHY A SEPARATE SHADER
//   world_ps.hlsl serves the indexed 8bpp pool, whose texels are palette INDICES
//   that need a shade-grid lookup to become colour. The direct pool is the
//   opposite: the texels are already final colour. The atlas deliberately keeps
//   the two in separate page pools (SpriteAtlas.cpp m_IndexedPages / m_DirectPages)
//   precisely so a single draw call binds one payload format, so the two cannot be
//   multiplexed through one pixel stage.
//
// WHY THERE IS NO SHADE MATH HERE - THE MOST IMPORTANT THING IN THIS FILE
//   It is tempting to darken these sprites by shade level, and that would be wrong.
//   Shade is already baked into these pixels on the CPU side: 16bpp regions are
//   expanded through ConvertVObjectRegionTo16BPP() in vobject.cpp, which walks a
//   16bpp shade palette, and p16BPPObject[] holds one entry per (region, shade)
//   pair - Get16BPPObjectForIndex() matches on BOTH usRegionIndex and ubShadeLevel
//   for exactly that reason. By the time a direct sprite reaches the atlas, the
//   correct shade is in the RGB values.
//
//   Applying any brightness factor here would darken an already-shaded sprite a
//   second time, so a merc standing in shadow would be dimmer than the CPU blit it
//   is supposed to match. InShade is therefore deliberately ignored below. The
//   whole point of the shade grid for the indexed pool is parity with pShades[];
//   parity here comes from not touching the pixels at all.
//
// ATLAS ENCODING CONTRACT (must match SpriteAtlas.cpp exactly):
//   Direct pages are R8G8B8A8_UNORM. The uploader expands the source RGB565 to
//   full 8-bit channels and writes alpha 0xFF, so alpha is opaque throughout.
//   The same nearest sampler is used as the indexed pass: these are pixel-art
//   sprites and any filtering would soften them.
//
// SDL 3.4 binds every fragment texture as a texture+sampler PAIR via
// SDL_BindGPUFragmentSamplers, and a direct sprite needs only the page, so this
// shader declares a single pair. The indexed pass needs two because it also reads
// the shade grid. Slot 0 is the page in both, so the C++ side binds slot 0
// regardless of which pipeline is current.

Texture2D<float4> direct_tex   : register(t0, space2);  // R8G8B8A8_UNORM direct page
SamplerState      direct_smp   : register(s0, space2);
Texture2D<float4> sun_grid_tex : register(t1, space2);  // R8_UNORM 320x320 Sun Grid heights
SamplerState      sun_grid_smp : register(s1, space2);
Texture2D<float4> cloud_tex    : register(t2, space2);  // R8G8B8A8_UNORM seamless 512x512 cloud deck
SamplerState      cloud_smp    : register(s2, space2);
Texture2D<float4> normal_tex   : register(t3, space2);  // R8G8B8A8_UNORM tangent-space normal map page
SamplerState      normal_smp   : register(s3, space2);

struct GPULightData {
    float2 pos;
    float  radius;
    float  intensity;
    float4 color;
};

cbuffer LightConstants : register(b0, space3) {
    float4 ambient_light;
    uint   num_lights;
    float3 weather_params;
    GPULightData lights[48];
    float4 sun_params;
    float4 cam_params;
    float4 sun_color;
};

struct PS_INPUT {
    float4 pos      : SV_Position;
    float2 uv       : TEXCOORD0;
    nointerpolation uint shade   : TEXCOORD1;  // upper byte = damage level
    nointerpolation uint palette : TEXCOORD2;  // ignored, no palette for direct sprites
    float2 localUV  : TEXCOORD3;
    float2 pixelPos : TEXCOORD4;
    nointerpolation uint outline : TEXCOORD5;
};

float ignNoise(float2 screenPos) {
    return frac(52.9829189f * frac(dot(screenPos, float2(0.06711056f, 0.00583715f))));
}

// 4x4 ordered dither matrix (0..1) for the roof dissolve (see world_ps.hlsl).
static const float kBayer4x4[16] = {
     0.0f,  8.0f,  2.0f, 10.0f,
    12.0f,  4.0f, 14.0f,  6.0f,
     3.0f, 11.0f,  1.0f,  9.0f,
    15.0f,  7.0f, 13.0f,  5.0f
};

float Bayer4x4(float2 screenPx) {
    int2 ip = (int2)screenPx & 3;
    return (kBayer4x4[ip.y * 4 + ip.x] + 0.5f) * 0.0625f;
}

// Material-aware specular for vertical walls (see world_ps.hlsl). The 16bpp pool
// is used by roofs and walls alike, so the elevation marker plus the albedo tint
// are the only available hints: bluish glass glints sharply, neutral metal
// moderately, warm masonry keeps the plain term.
void ApplyMaterialSpecular(float3 albedo, inout float specStrength, inout float specPow) {
    float mx = max(albedo.r, max(albedo.g, albedo.b));
    float mn = min(albedo.r, min(albedo.g, albedo.b));
    float sat = (mx > 0.001f) ? (mx - mn) / mx : 0.0f;
    float glassMask = saturate((albedo.b - albedo.r * 1.08f) * 7.0f) *
                      saturate((albedo.b - albedo.g * 0.96f) * 9.0f);
    float metalMask = (1.0f - saturate(sat * 4.5f)) * smoothstep(0.10f, 0.40f, mx) * (1.0f - glassMask);
    specStrength *= 1.0f + glassMask * 1.10f + metalMask * 0.50f;
    specPow = lerp(specPow, lerp(34.0f, 78.0f, glassMask), saturate(glassMask + metalMask * 0.45f));
}

float GridRayLit(float2 gridPos, float2 dir, float tanElev, float gridSize, float rayZ, float selfSkip, float startBias) {
    float invGrid = 1.0f / max(1.0f, gridSize);
    float minVis = 1.0f;
    [loop]
    for (int k = 1; k <= 38; ++k) {
        float stepCells = 0.16f + startBias + (float)k * 0.25f;
        if (stepCells < selfSkip) continue;
        float2 sp = gridPos + dir * stepCells;
        if (sp.x < 0.0f || sp.y < 0.0f || sp.x >= gridSize || sp.y >= gridSize) break;
        float h = sun_grid_tex.SampleLevel(sun_grid_smp, sp * invGrid, 0).r * 255.0f;
        float rayHeight = rayZ + stepCells * 20.0f * tanElev;
        if (h > rayHeight + 2.0f) {
            float occ = saturate((h - (rayHeight + 2.0f)) / 14.0f);
            minVis = min(minVis, 1.0f - occ);
            if (minVis <= 0.01f) return 0.0f;
        }
    }
    return minVis;
}

float2 ScreenToGrid(float2 px) {
    float dSX = px.x - cam_params.z;
    float dSY = px.y - cam_params.w;
    float dCX = (dSX + 2.0f * dSY) * 0.25f;
    float dCY = (2.0f * dSY - dSX) * 0.25f;
    return float2(cam_params.x + dCX * 0.1f, cam_params.y + dCY * 0.1f);
}

float ComputeSunVisibility(float2 pixelPos, float2 fragCoord, float rayZ, float selfSkip) {
    if (sun_params.w <= 0.01f) return 1.0f;
    float2 gridPos = ScreenToGrid(pixelPos);
    float gSize = sun_color.w;
    if (gridPos.x < 0.0f || gridPos.y < 0.0f || gridPos.x >= gSize || gridPos.y >= gSize) return 1.0f;

    float2 dir = sun_params.xy;
    float2 perp = float2(-dir.y, dir.x);
    float jit = (ignNoise(fragCoord) - 0.5f) * 0.20f;

    float vC = GridRayLit(gridPos,                           dir, sun_params.z,         gSize, rayZ, selfSkip, 0.04f + jit);
    float vL = GridRayLit(gridPos - perp * 0.56f,            dir, sun_params.z * 0.96f, gSize, rayZ, selfSkip, 0.10f + jit);
    float vR = GridRayLit(gridPos + perp * 0.56f,            dir, sun_params.z * 1.04f, gSize, rayZ, selfSkip, 0.00f + jit);
    float vF = GridRayLit(gridPos + dir * 0.42f + perp * 0.18f, dir, sun_params.z * 0.98f, gSize, rayZ, selfSkip, 0.06f + jit);
    float vB = GridRayLit(gridPos - dir * 0.42f - perp * 0.18f, dir, sun_params.z * 1.02f, gSize, rayZ, selfSkip, 0.14f + jit);
    return (vC * 0.30f + vL * 0.18f + vR * 0.18f + vF * 0.17f + vB * 0.17f);
}

// Contact ambient occlusion from the Sun Grid height map (see terrain_ps.hlsl).
// Ground fragments darken next to walls/props, vertical fragments get a soft
// footing gradient, so buildings read as sunk into the earth.
float ComputeContactAO(float2 gridP, float gSize) {
    float invGrid = 1.0f / max(1.0f, gSize);
    float nearAO = 0.0f;
    float farAO  = 0.0f;
    [unroll]
    for (int i = 0; i < 8; ++i) {
        float ang = (float)i * 0.78539816f;
        float2 d  = float2(cos(ang), sin(ang));
        float2 sN = gridP + d * 0.55f;
        float2 sF = gridP + d * 1.15f;
        float hN = 0.0f, hF = 0.0f;
        if (sN.x >= 0.0f && sN.y >= 0.0f && sN.x < gSize && sN.y < gSize)
            hN = sun_grid_tex.SampleLevel(sun_grid_smp, sN * invGrid, 0).r * 255.0f;
        if (sF.x >= 0.0f && sF.y >= 0.0f && sF.x < gSize && sF.y < gSize)
            hF = sun_grid_tex.SampleLevel(sun_grid_smp, sF * invGrid, 0).r * 255.0f;
        nearAO += smoothstep(8.0f, 46.0f, hN);
        farAO  += smoothstep(8.0f, 46.0f, hF);
    }
    nearAO /= 8.0f;
    farAO  /= 8.0f;
    float occl = saturate(nearAO * 0.78f + farAO * 0.42f);
    return 1.0f - occl * 0.52f;
}

float PointLightVisible(float2 pixelGrid, float2 lightScreenPos, float gridSize) {
    float2 lightGrid = ScreenToGrid(lightScreenPos);
    float2 delta = lightGrid - pixelGrid;
    float distCells = length(delta);
    if (distCells < 0.35f) return 1.0f;

    float invGrid = 1.0f / max(1.0f, gridSize);
    int steps = min(22, max(4, (int)ceil(distCells * 2.4f)));
    float tStart = 0.25f / distCells;
    float tEnd   = 1.0f - (0.25f / distCells);
    if (tEnd <= tStart) return 1.0f;

    float maxBlock = 0.0f;
    [loop]
    for (int s = 0; s < steps; ++s) {
        float t = lerp(tStart, tEnd, ((float)s + 0.5f) / (float)steps);
        float2 sp = pixelGrid + delta * t;
        if (sp.x < 0.0f || sp.y < 0.0f || sp.x >= gridSize || sp.y >= gridSize) continue;
        float h = sun_grid_tex.SampleLevel(sun_grid_smp, sp * invGrid, 0).g * 255.0f;
        maxBlock = max(maxBlock, smoothstep(18.0f, 32.0f, h));
        if (maxBlock >= 0.98f) return 0.0f;
    }
    return 1.0f - maxBlock;
}

float dmgHash(float2 p) {
    p = frac(p * float2(123.34f, 456.21f));
    p += dot(p, p + 45.32f);
    return frac(p.x * p.y);
}

float dmgNoise(float2 p) {
    float2 i = floor(p);
    float2 f = frac(p);
    float2 u = f * f * (3.0f - 2.0f * f);
    return lerp(lerp(dmgHash(i), dmgHash(i + float2(1.0f, 0.0f)), u.x),
                lerp(dmgHash(i + float2(0.0f, 1.0f)), dmgHash(i + float2(1.0f, 1.0f)), u.x), u.y);
}

float3 ComputeRainRipples(float2 gridP, float timeSec) {
    float2 totalGrad = float2(0.0f, 0.0f);
    float totalRing = 0.0f;
    [unroll]
    for (int layer = 0; layer < 2; ++layer) {
        float scale = (layer == 0) ? 3.4f : 4.9f;
        float speed = (layer == 0) ? 1.55f : 1.95f;
        float2 p = gridP * scale + float2((float)layer * 17.3f, (float)layer * 9.1f);
        float2 cell = floor(p);
        float2 f = frac(p) - 0.5f;
        float seed = dmgHash(cell);
        float2 dropCenter = float2(dmgHash(cell + float2(13.7f, 29.1f)), dmgHash(cell + float2(41.3f, 7.9f))) - 0.5f;
        dropCenter *= 0.45f;
        float t = frac(timeSec * speed + seed);
        float2 dVec = f - dropCenter;
        float dist = length(dVec);
        float radius = t * 0.46f;
        float ring = exp(-pow((dist - radius) * 26.0f, 2.0f)) * (1.0f - t) * smoothstep(0.0f, 0.12f, t);
        float2 dir = dVec / max(0.001f, dist);
        totalGrad += dir * (ring * ((dist < radius) ? -1.0f : 1.0f));
        totalRing += ring;
    }
    return float3(totalGrad, saturate(totalRing));
}

// Multi-layer volumetric cloud shadow state:
// x = cloudTrans (combined soft transmittance), y = coreDepth (deep shadow sky-reflex),
// z = litBreakRim (sunlit cloud edges & translucent breaks), w = cirrusVeil
float4 ComputeCloudShadowState(float2 sunSamplePos) {
    float cloudCover = weather_params.y;
    if (cloudCover <= 0.01f) return float4(1.0f, 0.0f, 0.0f, 0.0f);
    float timeSec = weather_params.x;

    float2 dScreen = sunSamplePos - cam_params.zw;
    float2 worldPx = dScreen + float2(20.0f * (cam_params.x - cam_params.y),
                                      10.0f * (cam_params.x + cam_params.y));

    float2 sunScr = float2(2.0f * sun_params.x - 2.0f * sun_params.y,
                           sun_params.x + sun_params.y);
    float2 sunDirScr = sunScr * rsqrt(max(0.0001f, dot(sunScr, sunScr)));
    float invTan = 1.0f / max(0.30f, sun_params.z);

    float2 pLow = float2(worldPx.x * 0.945f - worldPx.y * 0.326f,
                         worldPx.x * 0.326f + worldPx.y * 0.945f);
    float2 sLow = float2(sunDirScr.x * 0.945f - sunDirScr.y * 0.326f,
                         sunDirScr.x * 0.326f + sunDirScr.y * 0.945f);
    float2 uvLow = pLow / 2900.0f
                 + sLow * (0.045f * invTan)
                 + float2(timeSec * 0.0085f, timeSec * 0.0026f);

    float2 uvLit = uvLow + sLow * (0.014f * invTan);

    float2 pHigh = float2(worldPx.x * 0.839f + worldPx.y * 0.545f,
                          -worldPx.x * 0.545f + worldPx.y * 0.839f);
    float2 sHigh = float2(sunDirScr.x * 0.839f + sunDirScr.y * 0.545f,
                          -sunDirScr.x * 0.545f + sunDirScr.y * 0.839f);
    float2 uvHigh = pHigh / 1550.0f
                  + sHigh * (0.085f * invTan)
                  + float2(timeSec * 0.020f, -timeSec * 0.006f);

    float4 cLow  = cloud_tex.SampleLevel(cloud_smp, uvLow, 0);
    float  litR  = cloud_tex.SampleLevel(cloud_smp, uvLit, 0).r;
    float4 cHigh = cloud_tex.SampleLevel(cloud_smp, uvHigh, 0);

    float shape       = cLow.r * 0.82f + cHigh.r * 0.18f;
    float edgeNoise   = lerp(cLow.a, cHigh.a, 0.45f) - 0.5f;
    float edgePerturb = edgeNoise * 0.24f;

    float lowThresh  = lerp(0.68f, 0.10f, cloudCover);
    float lowDensity = smoothstep(lowThresh - 0.18f, lowThresh + 0.20f, shape + edgePerturb);
    float lowTrans   = 1.0f - lowDensity * lerp(0.50f, 0.68f, cloudCover);

    float awayFromSun = saturate((litR - cLow.r) * 3.8f + 0.50f);
    float coreDepth   = saturate(cLow.b * lowDensity * lerp(0.65f, 1.30f, awayFromSun));

    float litBreakRim = saturate((cLow.r - litR) * 4.5f) * lowDensity * (1.0f - lowDensity);

    float highThresh  = lerp(0.56f, 0.10f, cloudCover);
    float highDensity = smoothstep(highThresh - 0.18f, highThresh + 0.20f, cHigh.g + edgeNoise * 0.14f);
    float highTrans   = 1.0f - highDensity * lerp(0.14f, 0.24f, cloudCover);

    float cloudTrans = lowTrans * highTrans;
    return float4(cloudTrans, coreDepth, litBreakRim, highDensity * (1.0f - lowDensity * 0.5f));
}

float ComputeSunShafts(float2 gridPos, float gSize, float cloudTrans) {
    float invGrid = 1.0f / max(1.0f, gSize);
    float openAir = 0.0f;
    [unroll]
    for (int s = 1; s <= 4; ++s) {
        float stepC = (float)s * 1.4f;
        float2 sp = gridPos + sun_params.xy * stepC;
        if (sp.x >= 0.0f && sp.y >= 0.0f && sp.x < gSize && sp.y < gSize) {
            float h = sun_grid_tex.SampleLevel(sun_grid_smp, sp * invGrid, 0).r * 255.0f;
            float airH = 16.0f + stepC * 16.0f * sun_params.z;
            openAir += 0.25f * smoothstep(airH + 14.0f, airH - 10.0f, h);
        } else {
            openAir += 0.25f;
        }
    }
    float lowSun = saturate(1.22f - sun_params.z * 0.65f);
    return openAir * cloudTrans * lowSun;
}

// ACES filmic tonemapping curve for cinematic HDR look
float3 ACESFilm(float3 x) {
    float a = 2.51f;
    float b = 0.03f;
    float c = 2.43f;
    float d = 0.59f;
    float e = 0.14f;
    return saturate((x * (a * x + b)) / (x * (c * x + d) + e));
}

float4 ps_main(PS_INPUT input) : SV_Target {
    // Smooth roof dissolve (renderworld.cpp): see world_ps.hlsl for the encoding.
    if ((input.outline & 0x10000000u) != 0u) {
        uint fadeOpacity = (input.outline >> 24u) & 0xFu;
        if (fadeOpacity == 0u || Bayer4x4(input.pos.xy) >= (float)fadeOpacity / 15.0f) {
            discard;
        }
    }

    bool isHdRgba = (input.outline & 0x80000u) != 0u;
    float2 sampleUV = input.uv;
    if (!isHdRgba) {
        uint dw = 1u, dh = 1u;
        direct_tex.GetDimensions(dw, dh);
        float2 dSize = float2(max(1u, dw), max(1u, dh));
        float2 dPos = input.uv * dSize;
        float2 dCenter = floor(dPos - 0.5f) + 0.5f;
        float2 dFrac = dPos - dCenter;
        float2 dWidth = max(float2(0.001f, 0.001f), fwidth(dPos));
        sampleUV = (dCenter + saturate((dFrac - 0.5f) / dWidth + 0.5f)) / dSize;
    }

    float4 baseColor = direct_tex.Sample(direct_smp, sampleUV);
    if (baseColor.a < 0.05f) {
        discard;
    }
    if (isHdRgba) {
        uint shadeLvl = input.shade & 0xFFu;
        float shadeMul = lerp(1.0f, 0.35f, saturate((float)shadeLvl / 15.0f));
        baseColor.rgb *= shadeMul;
    }
    if ((input.outline & 0x20000u) != 0u) {
        return float4(baseColor.rgb * 1.30f, baseColor.a);
    }
    uint dmgLevel = (input.shade >> 8u) & 0xFFu;
    if (dmgLevel > 0u) {
        float2 dp = input.localUV * 10.0f;
        float n = dmgNoise(dp) * 0.65f + dmgNoise(dp * 2.3f) * 0.35f;
        float crack = abs(dmgNoise(dp * 1.8f) - 0.5f);
        float fissure = 1.0f - smoothstep(0.015f, (dmgLevel > 1u) ? 0.09f : 0.05f, crack);
        float soot = smoothstep(0.35f, 0.85f, n) * ((dmgLevel > 1u) ? 0.65f : 0.42f);
        if (dmgLevel > 1u && crack < 0.022f && n > 0.58f) {
            discard;
        }
        baseColor.rgb *= (1.0f - soot) * (1.0f - fissure * 0.72f);
    }
    uint elevRaw = (input.shade >> 16u) & 0xFFu;
    float baseLuma = dot(baseColor.rgb, float3(0.299f, 0.587f, 0.114f));
    float2 lumaGrad = clamp(float2(ddx(baseLuma), ddy(baseLuma)), -0.14f, 0.14f);
    float normalGain = (elevRaw == 255u) ? 3.6f : 2.4f;
    float3 surfNormal = normalize(float3(-lumaGrad.x * normalGain, -lumaGrad.y * normalGain, 1.0f));
    if (isHdRgba) {
        float3 nSample = normal_tex.Sample(normal_smp, sampleUV).xyz * 2.0f - 1.0f;
        surfNormal = normalize(float3(nSample.x, nSample.y, max(0.25f, nSample.z)));
    }
    float3 viewDir3 = float3(0.0f, 0.25f, 0.968f);
    float wetness = 0.0f;
    float puddleMask = 0.0f;

    float2 sunSamplePos = input.pixelPos;
    if (elevRaw == 255u) {
        float vertH = (1.0f - saturate(input.localUV.y)) * 24.0f;
        sunSamplePos.y += vertH * 0.45f;
    } else if (elevRaw > 0u) {
        sunSamplePos.y += (float)elevRaw;
    }
    float2 gridP = ScreenToGrid(sunSamplePos);

    // Contact AO: ground darkens near wall footings, verticals darken towards their base.
    if (elevRaw == 0u) {
        baseColor.rgb *= ComputeContactAO(gridP, sun_color.w);
    } else if (elevRaw == 255u) {
        float foot = saturate((input.localUV.y - 0.62f) / 0.38f);
        baseColor.rgb *= lerp(1.0f, 0.80f, foot * foot);
    }

    if (sun_params.w > 0.01f) {
        float baseRayZ = 6.0f;
        float selfSkip = 0.0f;
        if (elevRaw == 255u) {
            float vertH = (1.0f - saturate(input.localUV.y)) * 24.0f;
            baseRayZ = 10.0f + vertH * 0.72f;
            selfSkip = 1.15f;
        } else if (elevRaw > 0u) {
            baseRayZ = (float)elevRaw + 8.0f;
        }

        float sunVis = ComputeSunVisibility(sunSamplePos, input.pos.xy, baseRayZ, selfSkip);
        float4 cloudState = ComputeCloudShadowState(sunSamplePos);
        float cloudTrans  = cloudState.x;
        float coreDepth   = cloudState.y;
        float litBreakRim = cloudState.z;
        float cirrusVeil  = cloudState.w;
        float effectiveSun = saturate(sunVis * cloudTrans + litBreakRim * sunVis * 0.08f);

        float weatherKind = floor(weather_params.z + 0.01f);
        float lightning = saturate(frac(weather_params.z) / 0.95f);
        float lumBoost = saturate((sun_params.w - 0.52f) / 0.60f);
        float nightFactor = saturate(max((sun_color.b / max(0.01f, sun_color.r) - 1.12f) * 3.0f, 1.0f - lumBoost));

        float shadeFloor = lerp(0.20f, 0.36f, lumBoost);
        float directBoost = lerp(0.46f, 1.12f, lumBoost);
        float cloudCoverAmt = saturate(1.0f - cloudTrans);
        float softFloor = lerp(shadeFloor, lerp(shadeFloor, directBoost * 0.48f, 0.24f), cloudCoverAmt * (1.0f - nightFactor));
        float shadowFactor = lerp(softFloor, directBoost, effectiveSun);

        float lumaOrig = dot(baseColor.rgb, float3(0.299f, 0.587f, 0.114f));
        float3 outerSkyShadow = lerp(float3(0.78f, 0.87f, 1.09f), float3(0.45f, 0.60f, 1.08f), nightFactor);
        float3 deepSkyReflex  = lerp(float3(0.66f, 0.77f, 1.14f), float3(0.38f, 0.50f, 1.14f), nightFactor);
        float  reflexWeight   = saturate(coreDepth * 0.85f + cirrusVeil * 0.18f);
        float3 skyShadowTint  = lerp(outerSkyShadow, deepSkyReflex, reflexWeight);
        float3 tint = lerp(skyShadowTint, sun_color.rgb, effectiveSun);

        if (nightFactor > 0.01f) {
            float3 moonMono = lumaOrig * float3(0.68f, 0.82f, 1.16f);
            baseColor.rgb = lerp(baseColor.rgb, moonMono, nightFactor * (1.0f - effectiveSun * 0.45f) * 0.48f);
        }

        baseColor.rgb *= shadowFactor * tint;

        float timeSecW = weather_params.x;
        wetness = (weatherKind >= 0.8f && weatherKind < 2.5f) ? ((weatherKind >= 1.5f) ? 1.0f : 0.72f) : 0.0f;
        if (wetness > 0.01f) {
            float puddleNoise = dmgNoise(gridP * 0.55f) * 0.65f + dmgNoise(gridP * 1.4f) * 0.35f;
            puddleMask = smoothstep(0.46f, 0.72f, puddleNoise) * wetness * ((elevRaw == 0u) ? 1.0f : 0.35f);
            baseColor.rgb *= (1.0f - wetness * 0.12f - puddleMask * 0.14f);
            if (puddleMask > 0.05f) {
                float3 rip = ComputeRainRipples(gridP, timeSecW);
                surfNormal = normalize(surfNormal + float3(rip.xy * (0.48f * puddleMask), 0.0f));
                baseColor.rgb += float3(0.14f, 0.17f, 0.22f) * (rip.z * puddleMask * 0.18f * max(0.35f, shadowFactor));
            }
        }

        float isWaterTile = (elevRaw == 0u) ? saturate((baseColor.b - baseColor.r * 1.20f - 0.025f) * 8.0f) * saturate((baseColor.b - baseColor.g * 1.02f) * 10.0f) : 0.0f;
        if (isWaterTile > 0.05f) {
            float w1 = dmgNoise(gridP * 2.4f + float2(timeSecW * 0.45f, timeSecW * 0.22f));
            float w2 = dmgNoise(gridP * 4.1f + float2(-timeSecW * 0.30f, timeSecW * 0.38f));
            surfNormal = normalize(surfNormal + float3((w1 - 0.5f) * 0.55f * isWaterTile, (w2 - 0.5f) * 0.55f * isWaterTile, 0.0f));
            puddleMask = max(puddleMask, isWaterTile * 0.85f);
        }

        float2 sunScr2 = float2(2.0f * sun_params.x - 2.0f * sun_params.y, sun_params.x + sun_params.y);
        float2 sunDir2 = sunScr2 * rsqrt(max(0.0001f, dot(sunScr2, sunScr2)));
        float3 sunVec3 = normalize(float3(sunDir2.x, sunDir2.y, max(0.32f, sun_params.z)));
        float  microRelief = lerp(0.84f, 1.18f, saturate(dot(surfNormal, sunVec3) * 0.5f + 0.5f));
        float3 halfSun = normalize(sunVec3 + viewDir3);
        float  specPow = lerp(18.0f, 52.0f, puddleMask);
        float  specStrength = (0.045f + wetness * 0.11f + puddleMask * 0.22f + ((elevRaw == 255u) ? 0.055f : 0.0f)) * effectiveSun * (1.0f - nightFactor * 0.6f);
        // Material-aware highlight: vertical walls only, and never on HD RGBA
        // sprites (bit 0x80000 means "HD" here, not "merc").
        if (!isHdRgba && elevRaw == 255u) {
            ApplyMaterialSpecular(baseColor.rgb, specStrength, specPow);
        }
        float  specRaw = pow(saturate(dot(surfNormal, halfSun)), specPow);
        baseColor.rgb = baseColor.rgb * lerp(1.0f, microRelief, 0.45f + 0.55f * effectiveSun) + sun_color.rgb * (specRaw * specStrength);

        float3 skyBounce = float3(0.014f, 0.028f, 0.064f) * (lumaOrig * (1.0f - nightFactor) * (cloudCoverAmt * 0.45f + coreDepth * 0.45f));
        baseColor.rgb += skyBounce;

        if (nightFactor < 0.85f && weatherKind < 1.5f) {
            float shafts = ComputeSunShafts(gridP, sun_color.w, saturate(cloudTrans + litBreakRim * 0.22f));
            baseColor.rgb += sun_color.rgb * (shafts * sunVis * (1.0f - nightFactor) * (0.10f + litBreakRim * 0.06f));
        }

        if (weatherKind >= 2.5f && weatherKind < 3.5f) {
            float timeSec = weather_params.x;
            float sandWave = dmgNoise(gridP * 0.14f + float2(timeSec * 0.42f, timeSec * 0.16f));
            baseColor.rgb = lerp(baseColor.rgb, float3(0.78f, 0.60f, 0.36f), sandWave * 0.24f);
        } else if (weatherKind >= 3.5f) {
            float frostNoise = dmgNoise(gridP * 0.25f);
            baseColor.rgb = lerp(baseColor.rgb, float3(0.84f, 0.90f, 0.98f), frostNoise * 0.16f);
        }

        if (lightning > 0.01f) {
            baseColor.rgb += float3(0.80f, 0.90f, 1.18f) * (lightning * (0.28f + 0.55f * sunVis + puddleMask * 0.28f * specRaw));
        }

        float depthHaze = smoothstep(0.35f, 0.98f, input.pos.z);
        float hazeAmt = depthHaze * (0.030f + cloudCoverAmt * 0.045f + wetness * 0.075f) * (1.0f - nightFactor * 0.4f);
        float3 hazeCol = lerp(float3(0.62f, 0.74f, 0.90f), float3(0.36f, 0.44f, 0.56f), wetness);
        baseColor.rgb = lerp(baseColor.rgb, hazeCol * max(0.35f, shadowFactor), saturate(hazeAmt));
    }
    if (ambient_light.a > 0.5f && num_lights > 0u) {
        float gSize = sun_color.w;
        float3 dynLight = float3(0.0f, 0.0f, 0.0f);
        bool isRoofFrag = (elevRaw > 0u && elevRaw < 250u);
        uint count = min(num_lights, 48u);
        for (uint i = 0u; i < count; ++i) {
            if (isRoofFrag && lights[i].color.a < 0.75f) continue;
            // Distance in logical canvas pixels, matching the light centre space
            // (SV_Position is swapchain-scaled and misplaces the halo).
            float dist = distance(input.pixelPos, lights[i].pos);
            if (dist < lights[i].radius && lights[i].radius > 0.0f) {
                float normD = dist / lights[i].radius;
                float atten = pow(saturate(1.0f - normD), 2.15f);
                float vis = PointLightVisible(gridP, lights[i].pos, gSize);
                if (isRoofFrag) vis *= 0.20f;
                float3 toL3 = normalize(float3(lights[i].pos - input.pixelPos, 32.0f));
                float lDiff = lerp(0.78f, 1.24f, saturate(dot(surfNormal, toL3) * 0.5f + 0.5f));
                float3 halfL = normalize(toL3 + viewDir3);
                float lSpec = pow(saturate(dot(surfNormal, halfL)), lerp(14.0f, 40.0f, puddleMask));
                float lSpecBoost = (0.06f + wetness * 0.16f + puddleMask * 0.28f) * lSpec;
                dynLight += lights[i].color.rgb * (atten * lights[i].intensity * vis * lDiff * (1.0f + lSpecBoost));
            }
        }
        baseColor.rgb = baseColor.rgb + dynLight * baseColor.rgb;
    }
    return baseColor;
}
