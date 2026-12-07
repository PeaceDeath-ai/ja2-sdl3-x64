// grass_ps.hlsl - Pixel stage for GPU Instanced 3D Grass Blades.

struct PS_INPUT {
    float4 pos       : SV_Position;
    float  tip       : TEXCOORD0;
    float  shade     : TEXCOORD1;
    float3 groundCol : TEXCOORD2;
};

cbuffer GrassPSConstants : register(b0, space3) {
    float4 sun_color;     // rgb = sun tint, w = sun strength
    float4 ambient_light; // rgb = ambient
};

float4 ps_main(PS_INPUT input) : SV_Target {
    // Inherit sector biome color directly from ground texture
    float3 rootCol = input.groundCol * 0.72f;
    float3 tipCol  = input.groundCol * 1.32f;
    float3 albedo  = lerp(rootCol, tipCol, input.tip) * input.shade;

    float3 light = max(ambient_light.rgb, float3(0.20f, 0.22f, 0.25f)) * 0.55f
                 + sun_color.rgb * (0.45f + 0.45f * input.tip) * saturate(sun_color.w);
    return float4(albedo * light, 1.0f);
}
