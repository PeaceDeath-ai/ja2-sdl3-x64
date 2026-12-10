// terrain_ps.hlsl - Baked HD Sector Ground Pass.
// Samples Data-HD/sectors/<sector>_land_hd.png mapped isometrically to [0..160]x[0..160]
// and applies dynamic sun/cloud shadows, grass breeze, and point lights.

Texture2D<float4> sector_ground_tex : register(t0, space2); // R8G8B8A8_UNORM HD sector ground
SamplerState      sector_ground_smp : register(s0, space2);
Texture2D<float4> sun_grid_tex      : register(t1, space2); // R8_UNORM 320x320 Sun Grid heights
SamplerState      sun_grid_smp      : register(s1, space2);
Texture2D<float4> cloud_tex         : register(t2, space2); // R8G8B8A8_UNORM 512x512 seamless cloud deck
SamplerState      cloud_smp         : register(s2, space2);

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

cbuffer TerrainConstants : register(b1, space3) {
    float2 canvas_size;
    float2 pad0;
};

struct PS_INPUT {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

float2 ScreenToGrid(float2 px) {
    float dSX = px.x - cam_params.z;
    float dSY = px.y - cam_params.w;
    float dCX = (dSX + 2.0f * dSY) * 0.25f;
    float dCY = (2.0f * dSY - dSX) * 0.25f;
    return float2(cam_params.x + dCX * 0.1f, cam_params.y + dCY * 0.1f);
}

// Contact ambient occlusion from the Sun Grid height map.
// .r carries the combined top height of roofs (55), walls (50), trees (65) and
// obstacles (22) above the tile floor, so a ring of neighbours around the current
// cell measures how enclosed that ground point is. Two radii (tight wall footing,
// wider room falloff) make buildings and props visually sink into the terrain
// instead of looking like decals pasted on top of it.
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
    // A solid wall (>= 46) reads as 1.0, furniture/fences (22) as ~0.45; the far
    // ring contributes only half as much so open plazas stay clean.
    float occl = saturate(nearAO * 0.78f + farAO * 0.42f);
    return 1.0f - occl * 0.52f;
}

float ComputeSunVis(float2 gridP) {
    if (sun_params.w <= 0.01f) return 1.0f;
    float gSize = sun_color.w;
    float invGrid = 1.0f / max(1.0f, gSize);
    float minVis = 1.0f;
    [unroll]
    for (int k = 1; k <= 6; ++k) {
        float stepCells = 0.25f + (float)k * 0.85f;
        float2 sp = gridP + sun_params.xy * stepCells;
        if (sp.x < 0.0f || sp.y < 0.0f || sp.x >= gSize || sp.y >= gSize) break;
        float h = sun_grid_tex.SampleLevel(sun_grid_smp, sp * invGrid, 0).r * 255.0f;
        float rayH = stepCells * 20.0f * sun_params.z;
        if (h > rayH + 2.0f) {
            float occ = saturate((h - (rayH + 2.0f)) / 14.0f);
            minVis = min(minVis, 1.0f - occ);
            if (minVis <= 0.02f) return 0.0f;
        }
    }
    return minVis;
}

float4 ps_main(PS_INPUT input) : SV_Target {
    float2 pixelPos = input.uv * canvas_size;
    float2 gridP = ScreenToGrid(pixelPos);
    float gSize = max(1.0f, sun_color.w);
    float timeSec = weather_params.x;

    float2 sectorUV = float2(
        (gridP.x - gridP.y + gSize) / (2.0f * gSize),
        (gridP.x + gridP.y) / (2.0f * gSize)
    );
    float3 albedo = sector_ground_tex.Sample(sector_ground_smp, saturate(sectorUV)).rgb;

    // Subtle wind breeze on grassy/vegetated ground
    float greenDom = saturate((albedo.g - max(albedo.r, albedo.b) * 0.90f - 0.012f) * 10.0f);
    float warmVeg  = saturate((min(albedo.r, albedo.g) - albedo.b * 1.12f - 0.02f) * 8.0f);
    float vegMask  = max(greenDom, warmVeg * 0.85f);
    if (vegMask > 0.05f) {
        float breeze = sin(gridP.x * 1.9f + gridP.y * 1.0f - timeSec * 2.2f) * 0.5f + 0.5f;
        albedo *= lerp(0.94f, 1.07f, breeze * vegMask);
    }

    float albedoAOVis = ComputeContactAO(gridP, gSize);
    float sunVis = ComputeSunVis(gridP);
    float cloudCoverAmt = saturate(weather_params.y);
    float shadowFactor = lerp(1.0f, sunVis * (1.0f - cloudCoverAmt * 0.45f), saturate(sun_params.w));

    float3 amb = max(ambient_light.rgb, float3(0.22f, 0.24f, 0.28f));
    float3 col = albedo * albedoAOVis * (amb * 0.45f + sun_color.rgb * (shadowFactor * 0.85f));

    // Water ripples & sky/sun reflection on water pixels (blue-dominant ground)
    float isWater = saturate((albedo.b - max(albedo.r, albedo.g) * 1.08f - 0.02f) * 10.0f);
    if (isWater > 0.05f) {
        float w1 = sin(gridP.x * 5.5f + timeSec * 2.6f) * cos(gridP.y * 4.8f - timeSec * 1.9f);
        float w2 = sin((gridP.x - gridP.y) * 7.2f - timeSec * 3.1f);
        float ripple = (w1 + w2) * 0.5f;
        float3 skyRefl = lerp(float3(0.18f, 0.30f, 0.48f), sun_color.rgb, 0.35f) * shadowFactor;
        col = lerp(col, skyRefl * (0.65f + 0.35f * ripple), isWater * 0.42f);
        col += sun_color.rgb * (pow(saturate(ripple), 4.0f) * isWater * shadowFactor * 0.35f);
    }

    if (ambient_light.a > 0.5f && num_lights > 0u) {
        uint count = min(num_lights, 48u);
        for (uint i = 0u; i < count; ++i) {
            float dist = distance(pixelPos, lights[i].pos);
            if (dist < lights[i].radius && lights[i].radius > 0.0f) {
                float2 lGrid = ScreenToGrid(lights[i].pos);
                float vis = 1.0f;
                [unroll]
                for (int s = 1; s <= 4; ++s) {
                    float t = (float)s * 0.22f;
                    float2 sp = lerp(gridP, lGrid, t) / gSize;
                    float wh = sun_grid_tex.SampleLevel(sun_grid_smp, saturate(sp), 0).g * 255.0f;
                    if (wh > 14.0f) { vis = 0.0f; break; }
                }
                float atten = pow(saturate(1.0f - dist / lights[i].radius), 2.15f);
                col += lights[i].color.rgb * (atten * lights[i].intensity * vis) * albedo;
            }
        }
    }

    return float4(col, 1.0f);
}
