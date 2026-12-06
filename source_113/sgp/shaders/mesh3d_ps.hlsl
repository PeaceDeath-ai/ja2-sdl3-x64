// mesh3d_ps.hlsl — Pixel stage for 3D character/vehicle meshes using JA2 sun + dynamic GPU lights.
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
    float4 pos       : SV_Position;
    float3 worldNorm : TEXCOORD0;
    float2 uv        : TEXCOORD1;
    float4 color     : TEXCOORD2;
    float2 pixelPos  : TEXCOORD3;
};

float4 ps_main(PS_INPUT input) : SV_Target {
    float3 N = normalize(input.worldNorm);
    float3 V = normalize(float3(0.0f, 0.45f, 0.89f));

    // Hemisphere ambient (sky top vs warm ground bounce)
    float hemi = N.y * 0.5f + 0.5f;
    float3 ambCol = lerp(float3(0.22f, 0.20f, 0.18f), float3(0.42f, 0.48f, 0.62f), hemi) * max(0.35f, sun_params.w);

    // Directional sun light
    float2 sunDir2 = sun_params.xy;
    float3 L = normalize(float3(sunDir2.x, max(0.35f, sun_params.z), sunDir2.y));
    float NdotL = saturate(dot(N, L));
    float3 H = normalize(L + V);
    float spec = pow(saturate(dot(N, H)), 24.0f) * 0.28f;

    float3 lit = input.color.rgb * (ambCol + sun_color.rgb * (NdotL * max(0.25f, sun_params.w))) + sun_color.rgb * spec;

    // Dynamic point lights from JA2 world (lamps, muzzle flashes, tracers, explosions)
    if (ambient_light.a > 0.5f && num_lights > 0u) {
        uint count = min(num_lights, 48u);
        for (uint i = 0u; i < count; ++i) {
            float dist = distance(input.pixelPos, lights[i].pos);
            if (dist < lights[i].radius && lights[i].radius > 0.0f) {
                float atten = pow(saturate(1.0f - dist / lights[i].radius), 2.0f);
                float3 lDir = normalize(float3(lights[i].pos - input.pixelPos, 32.0f));
                float lDiff = lerp(0.55f, 1.25f, saturate(dot(N, float3(lDir.x, lDir.z, lDir.y)) * 0.5f + 0.5f));
                lit += input.color.rgb * lights[i].color.rgb * (atten * lights[i].intensity * lDiff);
            }
        }
    }

    return float4(lit, input.color.a);
}
