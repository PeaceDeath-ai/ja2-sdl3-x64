// wall3d_ps.hlsl - Procedural PBR pixel stage for 3D Wall Slabs.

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
    float3 worldPos : TEXCOORD0;
    float3 normal   : TEXCOORD1;
    nointerpolation uint matId : TEXCOORD2;
    float2 pixelPos : TEXCOORD3;
};

float hash21(float2 p) {
    p = frac(p * float2(123.34f, 456.21f));
    p += dot(p, p + 45.32f);
    return frac(p.x * p.y);
}

float vnoise(float2 p) {
    float2 i = floor(p);
    float2 f = frac(p);
    f = f * f * (3.0f - 2.0f * f);
    return lerp(lerp(hash21(i), hash21(i + float2(1, 0)), f.x),
                lerp(hash21(i + float2(0, 1)), hash21(i + float2(1, 1)), f.x), f.y);
}

float4 ps_main(PS_INPUT input) : SV_Target {
    float2 uv = float2(input.worldPos.x + input.worldPos.y, input.worldPos.z * 0.04f);
    float n1 = vnoise(uv * 6.0f);
    float n2 = vnoise(uv * 22.0f);

    float3 albedo = float3(0.45f, 0.43f, 0.39f);
    float  rough  = 0.85f;
    if (input.matId == 0u) {
        // Weathered plaster / concrete
        albedo = lerp(float3(0.36f, 0.34f, 0.31f), float3(0.50f, 0.48f, 0.43f), n1) * lerp(0.90f, 1.10f, n2);
    } else if (input.matId == 1u) {
        // Corrugated metal
        float rib = sin((input.worldPos.x + input.worldPos.y) * 42.0f) * 0.5f + 0.5f;
        albedo = float3(0.28f, 0.31f, 0.34f) * lerp(0.75f, 1.22f, rib) * lerp(0.92f, 1.08f, n1);
        rough  = 0.45f;
    } else if (input.matId == 2u) {
        // Brick / stone
        albedo = lerp(float3(0.35f, 0.22f, 0.17f), float3(0.46f, 0.29f, 0.22f), n2);
    } else {
        // Wood
        albedo = lerp(float3(0.26f, 0.18f, 0.12f), float3(0.34f, 0.24f, 0.16f), n1);
    }

    // Contact AO at bottom of wall (z -> 0)
    float ao = lerp(0.68f, 1.0f, saturate(input.worldPos.z / 14.0f));
    albedo *= ao;

    float3 N = normalize(input.normal);
    float3 L = normalize(float3(sun_params.x, sun_params.y, max(0.35f, sun_params.z)));
    float  diff = saturate(dot(N, L) * 0.55f + 0.45f);

    float3 amb = max(ambient_light.rgb, float3(0.22f, 0.24f, 0.28f));
    float3 col = albedo * (amb * 0.50f + sun_color.rgb * (diff * saturate(sun_params.w) * 0.85f));

    if (ambient_light.a > 0.5f && num_lights > 0u) {
        uint count = min(num_lights, 48u);
        for (uint i = 0u; i < count; ++i) {
            float dist = distance(input.pixelPos, lights[i].pos);
            if (dist < lights[i].radius && lights[i].radius > 0.0f) {
                float atten = pow(saturate(1.0f - dist / lights[i].radius), 2.15f);
                col += lights[i].color.rgb * (atten * lights[i].intensity) * albedo;
            }
        }
    }

    return float4(col, 1.0f);
}
