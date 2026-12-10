// grass_vs.hlsl - GPU Instanced 3D Grass Blades around the camera.
// Zero vertex buffer: uses SV_VertexID (0..4 triangle strip) + SV_InstanceID.

Texture2D<float4> terrain_grid_tex : register(t0, space0);
SamplerState      terrain_grid_smp : register(s0, space0);
Texture2D<float4> sun_grid_tex     : register(t1, space0);
SamplerState      sun_grid_smp     : register(s1, space0);
Texture2D<float4> sector_ground_tex : register(t2, space0);
SamplerState      sector_ground_smp : register(s2, space0);

cbuffer GrassVSConstants : register(b0, space1) {
    float4 cam_params;     // xy = camGridXY, zw = viewOffXY
    float4 canvas_params;  // xy = canvasSize, z = timeSec, w = windStrength
    float4 sun_color;      // rgb = sunTint, w = gridSize (160.0)
    float4 trampers[16];   // xy = gridXY, z = radius, w = strength
};

struct VSOutput {
    float4 pos       : SV_Position;
    float  tip       : TEXCOORD0;
    float  shade     : TEXCOORD1;
    float3 groundCol : TEXCOORD2;
};

float hash12(float2 p) {
    float3 p3 = frac(float3(p.xyx) * 0.1031f);
    p3 += dot(p3, p3.yzx + 33.33f);
    return frac((p3.x + p3.y) * p3.z);
}

VSOutput vs_main(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    VSOutput o;
    o.pos       = float4(0.0f, 0.0f, 0.0f, 1.0f);
    o.tip       = 0.0f;
    o.shade     = 1.0f;
    o.groundCol = float3(0.24f, 0.22f, 0.12f);

    // 72x72 cells around camera, 4 blades per cell = 20,736 instances (covers full 1840x768+ viewport)
    uint cellIdx = iid / 4u;
    uint bladeId = iid % 4u;
    int  cx = (int)(cellIdx % 72u) - 36;
    int  cy = (int)(cellIdx / 72u) - 36;

    float2 baseCell = floor(cam_params.xy) + float2((float)cx, (float)cy);
    float  gSize = max(1.0f, sun_color.w);
    if (baseCell.x < 0.0f || baseCell.y < 0.0f || baseCell.x >= gSize || baseCell.y >= gSize)
        return o;

    float2 seed = baseCell * 13.37f + float2((float)bladeId * 7.13f, (float)bladeId * 3.71f);
    float  jx = hash12(seed);
    float  jy = hash12(seed + 19.7f);
    float2 gp = baseCell + float2(jx, jy);

    // Check terrain material (1 = grass) and obstacle height (< 3)
    float matVal = terrain_grid_tex.Load(int3((int)baseCell.x, (int)baseCell.y, 0)).r * 255.0f;
    if (abs(matVal - 1.0f) > 0.4f) return o;
    float obsH = sun_grid_tex.SampleLevel(sun_grid_smp, gp / gSize, 0).r * 255.0f;
    if (obsH > 3.0f) return o;

    // Grid -> logical canvas pixel
    float dGX = gp.x - cam_params.x;
    float dGY = gp.y - cam_params.y;
    float dCX = (dGX - dGY) * 20.0f;
    float dCY = (dGX + dGY) * 10.0f;
    float2 px = float2(cam_params.z + dCX, cam_params.w + dCY);

    // Blade geometry (5-vertex tapered strip: 0=BL, 1=BR, 2=ML, 3=MR, 4=TIP)
    float hFactor = (vid == 0u || vid == 1u) ? 0.0f : ((vid == 2u || vid == 3u) ? 0.55f : 1.0f);
    float side    = (vid == 0u || vid == 2u) ? -1.0f : ((vid == 1u || vid == 3u) ? 1.0f : 0.0f);
    float width   = (1.0f - hFactor * 0.65f) * 1.15f;
    float height  = (4.0f + hash12(seed + 41.2f) * 3.5f) * hFactor;

    // Wind streams: air blows in moving corridors, calmer at stream edges
    float t = canvas_params.z;
    float windStr = canvas_params.w;
    float streamBand = sin((gp.x * 0.14f - gp.y * 0.11f) - t * 0.55f);
    float streamMask = smoothstep(-0.2f, 0.85f, streamBand);
    float gust = sin(gp.x * 0.45f + gp.y * 0.35f - t * 1.9f) * 0.6f
               + cos(gp.x * 0.90f - gp.y * 0.65f - t * 2.8f) * 0.4f;
    float sway = (0.22f + 0.78f * streamMask) * (gust * 0.65f + 0.25f) * windStr * hFactor * hFactor * 5.2f;

    // Interactive trampling / blast radial bend from nearby soldiers & explosions
    float2 tramplePush = float2(0.0f, 0.0f);
    float  trampleFlat = 1.0f;
    [unroll]
    for (int ti = 0; ti < 16; ++ti) {
        float rad = trampers[ti].z;
        if (rad > 0.01f) {
            float2 diff = gp - trampers[ti].xy;
            float  d2   = dot(diff, diff);
            if (d2 < rad * rad && d2 > 1e-5f) {
                float d = sqrt(d2);
                float f = (1.0f - d / rad) * trampers[ti].w;
                float2 dir = diff / d;
                tramplePush += float2(dir.x - dir.y, (dir.x + dir.y) * 0.5f) * (f * 6.0f);
                trampleFlat = min(trampleFlat, saturate(1.0f - f * 0.65f));
            }
        }
    }

    px.x += side * width + sway + tramplePush.x * hFactor * hFactor;
    px.y -= (height * trampleFlat) - abs(sway) * 0.2f - tramplePush.y * hFactor * hFactor;

    float2 ndc = float2(
        (px.x / max(1.0f, canvas_params.x)) * 2.0f - 1.0f,
        1.0f - (px.y / max(1.0f, canvas_params.y)) * 2.0f
    );
    o.pos   = float4(ndc.x, ndc.y, 0.9985f, 1.0f);
    o.tip   = hFactor;
    o.shade = 0.78f + hash12(seed + 7.3f) * 0.35f;
    float2 sectorUV = float2((gp.x - gp.y + gSize) / (2.0f * gSize), (gp.x + gp.y) / (2.0f * gSize));
    o.groundCol = sector_ground_tex.SampleLevel(sector_ground_smp, saturate(sectorUV), 0).rgb;
    return o;
}
