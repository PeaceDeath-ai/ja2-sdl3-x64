struct PS_INPUT {
    float4 pos      : SV_Position;
    float2 uv       : TEXCOORD0;
    float4 color    : TEXCOORD1;
    float4 params   : TEXCOORD2;
};

// 2D Hash & Value Noise
float hash(float2 p) {
    return frac(sin(dot(p, float2(127.1, 311.7))) * 43758.5453123);
}

float noise(float2 p) {
    float2 i = floor(p);
    float2 f = frac(p);
    float2 u = f * f * (3.0 - 2.0 * f);
    return lerp(lerp(hash(i + float2(0.0, 0.0)), hash(i + float2(1.0, 0.0)), u.x),
                lerp(hash(i + float2(0.0, 1.0)), hash(i + float2(1.0, 1.0)), u.x), u.y);
}

// Fractional Brownian Motion (4 octaves)
float fbm(float2 p) {
    float v = 0.0;
    float a = 0.5;
    float2 shift = float2(100.0, 100.0);
    for (int i = 0; i < 4; ++i) {
        v += a * noise(p);
        p = p * 2.0 + shift;
        a *= 0.5;
    }
    return v;
}

float4 ps_main(PS_INPUT input) : SV_Target {
    float d = length(input.uv);
    if (d > 1.0f) {
        discard;
    }
    
    float time = input.params.x;
    float type = input.params.y;
    
    // Type 0: Volumetric Procedural FBM Smoke
    if (type < 0.5f) {
        float2 p = input.uv * 3.0f + float2(time * 0.2f, time * 0.35f);
        float n = fbm(p + fbm(p + time * 0.1f));
        
        float falloff = smoothstep(1.0f, 0.2f, d);
        float density = saturate((n * 1.4f - 0.2f) * falloff * input.params.z);
        
        return float4(input.color.rgb * (0.7f + 0.3f * n), density * input.color.a);
    }
    // Type 1: Expanding Fireball Explosion
    else if (type < 1.5f) {
        float progress = saturate(time);
        float2 p = input.uv * (2.5f + progress * 2.0f);
        float n = fbm(p - float2(0.0, progress * 3.0f));
        
        float radius = 0.3f + 0.7f * sqrt(progress);
        float edge = smoothstep(radius, radius * 0.3f, d);
        
        // Fire colors: white core -> intense orange -> dark smoke
        float3 fire = lerp(float3(1.0, 0.35, 0.05), float3(1.3, 1.2, 0.8), saturate((1.0 - progress) * 2.0f - d));
        float alpha = edge * saturate((1.0f - progress * 0.85f) * n * 2.0f);
        
        return float4(fire * (1.0f + (1.0f - progress)), alpha * input.color.a);
    }
    // Type 2: Shockwave Refraction Ring
    else {
        float ring = 1.0f - abs(d - saturate(time));
        float alpha = pow(saturate(ring), 4.0f) * (1.0f - time);
        return float4(input.color.rgb, alpha * 0.65f);
    }
}
