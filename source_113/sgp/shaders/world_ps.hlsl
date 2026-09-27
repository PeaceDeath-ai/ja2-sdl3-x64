// world_ps.hlsl - pixel stage for the GPU world sprite pass (indexed 8bpp pool).
//
// SCOPE: this shader renders ONLY the indexed (8bpp) sprite atlas pool. The 16bpp
// "direct" pool already holds final RGBA colour and will use a separate, simpler
// shader later; do not try to multiplex both pools through this one, the atlas
// splits them precisely so that each draw call binds a single payload format.
//
// ATLAS ENCODING CONTRACT (must match SpriteAtlas.cpp exactly):
//   Indexed atlas pages are R16_UNORM. Each texel holds a 16-bit value:
//       0      -> fully transparent sentinel
//       1..256 -> opaque, real 8bpp palette index is (value - 1)
//   Zero is a collision-free sentinel because a plain 8bpp index would clash with
//   index 0, which is a legitimate opaque colour in JA2 palettes.

// SDL 3.4 has no separate "bind fragment textures" call: every fragment texture is
// bound as a texture+sampler PAIR via SDL_BindGPUFragmentSamplers. Two textures
// therefore mean two pairs, hence two samplers (s0 for the atlas, s1 for the
// palette). Declaring a single shared sampler would not match how SDL allocates
// binding slots.
Texture2D<float4> atlas_tex    : register(t0, space2);  // R16_UNORM indexed page
SamplerState      atlas_smp    : register(s0, space2);
Texture2D<float4> palette_tex : register(t1, space2);  // palette grid, 256 wide
SamplerState      palette_smp : register(s1, space2);

// SDL 3.4 DXIL binding order: pixel-shader uniform buffers live in (b, space3),
// NOT space0. Fed with SDL_PushGPUFragmentUniformData(cmd, slot 0, ...). There is no
// SDL_SetGPUUniformBuffer in this SDL version. Keep the C++ struct in sync.
cbuffer PSConstants : register(b0, space3) {
    uint palette_rows;   // offset 0
};

struct PS_INPUT {
    float4 pos      : SV_Position;
    float2 uv       : TEXCOORD0;
    nointerpolation uint shade   : TEXCOORD1;
    nointerpolation uint palette : TEXCOORD2;
};

float4 ps_main(PS_INPUT input) : SV_Target {
    // Recover the exact stored 16-bit value from the normalised sample.
    uint stored = (uint)round(atlas_tex.Sample(atlas_smp, input.uv).r * 65535.0);

    // 0 is the transparent sentinel: kill the fragment outright. Using discard
    // rather than alpha blending here because it is what lets the real JA2
    // transparency holes work without inventing a colour that would blend wrong.
    if (stored == 0u) {
        discard;
    }

    // Stored value is palIdx + 1, so undo the bias.
    uint palIdx = stored - 1u;

    // Palette grid lookup: each palette is 256 texels wide, 1 texel tall,
    // laid out `palette_rows` deep.
    float2 paletteUV = float2(
        ((float)palIdx + 0.5f) / 256.0f,
        ((float)input.palette + 0.5f) / max(1.0f, (float)palette_rows)
    );

    float4 colour = palette_tex.Sample(palette_smp, paletteUV);

    // SHADE APPROXIMATION, intentional for Wave 1: JA2 uses 48 lookup tables
    // (pShadeTable) and this approximates them with a linear brightness ramp.
    // Visually close, not pixel-identical. The real shade tables get uploaded as
    // a 48-row lookup texture in a later wave.
    const float kShadeLevels = 16.0f;
    float brightness = saturate(1.0f - ((float)input.shade / kShadeLevels));

    return float4(colour.rgb * brightness, 1.0f);
}
