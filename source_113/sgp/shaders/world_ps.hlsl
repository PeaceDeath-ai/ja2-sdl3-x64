// world_ps.hlsl - pixel stage for the GPU world sprite pass (indexed 8bpp pool).
//
// SCOPE: this shader renders ONLY the indexed (8bpp) sprite atlas pool. The 16bpp
// "direct" pool already holds final colour and will use a separate, simpler shader
// later; do not try to multiplex both pools through this one, the atlas splits them
// precisely so that each draw call binds a single payload format.
//
// ATLAS ENCODING CONTRACT (must match SpriteAtlas.cpp exactly):
//   Indexed atlas pages are R16_UNORM. Each texel holds a 16-bit value:
//       0      -> fully transparent sentinel
//       1..256 -> opaque, real 8bpp palette index is (value - 1)
//   Zero is a collision-free sentinel because a plain 8bpp index would clash with
//   index 0, which is a legitimate opaque colour in JA2 palettes.
//
// SHADE GRID ENCODING CONTRACT (must match GPURenderer.cpp exactly):
//   The grid is B5G6R5_UNORM, 256 texels wide, `shade_rows` deep. It is NOT a
//   palette grid: each registered VObject owns kWorldShadeLevels (16) consecutive
//   rows, one per real JA2 shade level, holding a verbatim copy of that VObject's
//   pShades[0..15] tables. Row index for a sprite is therefore:
//
//       row = palette_slot * 16 + shade_level
//
//   so the shading lookup is a single texel fetch. There is deliberately NO colour
//   arithmetic here any more.
//
//   WHY B5G6R5 AND NOT RGBA8:
//   The game frame is a 16bpp 5-6-5 surface (video.cpp:2643, masks
//   0xF800/0x07E0/0x001F). The hardware therefore re-expands 5/6/5 bits by bit
//   replication, so R5=31 surfaces as 248 rather than 255. Storing full 8-bit colour
//   in the grid would preserve precision the framebuffer physically does not have,
//   and every shaded pixel would come out slightly brighter than the CPU blit it is
//   meant to match. Measured over 225 samples: RGBA8 grid deviates on 186 of them
//   (worst case 7/255), B5G6R5 grid on 0. This is a correctness requirement, not a
//   memory optimisation.
//
//   WHY THE GRID IS A VERBATIM COPY OF pShades[]:
//   Those tables are what the CPU blitter reads (pShadeCurrent == pShades[level]),
//   so copying them makes the GPU pixel-exact by construction. Recomputing them in
//   the shader would mean re-deriving Create16BPPPaletteShaded, which divides by
//   256 rather than 255 and applies BLACK_SUBSTITUTE - easy to get subtly wrong.

// SDL 3.4 has no separate "bind fragment textures" call: every fragment texture is
// bound as a texture+sampler PAIR via SDL_BindGPUFragmentSamplers. Two textures
// therefore mean two pairs, hence two samplers (s0 for the atlas, s1 for the shade
// grid). Declaring a single shared sampler would not match how SDL allocates
// binding slots.
Texture2D<float4> atlas_tex    : register(t0, space2);  // R16_UNORM indexed page
SamplerState      atlas_smp    : register(s0, space2);
Texture2D<float4> shade_tex    : register(t1, space2);  // B5G6R5_UNORM shade grid
SamplerState      shade_smp    : register(s1, space2);
Texture2D<float4> sun_grid_tex : register(t2, space2);  // R8_UNORM 320x320 Sun Grid heights
SamplerState      sun_grid_smp : register(s2, space2);
Texture2D<float4> cloud_tex    : register(t3, space2);  // R8G8B8A8_UNORM seamless 512x512 cloud deck
SamplerState      cloud_smp    : register(s3, space2);

// SDL 3.4 DXIL binding order: pixel-shader uniform buffers live in (b, space3),
// NOT space0. Fed with SDL_PushGPUFragmentUniformData(cmd, slot 0, ...). There is no
// SDL_SetGPUUniformBuffer in this SDL version. Keep the C++ struct in sync.
cbuffer PSConstants : register(b0, space3) {
    uint shade_rows;   // offset 0  - TOTAL grid rows, i.e. textures height
    uint shade_levels; // offset 4  - rows per palette, kWorldShadeLevels (16)
};

struct GPULightData {
    float2 pos;
    float  radius;
    float  intensity;
    float4 color;
};

cbuffer LightConstants : register(b1, space3) {
    float4 ambient_light; // RGB color, A = enable dynamic lights (1.0 = on)
    uint   num_lights;    // active count up to 48
    float3 weather_params; // x = timeSec, y = cloudCover (0..1), z = weatherKind + lightning*0.95
    GPULightData lights[48];
    float4 sun_params;    // xy = dir, z = tan(elev), w = strength (0 = off)
    float4 cam_params;    // xy = camGridXY, zw = viewOffXY
    float4 sun_color;     // rgb = sun/moon tint, w = gridSize (160.0)
};

struct PS_INPUT {
    float4 pos      : SV_Position;
    float2 uv       : TEXCOORD0;
    nointerpolation uint shade   : TEXCOORD1;
    nointerpolation uint palette : TEXCOORD2;
    float2 localUV  : TEXCOORD3;
    float2 pixelPos : TEXCOORD4;
    nointerpolation uint outline : TEXCOORD5;
};

float ignNoise(float2 screenPos) {
    return frac(52.9829189f * frac(dot(screenPos, float2(0.06711056f, 0.00583715f))));
}

// 4x4 ordered dither matrix (0..1), used by the roof dissolve. Stable in screen
// space so the pattern does not crawl frame to frame while a roof fades out.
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

// Material-aware specular for vertical walls. The 8bpp sprites carry no material
// ID, so the albedo itself is the only hint we have: bluish window glass should
// glint sharply, neutral grey corrugated metal should glint moderately, and warm
// brick/wood/concrete keeps the plain wall term. The masks are soft so a muddy
// palette tile never snaps between two looks.
void ApplyMaterialSpecular(float3 albedo, inout float specStrength, inout float specPow) {
    float mx = max(albedo.r, max(albedo.g, albedo.b));
    float mn = min(albedo.r, min(albedo.g, albedo.b));
    float sat = (mx > 0.001f) ? (mx - mn) / mx : 0.0f;
    // Window glass: blue dominates red, i.e. pale sky reflections on dark panes.
    float glassMask = saturate((albedo.b - albedo.r * 1.08f) * 7.0f) *
                      saturate((albedo.b - albedo.g * 0.96f) * 9.0f);
    // Grey metal: near-neutral albedo with real brightness (tin roofs, doors).
    float metalMask = (1.0f - saturate(sat * 4.5f)) * smoothstep(0.10f, 0.40f, mx) * (1.0f - glassMask);
    specStrength *= 1.0f + glassMask * 1.10f + metalMask * 0.50f;
    // Tighter lobe: a glass glare has to read as a highlight, not a wash.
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

    // 2D sun-disk cross kernel (both lateral perp and radial dir) eliminates grid staircases & step banding
    float vC = GridRayLit(gridPos,                           dir, sun_params.z,         gSize, rayZ, selfSkip, 0.04f + jit);
    float vL = GridRayLit(gridPos - perp * 0.56f,            dir, sun_params.z * 0.96f, gSize, rayZ, selfSkip, 0.10f + jit);
    float vR = GridRayLit(gridPos + perp * 0.56f,            dir, sun_params.z * 1.04f, gSize, rayZ, selfSkip, 0.00f + jit);
    float vF = GridRayLit(gridPos + dir * 0.42f + perp * 0.18f, dir, sun_params.z * 0.98f, gSize, rayZ, selfSkip, 0.06f + jit);
    float vB = GridRayLit(gridPos - dir * 0.42f - perp * 0.18f, dir, sun_params.z * 1.02f, gSize, rayZ, selfSkip, 0.14f + jit);
    return (vC * 0.30f + vL * 0.18f + vR * 0.18f + vF * 0.17f + vB * 0.17f);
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
        // Sample .g (solid walls only, NOT .r roofs): intact walls block light 100%, breaches/doors pass light out
        float h = sun_grid_tex.SampleLevel(sun_grid_smp, sp * invGrid, 0).g * 255.0f;
        maxBlock = max(maxBlock, smoothstep(18.0f, 32.0f, h));
        if (maxBlock >= 0.98f) return 0.0f;
    }
    return 1.0f - maxBlock;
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

// Animated concentric raindrop ripples on wet ground & puddles (returns xy normal offset, z ring highlight)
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

    // Camera-invariant Cartesian world pixels (1 unit = 1 pixel, zero tile-grid alignment)
    float2 dScreen = sunSamplePos - cam_params.zw;
    float2 worldPx = dScreen + float2(20.0f * (cam_params.x - cam_params.y),
                                      10.0f * (cam_params.x + cam_params.y));

    float2 sunScr = float2(2.0f * sun_params.x - 2.0f * sun_params.y,
                           sun_params.x + sun_params.y);
    float2 sunDirScr = sunScr * rsqrt(max(0.0001f, dot(sunScr, sunScr)));
    float invTan = 1.0f / max(0.30f, sun_params.z);

    // Layer 1 (Cumulus): distinct drifting cloud fronts (~2200px period) with crisp-soft solar penumbras
    float2 pLow = float2(worldPx.x * 0.945f - worldPx.y * 0.326f,
                         worldPx.x * 0.326f + worldPx.y * 0.945f);
    float2 sLow = float2(sunDirScr.x * 0.945f - sunDirScr.y * 0.326f,
                         sunDirScr.x * 0.326f + sunDirScr.y * 0.945f);
    float2 uvLow = pLow / 2900.0f
                 + sLow * (0.045f * invTan)
                 + float2(timeSec * 0.0085f, timeSec * 0.0026f);

    float2 uvLit = uvLow + sLow * (0.014f * invTan);

    // Layer 2 (Cirrus + dynamic detail turbulence): cross-sheared UV breaks up tiling and animates ragged cloud rims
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

// Volumetric sun-ray air scattering through sun_grid_tex gaps & cloud breaks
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
    // Smooth roof dissolve (renderworld.cpp): outline bits 24..27 hold the remaining
    // opacity (0..15) while 0x10000000 marks the fade active. Ordered dithering keeps
    // the 8bpp palette look instead of turning the roof into a modern translucency.
    if ((input.outline & 0x10000000u) != 0u) {
        uint fadeOpacity = (input.outline >> 24u) & 0xFu;
        if (fadeOpacity == 0u || Bayer4x4(input.pos.xy) >= (float)fadeOpacity / 15.0f) {
            discard;
        }
    }

    uint aw = 1u, ah = 1u;
    atlas_tex.GetDimensions(aw, ah);
    float2 aSize = float2(max(1u, aw), max(1u, ah));
    float2 aPos = input.uv * aSize;
    float2 aPxWidth = max(float2(0.001f, 0.001f), fwidth(aPos));

    // Recover the exact stored 16-bit value from the normalised sample.
    uint stored = (uint)round(atlas_tex.Sample(atlas_smp, input.uv).r * 65535.0);

    // 0 is the transparent sentinel: kill the fragment outright.
    if (stored == 0u) {
        discard;
    }

    // Stored value is palIdx + 1, so undo the bias.
    uint palIdx = stored - 1u;

    // Index 254 is VOBF_SHADOW or item outline (world items & physics objects).
    if (palIdx == 254u) {
        if ((input.outline & 0x10000u) != 0u) {
            uint c = input.outline & 0xFFFFu;
            float r = (float)((c >> 11) & 0x1Fu) / 31.0f;
            float g = (float)((c >> 5) & 0x3Fu) / 63.0f;
            float b = (float)(c & 0x1Fu) / 31.0f;
            return float4(float3(r, g, b) * 1.25f, 1.0f);
        }
        if ((input.outline & 1u) != 0u) {
            discard;
        }
        return float4(0.0f, 0.0f, 0.0f, 0.5f);
    }

    // Dynamic directional character silhouette shadow (0x40000)
    if ((input.outline & 0x40000u) != 0u) {
        float sunVisSh = ComputeSunVisibility(input.pixelPos, input.pos.xy, 4.0f, 0.0f);
        float4 cloudSh = ComputeCloudShadowState(input.pixelPos);
        float weatherKindSh = floor(weather_params.z + 0.01f);
        float rainFade = (weatherKindSh >= 0.8f && weatherKindSh < 2.5f) ? 0.50f : 1.0f;
        float shAlpha = 0.34f * saturate(sun_params.w) * sunVisSh * cloudSh.x * rainFade;
        if (shAlpha < 0.02f) {
            discard;
        }
        return float4(0.03f, 0.04f, 0.08f, shAlpha);
    }

    // Shade row for this sprite: lower 8 bits = shade level, upper bits = damage level (0=pristine, 1=damaged, 2=critical)
    uint levels = max(1u, shade_levels);
    uint shadeIdx = input.shade & 0xFFu;
    uint dmgLevel = (input.shade >> 8u) & 0xFFu;
    uint row = input.palette * levels + min(shadeIdx, levels - 1u);
    float rowV = ((float)row + 0.5f) / max(1.0f, (float)shade_rows);

    float2 shadeUV = float2(
        ((float)palIdx + 0.5f) / 256.0f,
        rowV
    );

    float4 baseColor = shade_tex.SampleLevel(shade_smp, shadeUV, 0);

    // Palette-safe 4-neighbor (N/S/E/W) edge-aware anti-aliasing on the logical canvas.
    // Softens harsh 1999 pixel-art stair-stepping on faces, camo, and terrain
    // without bleeding transparent (0) or shadow (255) sentinels or blurring sharp outlines.
    if ((input.outline & 0x80000u) == 0u) {
        int2 ic = clamp((int2)aPos, int2(0, 0), (int2)aSize - 1);
        int2 maxC = (int2)aSize - 1;
        uint sL = (uint)round(atlas_tex.Load(int3(clamp(ic + int2(-1,  0), int2(0, 0), maxC), 0)).r * 65535.0f);
        uint sR = (uint)round(atlas_tex.Load(int3(clamp(ic + int2( 1,  0), int2(0, 0), maxC), 0)).r * 65535.0f);
        uint sU = (uint)round(atlas_tex.Load(int3(clamp(ic + int2( 0, -1), int2(0, 0), maxC), 0)).r * 65535.0f);
        uint sD = (uint)round(atlas_tex.Load(int3(clamp(ic + int2( 0,  1), int2(0, 0), maxC), 0)).r * 65535.0f);

        if (sL != stored || sR != stored || sU != stored || sD != stored) {
            float3 avgCol = baseColor.rgb;
            float  wSum = 1.0f;
            float  lumaC = dot(baseColor.rgb, float3(0.299f, 0.587f, 0.114f));

            uint nb[4] = { sL, sR, sU, sD };
            [unroll]
            for (int k = 0; k < 4; ++k) {
                uint sn = nb[k];
                if (sn > 0u && sn != 255u && sn != stored) {
                    float3 nc = shade_tex.SampleLevel(shade_smp, float2(((float)(sn - 1u) + 0.5f) / 256.0f, rowV), 0).rgb;
                    float lumaN = dot(nc, float3(0.299f, 0.587f, 0.114f));
                    // Only blend across moderate contrast steps to preserve crisp outlines
                    float sim = saturate(1.0f - abs(lumaN - lumaC) * 3.2f);
                    float w = 0.22f * sim;
                    avgCol += nc * w;
                    wSum += w;
                }
            }
            baseColor.rgb = avgCol / wSum;
        }
    }

    // Software Sharp-Bilinear upscaling across 8bpp palette-indexed texels when magnified (eliminates jagged pixel blocks)
    if (aPxWidth.x < 0.90f || aPxWidth.y < 0.90f) {
        float2 aCenter = floor(aPos - 0.5f) + 0.5f;
        float2 aFrac = aPos - aCenter;
        float2 wSharp = saturate((aFrac - 0.5f) / aPxWidth + 0.5f);
        int2 i00 = clamp(int2(floor(aCenter)), int2(0, 0), int2((int)aw - 1, (int)ah - 1));
        int2 i11 = clamp(i00 + int2(1, 1), int2(0, 0), int2((int)aw - 1, (int)ah - 1));

        uint s00 = (uint)round(atlas_tex.Load(int3(i00.x, i00.y, 0)).r * 65535.0);
        uint s10 = (uint)round(atlas_tex.Load(int3(i11.x, i00.y, 0)).r * 65535.0);
        uint s01 = (uint)round(atlas_tex.Load(int3(i00.x, i11.y, 0)).r * 65535.0);
        uint s11 = (uint)round(atlas_tex.Load(int3(i11.x, i11.y, 0)).r * 65535.0);

        float3 c00 = (s00 > 0u && s00 != 255u) ? shade_tex.SampleLevel(shade_smp, float2(((float)(s00 - 1u) + 0.5f) / 256.0f, rowV), 0).rgb : baseColor.rgb;
        float3 c10 = (s10 > 0u && s10 != 255u) ? shade_tex.SampleLevel(shade_smp, float2(((float)(s10 - 1u) + 0.5f) / 256.0f, rowV), 0).rgb : baseColor.rgb;
        float3 c01 = (s01 > 0u && s01 != 255u) ? shade_tex.SampleLevel(shade_smp, float2(((float)(s01 - 1u) + 0.5f) / 256.0f, rowV), 0).rgb : baseColor.rgb;
        float3 c11 = (s11 > 0u && s11 != 255u) ? shade_tex.SampleLevel(shade_smp, float2(((float)(s11 - 1u) + 0.5f) / 256.0f, rowV), 0).rgb : baseColor.rgb;

        float3 top = lerp(c00, c10, wSharp.x);
        float3 bot = lerp(c01, c11, wSharp.x);
        baseColor.rgb = lerp(top, bot, wSharp.y);
    }

    // Brighten TOPMOST tile pointers/rings (FIRSTPOINTERS) and bypass night/cloud darkening
    if ((input.outline & 0x20000u) != 0u) {
        return float4(baseColor.rgb * 1.30f, baseColor.a);
    }

    // Procedural structural damage: cracks, chipped holes & blast soot on damaged walls/roofs
    if (dmgLevel > 0u) {
        float2 dp = input.localUV * 10.0f;
        float n = dmgNoise(dp) * 0.65f + dmgNoise(dp * 2.3f) * 0.35f;
        float crack = abs(dmgNoise(dp * 1.8f) - 0.5f);
        float fissure = 1.0f - smoothstep(0.015f, (dmgLevel > 1u) ? 0.09f : 0.05f, crack);
        float soot = smoothstep(0.35f, 0.85f, n) * ((dmgLevel > 1u) ? 0.65f : 0.42f);
        if (dmgLevel > 1u && crack < 0.022f && n > 0.58f) {
            discard; // small chipped-through crack hole on critically damaged walls
        }
        baseColor.rgb *= (1.0f - soot) * (1.0f - fissure * 0.72f);
    }

    // Neutralize 1999 muddy lilac/purple night cast in dark areas toward clean cool moonlight
    float baseLuma = dot(baseColor.rgb, float3(0.299f, 0.587f, 0.114f));
    if (baseLuma < 0.28f) {
        float nightBlend = saturate((0.28f - baseLuma) * 3.0f);
        float3 cleanSlate = baseLuma * float3(0.84f, 0.92f, 1.08f);
        baseColor.rgb = lerp(baseColor.rgb, cleanSlate, nightBlend * 0.55f);
    }

    // Texel-space micro-normals from sprite albedo neighbours + screen-space derivative blend
    uint naw = 1u, nah = 1u;
    atlas_tex.GetDimensions(naw, nah);
    float2 texelStep = 1.0f / float2(max(1u, naw), max(1u, nah));
    float hC = baseLuma;
    float idxL = atlas_tex.Sample(atlas_smp, input.uv - float2(texelStep.x, 0.0f)).r;
    float idxR = atlas_tex.Sample(atlas_smp, input.uv + float2(texelStep.x, 0.0f)).r;
    float idxU = atlas_tex.Sample(atlas_smp, input.uv - float2(0.0f, texelStep.y)).r;
    float idxD = atlas_tex.Sample(atlas_smp, input.uv + float2(0.0f, texelStep.y)).r;
    float hL = (idxL > 0.0005f) ? dot(shade_tex.Sample(shade_smp, float2(((float)((uint)round(idxL * 65535.0f) - 1u) + 0.5f) / 256.0f, shadeUV.y)).rgb, float3(0.299f, 0.587f, 0.114f)) : hC;
    float hR = (idxR > 0.0005f) ? dot(shade_tex.Sample(shade_smp, float2(((float)((uint)round(idxR * 65535.0f) - 1u) + 0.5f) / 256.0f, shadeUV.y)).rgb, float3(0.299f, 0.587f, 0.114f)) : hC;
    float hU = (idxU > 0.0005f) ? dot(shade_tex.Sample(shade_smp, float2(((float)((uint)round(idxU * 65535.0f) - 1u) + 0.5f) / 256.0f, shadeUV.y)).rgb, float3(0.299f, 0.587f, 0.114f)) : hC;
    float hD = (idxD > 0.0005f) ? dot(shade_tex.Sample(shade_smp, float2(((float)((uint)round(idxD * 65535.0f) - 1u) + 0.5f) / 256.0f, shadeUV.y)).rgb, float3(0.299f, 0.587f, 0.114f)) : hC;
    float2 texelGrad = clamp(float2(hR - hL, hD - hU), -0.22f, 0.22f);
    float2 lumaGrad = clamp(float2(ddx(baseLuma), ddy(baseLuma)), -0.14f, 0.14f);
    float2 combinedGrad = texelGrad * 0.72f + lumaGrad * 0.28f;
    bool   isMerc = ((input.outline & 0x80000u) != 0u);
    uint   elevRaw = (input.shade >> 16u) & 0xFFu;
    float  normalGain = isMerc ? 4.4f : ((elevRaw == 255u) ? 3.4f : 2.6f);
    float3 surfNormal = normalize(float3(-combinedGrad.x * normalGain, -combinedGrad.y * normalGain, 1.0f));
    float  mercRimMask = isMerc ? ((idxL < 0.0005f || idxR < 0.0005f || idxU < 0.0005f || idxD < 0.0005f) ? 1.0f : 0.0f) : 0.0f;
    float3 viewDir3 = float3(0.0f, 0.25f, 0.968f);
    float  wetness = 0.0f;
    float  puddleMask = 0.0f;

    // Sun Grid directional raymarched shadows + drifting clouds + sun shafts + Day/Night/Weather grading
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
        // Under cloud cover, cast shadows soften slightly because diffuse sky dome fills them
        float cloudCoverAmt = saturate(1.0f - cloudTrans);
        float softFloor = lerp(shadeFloor, lerp(shadeFloor, directBoost * 0.48f, 0.24f), cloudCoverAmt * (1.0f - nightFactor));
        float shadowFactor = lerp(softFloor, directBoost, effectiveSun);

        // Sky-blue + subtle violet atmospheric reflex deepens gently in dense shadow cores (never flat grey)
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

        // Wetness & puddle modulation during rain/thunderstorms + animated raindrop ripples & water shimmer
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

        // Subtle animated wave shimmer on ground water tiles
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
        float  specStrength = (0.045f + wetness * 0.11f + puddleMask * 0.22f + (isMerc ? 0.04f : 0.0f) + ((elevRaw == 255u) ? 0.055f : 0.0f)) * effectiveSun * (1.0f - nightFactor * 0.6f);
        // Material-aware highlight: only walls qualify (elevRaw 255) and mercs are
        // excluded because they are pushed with the same elevation marker.
        if (!isMerc && elevRaw == 255u) {
            ApplyMaterialSpecular(baseColor.rgb, specStrength, specPow);
        }
        float  specRaw = pow(saturate(dot(surfNormal, halfSun)), specPow);
        baseColor.rgb = baseColor.rgb * lerp(1.0f, microRelief, 0.45f + 0.55f * effectiveSun) + sun_color.rgb * (specRaw * specStrength);
        if (mercRimMask > 0.5f) {
            float3 rimCol = lerp(float3(0.45f, 0.58f, 0.82f), sun_color.rgb, effectiveSun);
            baseColor.rgb += rimCol * (0.08f + 0.10f * effectiveSun) * max(0.30f, shadowFactor);
        }

        // Animated foliage rustle, dappled canopy light & grass wind waves
        if (!isMerc) {
            float greenDom = saturate((baseColor.g - max(baseColor.r, baseColor.b) * 0.90f - 0.012f) * 10.0f);
            // Also catch JA2's golden/olive/dry savanna grass, reeds, and bushes (R,G > B)
            float warmVeg  = saturate((min(baseColor.r, baseColor.g) - baseColor.b * 1.12f - 0.02f) * 8.0f);
            float vegMask  = max(greenDom, warmVeg * 0.85f);
            if (vegMask > 0.05f) {
                float tWind = weather_params.x;
                if (elevRaw > 0u && elevRaw < 250u) {
                    // Tree/bush/reed canopy: subtle 1-texel leaf/stalk rustle + dappled sunlight
                    float rustle = sin(tWind * 2.1f + gridP.x * 1.3f + gridP.y * 0.9f + input.pixelPos.y * 0.08f);
                    int2 swOff = int2((int)round(rustle * 0.65f), 0);
                    if (swOff.x != 0) {
                        int2 swCoord = clamp((int2)aPos + swOff, int2(0, 0), (int2)aSize - 1);
                        uint swStored = (uint)round(atlas_tex.Load(int3(swCoord, 0)).r * 65535.0f);
                        if (swStored > 0u && swStored != 255u && swStored != stored) {
                            float3 swCol = shade_tex.SampleLevel(shade_smp, float2(((float)(swStored - 1u) + 0.5f) / 256.0f, rowV), 0).rgb;
                            float swGreen = saturate((swCol.g - max(swCol.r, swCol.b) * 0.90f) * 8.0f);
                            float swWarm  = saturate((min(swCol.r, swCol.g) - swCol.b * 1.12f - 0.02f) * 8.0f);
                            float swVeg   = max(swGreen, swWarm * 0.85f);
                            baseColor.rgb = lerp(baseColor.rgb, swCol, 0.35f * swVeg * vegMask);
                        }
                    }
                    if (greenDom > 0.05f) {
                        float2 canopyUV = gridP * 1.45f + float2(tWind * 0.42f, tWind * 0.18f);
                        float gapWave = sin(canopyUV.x * 3.1f + sin(canopyUV.y * 2.3f)) * cos(canopyUV.y * 2.7f - tWind * 0.7f);
                        float dapple = smoothstep(-0.25f, 0.75f, gapWave);
                        float sunStr = effectiveSun * (1.0f - nightFactor * 0.75f);
                        baseColor.rgb *= lerp(0.86f, 1.16f, dapple * greenDom);
                        baseColor.rgb += float3(0.22f, 0.34f, 0.06f) * (dapple * dapple * sunStr * greenDom * 0.28f);
                    }
                } else if (elevRaw == 0u) {
                    // Ground grass (both green & golden/olive): gentle rolling breeze
                    float gWave1 = sin(gridP.x * 1.9f + gridP.y * 1.0f - tWind * 2.2f);
                    float gWave2 = cos(gridP.x * 0.9f - gridP.y * 2.1f - tWind * 1.5f);
                    float grassRipple = saturate((gWave1 * 0.65f + gWave2 * 0.35f) * 0.5f + 0.5f);
                    baseColor.rgb *= lerp(0.92f, 1.11f, grassRipple * vegMask);
                    baseColor.rgb += sun_color.rgb * (grassRipple * grassRipple * effectiveSun * (1.0f - nightFactor) * vegMask * 0.03f);
                }
            }
        }

        // Subtle cool sky dome bounce keeps natural foliage hue alive inside cloud shadow
        float3 skyBounce = float3(0.018f, 0.036f, 0.082f) * (lumaOrig * (1.0f - nightFactor) * (cloudCoverAmt * 0.55f + coreDepth * 0.55f + (1.0f - shadowFactor) * 0.35f));
        baseColor.rgb += skyBounce;

        // Procedural micro-detail grain for ground, stone, plaster, and metal surfaces
        if (!isMerc) {
            float microGrain = dmgNoise(gridP * 14.5f + input.pixelPos * 0.04f) - 0.5f;
            float grainAmp = (elevRaw == 0u) ? 0.075f : 0.055f;
            baseColor.rgb *= (1.0f + microGrain * grainAmp);
        }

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

        // Subtle atmospheric distance/depth haze for aerial perspective
        float depthHaze = smoothstep(0.35f, 0.98f, input.pos.z);
        float hazeAmt = depthHaze * (0.030f + cloudCoverAmt * 0.045f + wetness * 0.075f) * (1.0f - nightFactor * 0.4f);
        float3 hazeCol = lerp(float3(0.62f, 0.74f, 0.90f), float3(0.36f, 0.44f, 0.56f), wetness);
        baseColor.rgb = lerp(baseColor.rgb, hazeCol * max(0.35f, shadowFactor), saturate(hazeAmt));
    }

    // Apply smooth per-pixel dynamic GPU point lights using neutral albedo (DEFAULT_SHADE_LEVEL = 4)
    // so warm lamps & flashes reveal true colors instead of multiplying 1999 lilac night shades
    if (ambient_light.a > 0.5f && num_lights > 0u) {
        uint albedoRow = input.palette * levels + min(4u, levels - 1u);
        float2 albedoUV = float2(
            ((float)palIdx + 0.5f) / 256.0f,
            ((float)albedoRow + 0.5f) / max(1.0f, (float)shade_rows)
        );
        float3 albedo = shade_tex.Sample(shade_smp, albedoUV).rgb;

        float gSize = sun_color.w;
        float3 dynLight = float3(0.0f, 0.0f, 0.0f);
        bool isRoofFrag = (elevRaw > 0u && elevRaw < 250u);
        uint count = min(num_lights, 48u);
        for (uint i = 0u; i < count; ++i) {
            if (isRoofFrag && lights[i].color.a < 0.75f) continue; // indoor lights never leak onto roofs
            // Measure distance in the SAME space as the light centre: logical game-canvas
            // pixels (pixelPos), NOT SV_Position. SV_Position lives in swapchain pixels,
            // which are scaled by the letterbox rect (e.g. 3440x1440 vs a 1840x768 canvas),
            // so using it here shifted and shrank every light halo as the camera moved.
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
        baseColor.rgb = baseColor.rgb + dynLight * albedo;
    }

    return baseColor;
}
