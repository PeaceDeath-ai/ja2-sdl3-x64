Texture2D<float4> scene_tex : register(t0, space2);
SamplerState      scene_smp : register(s0, space2);

cbuffer EffectPSConstants : register(b0, space3) {
    float2 invScreenSize;
    float2 effectPad;
};

struct PS_INPUT {
    float4 pos      : SV_Position;
    float2 uv       : TEXCOORD0;
    float4 color    : TEXCOORD1;
    float4 params   : TEXCOORD2;
};

float hash(float2 p) {
    p = frac(p * float2(123.34f, 456.21f));
    p += dot(p, p + 45.32f);
    return frac(p.x * p.y);
}

float noise(float2 p) {
    float2 i = floor(p);
    float2 f = frac(p);
    float2 u = f * f * (3.0f - 2.0f * f);
    return lerp(lerp(hash(i + float2(0.0f, 0.0f)), hash(i + float2(1.0f, 0.0f)), u.x),
                lerp(hash(i + float2(0.0f, 1.0f)), hash(i + float2(1.0f, 1.0f)), u.x), u.y);
}

float fbm5(float2 p) {
    float v = 0.0f;
    float a = 0.5f;
    float2x2 rot = float2x2(0.8f, 0.6f, -0.6f, 0.8f);
    [unroll]
    for (int i = 0; i < 5; ++i) {
        v += a * noise(p);
        p = mul(rot, p) * 2.03f + float2(17.1f, 31.7f);
        a *= 0.5f;
    }
    return v;
}

// Domain-warped density for swirling billowy smoke & fire
float warpedDensity(float2 p, float t) {
    float2 q = float2(fbm5(p + float2(0.0f, t * 0.4f)),
                      fbm5(p + float2(5.2f, -t * 0.3f)));
    return fbm5(p + 1.85f * q + float2(t * 0.15f, -t * 0.55f));
}

float4 ps_main(PS_INPUT input) : SV_Target {
    float d = length(input.uv);
    float time = input.params.x;
    float type = input.params.y;
    float intensity = input.params.z;
    float seed = input.params.w;

    // ── Type 0: Volumetric Directional Lit Smoke ──────────────────────────────
    if (type < 0.5f) {
        if (d > 1.0f) discard;
        float2 p = input.uv * 2.6f + float2(seed * 7.3f, seed * 13.1f);
        float eps = 0.045f;
        float n0 = warpedDensity(p, time);
        float nx = warpedDensity(p + float2(eps, 0.0f), time);
        float ny = warpedDensity(p + float2(0.0f, eps), time);

        // Break up circular silhouette using noise-driven radial erosion
        float radialMask = pow(saturate(1.0f - d), 0.72f);
        float billow = n0 * 1.38f - (1.0f - radialMask) * 1.18f;
        float density = saturate(billow * 1.85f * intensity);
        if (density < 0.015f) discard;

        // Reconstruct 3D cloud surface normal from density gradient
        float3 N = normalize(float3((n0 - nx) * 14.0f, (n0 - ny) * 14.0f, 0.45f));
        float3 sunDir = normalize(float3(-0.55f, -0.65f, 0.52f));
        float ndotl = saturate(dot(N, sunDir) * 0.55f + 0.45f);

        // Self-shadowing & warm under-glow from ground blast
        float selfShadow = lerp(0.45f, 1.15f, ndotl) * exp(-density * 0.25f);
        float underGlow = saturate(N.y * 0.5f + 0.5f) * saturate(1.0f - time * 1.2f);
        float3 smokeCol = input.color.rgb * selfShadow
                        + float3(1.35f, 0.45f, 0.08f) * underGlow * 0.55f;

        return float4(smokeCol, density * input.color.a);
    }

    // ── Type 1: Blackbody Radiation Fireball ──────────────────────────────────
    if (type < 1.5f) {
        if (d > 1.0f) discard;
        float progress = saturate(time);
        float2 p = input.uv * (2.6f + progress * 1.6f) + float2(seed * 5.1f, seed * 9.7f);
        float n = warpedDensity(p, progress * 3.0f);

        float radius = 0.35f + 0.62f * sqrt(progress);
        // Distort radial distance with turbulence so flame edges lick outward organically
        float warpedD = d + (n - 0.5f) * 0.45f;
        float radial = 1.0f - smoothstep(radius * 0.15f, radius, warpedD);
        float temp = saturate(radial * (0.55f + 1.05f * n) * (1.28f - progress * 0.92f));
        if (temp < 0.03f) discard;

        // Physical Blackbody temperature ramp (soot -> crimson -> amber -> HDR white-hot plasma)
        float3 soot    = float3(0.09f, 0.07f, 0.07f);
        float3 crimson = float3(1.25f, 0.16f, 0.02f);
        float3 amber   = float3(3.80f, 1.05f, 0.14f);
        float3 plasma  = float3(7.00f, 5.20f, 2.60f);

        float3 col = soot;
        col = lerp(col, crimson, smoothstep(0.04f, 0.26f, temp));
        col = lerp(col, amber,   smoothstep(0.26f, 0.58f, temp));
        col = lerp(col, plasma,  smoothstep(0.58f, 0.88f, temp));

        float alpha = saturate(temp * 2.4f) * (1.0f - progress * 0.80f) * input.color.a;
        return float4(col * max(0.5f, intensity), alpha);
    }

    // ── Type 2: Screen-Space Refraction Shockwave ─────────────────────────────
    if (type < 2.5f) {
        if (d > 1.0f) discard;
        float progress = saturate(time);
        float ringCenter = 0.15f + progress * 0.80f;
        float distFromRing = d - ringCenter;
        float waveWidth = 0.10f + 0.06f * progress;

        // Sharp leading compression front + smooth rarefaction tail
        float waveProfile = exp(-(distFromRing * distFromRing) / (waveWidth * waveWidth));
        float envelope = (1.0f - progress) * (1.0f - progress * 0.5f);
        float strength = waveProfile * envelope * intensity;
        if (strength < 0.005f) discard;

        float2 dir = (d > 0.0001f) ? (input.uv / d) : float2(0.0f, 0.0f);
        float2 screenUV = input.pos.xy * invScreenSize;

        // Chromatic air refraction (R/G/B slightly separated)
        float2 refrOffset = dir * (strength * 0.022f);
        float r = scene_tex.Sample(scene_smp, saturate(screenUV - refrOffset * 1.15f)).r;
        float g = scene_tex.Sample(scene_smp, saturate(screenUV - refrOffset * 1.00f)).g;
        float b = scene_tex.Sample(scene_smp, saturate(screenUV - refrOffset * 0.85f)).b;

        // Subtle kicked-up dust rim
        float dustRim = saturate(waveProfile * 0.28f * (1.0f - progress));
        float3 refracted = lerp(float3(r, g, b), float3(0.75f, 0.68f, 0.58f), dustRim);
        return float4(refracted, saturate(waveProfile * 1.35f * (1.0f - progress)));
    }

    // ── Type 3: Velocity-Stretched Hot HDR Sparks / Soft Lamp Bulb Halo ──────
    if (type < 3.5f) {
        if (d > 1.0f) discard;
        if (seed < -10.0f) {
            // Soft isotropic HDR bulb halo for street lamps & indoor fixtures
            float halo = exp(-d * d * 5.0f);
            return float4(input.color.rgb * (1.0f + halo * 2.2f * intensity), halo * input.color.a);
        }
        // seed carries travel angle in radians
        float ca = cos(seed), sa = sin(seed);
        float2 ruv = float2(input.uv.x * ca + input.uv.y * sa,
                           -input.uv.x * sa + input.uv.y * ca);
        // Elongated along X (travel axis), razor-thin along Y
        float streakDist = ruv.x * ruv.x * 1.8f + ruv.y * ruv.y * 55.0f;
        float core = exp(-streakDist * 3.5f);
        if (core < 0.01f) discard;
        float3 sparkCol = input.color.rgb * (1.0f + core * 5.5f * intensity);
        return float4(sparkCol, core * input.color.a);
    }

    // ── Type 4: Tumbling 3D-Shaded Physical Debris Chunk ──────────────────────
    // params.x = rotation angle, params.z = material (0=brick, 1=wood, 2=roof/slate, 3=metal)
    if (type < 4.5f) {
        float ang = time;
        float ca = cos(ang), sa = sin(ang);
        float2 ruv = float2(input.uv.x * ca - input.uv.y * sa,
                            input.uv.x * sa + input.uv.y * ca);

        // Chipped irregular chunk silhouette
        float chip = (hash(float2(seed, 1.0f)) - 0.5f) * 0.25f;
        float boxDist = max(abs(ruv.x) * 0.95f, abs(ruv.y) * (1.15f + chip));
        if (boxDist > 0.82f) discard;

        // 3D beveled face lighting (top-left lit face, dark underside)
        float bevel = smoothstep(0.82f, 0.52f, boxDist);
        float3 faceN = normalize(float3(ruv.x * 0.8f, ruv.y * 0.8f, bevel));
        float3 sun = normalize(float3(-0.6f, -0.7f, 0.45f));
        float shade = saturate(dot(faceN, sun) * 0.65f + 0.35f);

        // Material base colors (0=brick/concrete, 1=wood/splinter, 2=slate/roof, 3=metal)
        float mat = input.params.z;
        float3 matCol = float3(0.46f, 0.32f, 0.25f); // brick/terracotta
        if (mat >= 0.5f && mat < 1.5f)      matCol = float3(0.42f, 0.28f, 0.14f); // wood
        else if (mat >= 1.5f && mat < 2.5f) matCol = float3(0.28f, 0.26f, 0.26f); // roof slate/concrete
        else if (mat >= 2.5f)               matCol = float3(0.55f, 0.58f, 0.62f); // steel/metal

        float grain = 0.82f + 0.36f * hash(floor((ruv + 1.0f) * 5.0f) + seed);
        return float4(matCol * shade * grain * input.color.rgb, input.color.a);
    }

    // ── Type 6: Ejected Brass Casing (ballistics solved on the CPU) ───────────
    // params.x = tumble angle, params.w = per-casing seed, color.a = fade.
    if (type >= 5.5f && type < 6.5f) {
        if (d > 1.0f) discard;
        float ang = time;
        float ca = cos(ang), sa = sin(ang);
        float2 ruv = float2(input.uv.x * ca - input.uv.y * sa,
                            input.uv.x * sa + input.uv.y * ca);
        // Elongated tube with a wider rim at the base of the cartridge.
        float tube = smoothstep(0.94f, 0.64f, abs(ruv.y)) *
                     smoothstep(1.04f, 0.74f, abs(ruv.x));
        float rim = smoothstep(0.28f, 0.12f, abs(ruv.x - 0.74f)) *
                    smoothstep(0.46f, 0.28f, abs(ruv.y));
        float mask = saturate(tube + rim * 0.55f);
        if (mask < 0.08f) discard;
        // Cylindrical shading plus a specular sweep that travels with the tumble,
        // so a spinning casing flashes instead of reading as a flat pixel. The
        // range stays under ~1.0: a brass casing must not trip the HDR bloom.
        float cyl = 0.55f + 0.45f * cos(ruv.y * 1.9f + 1.5708f);
        float sheen = pow(saturate(1.0f - abs(ruv.y + 0.35f) * 1.6f), 3.0f);
        float sparkle = 0.75f + 0.25f * sin(ang * 3.0f + seed * 6.28318f);
        float3 col = input.color.rgb * (0.62f + cyl * 0.42f) +
                     float3(1.0f, 0.95f, 0.75f) * sheen * sparkle * 0.24f;
        return float4(col * input.params.z, mask * input.color.a);
    }

    // ── Type 5: Atmospheric Weather Particle (Rain Streak / Ground Splash / Sand / Snow) ──
    {
        if (d > 1.0f) discard;
        // seed carries angle in radians;
        // intensity > 1.5 = rain streak (thin, razor-sharp with motion fade)
        // intensity 1.05..1.45 = ground raindrop splash ring
        // intensity <= 1.0 = soft snow flake / sand grain
        if (intensity > 1.5f) {
            float ca = cos(seed), sa = sin(seed);
            float2 ruv = float2(input.uv.x * ca + input.uv.y * sa,
                               -input.uv.x * sa + input.uv.y * ca);
            // Tapered streak: razor-thin across Y, brighter leading tip (+X), fading tail (-X)
            float tailFade = smoothstep(-0.95f, 0.45f, ruv.x) * smoothstep(1.0f, 0.55f, ruv.x);
            float streak = exp(-(ruv.x * ruv.x * 1.15f + ruv.y * ruv.y * 260.0f) * 2.8f) * tailFade;
            if (streak < 0.015f) discard;
            return float4(input.color.rgb, streak * input.color.a);
        } else if (intensity > 1.05f) {
            // Ground impact splash: tiny expanding micro-crown on wet ground
            float progress = saturate(time);
            float ringR = 0.22f + progress * 0.68f;
            float distR = abs(d - ringR);
            float ring = exp(-distR * distR * 36.0f) * (1.0f - progress);
            if (ring < 0.02f) discard;
            return float4(input.color.rgb, ring * input.color.a);
        } else {
            // Soft floating snow flake or sand grain
            float mote = exp(-d * d * 4.8f);
            if (mote < 0.02f) discard;
            return float4(input.color.rgb * (1.0f + mote * intensity), mote * input.color.a);
        }
    }
}
