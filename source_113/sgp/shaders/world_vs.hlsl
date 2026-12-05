// SDL 3.4 DXIL binding order (see SDL_gpu.h "Shader resource bindings"):
//   vertex:  (t,space0) textures, (s,space0) samplers, (b,space1) uniform buffers
//   pixel:   (t,space2) textures, (s,space2) samplers, (b,space3) uniform buffers
//
// This SDL version has no SDL_SetGPUUniformBuffer at all: uniform buffers are fed
// exclusively through SDL_PushGPUVertexUniformData / ...FragmentUniformData. So the
// whole vertex-side constant block lives in ONE space1 b0 cbuffer, pushed with
// SDL_PushGPUVertexUniformData(cmd, slot 0, ...). Keep the C++ struct in sync.
cbuffer PushConstants : register(b0, space1) {
    // NDC corners of the letterboxed game canvas, as (x0, y0, x1, y1).
    //
    // Y-AXIS CONTRACT, do not get this backwards: JA2 game space has Y growing
    // DOWNWARD (pixel row 0 is the top of the world), while NDC Y grows UPWARD.
    // The mapping below therefore expects the C++ side to pass a rect that is
    // already flipped vertically, i.e. ndc_rect.y (top) must be GREATER than
    // ndc_rect.w (bottom). If you pass a normal bottom-up rect here, the whole
    // world renders vertically mirrored and it will look like a plausible bug.
    float4 ndc_rect;      // offset 0

    float2 canvas_size;   // offset 16, logical game canvas size in pixels
    uint   shade_rows;    // offset 24, total rows in the shade grid (unused here; the
                          // pixel stage needs it, the vertex stage never reads it)
    uint   vs_pad;        // offset 28
    float4 shadow_vec;    // offset 32: xy = directional character shadow tip offset in px
};

struct VS_INPUT {
    float2 inPos    : TEXCOORD0;   // destination top-left in game-space pixels
    float2 inSize   : TEXCOORD1;   // size in game-space pixels
    float4 inUV     : TEXCOORD2;   // atlas u0,v0,u1,v1
    float  inDepth  : TEXCOORD3;   // NDC depth in [0,1]
    uint   inShade  : TEXCOORD4;   // shade level
    uint   inPalette: TEXCOORD5;   // palette slot index
    uint   inOutline: TEXCOORD6;   // outline/shadow mode for palIdx == 254
};

struct VS_OUTPUT {
    float4 pos      : SV_Position;
    float2 uv       : TEXCOORD0;
    nointerpolation uint shade   : TEXCOORD1;
    nointerpolation uint palette : TEXCOORD2;
    float2 localUV  : TEXCOORD3;
    float2 pixelPos : TEXCOORD4;
    nointerpolation uint outline : TEXCOORD5;
};

VS_OUTPUT vs_main(VS_INPUT input, uint id : SV_VertexID) {
    VS_OUTPUT output;
    
    // Unit quad corners
    float2 quadPos = float2(id & 1, id >> 1);
    output.localUV = quadPos;
    
    // Pixel coordinates in game space (with directional ground-plane skew for character shadows)
    float2 pixelPos = input.inPos + quadPos * input.inSize;
    if ((input.inOutline & 0x40000u) != 0u) {
        float topFactor = 1.0f - quadPos.y; // 1 at head, 0 anchored at feet
        pixelPos.x += shadow_vec.x * topFactor;
        pixelPos.y = (input.inPos.y + input.inSize.y) - (input.inSize.y * 0.34f * topFactor) + shadow_vec.y * topFactor;
    }
    output.pixelPos = pixelPos;
    
    // Normalize to [0, 1] relative to the game canvas
    float2 normPos = pixelPos / canvas_size;
    
    // Map to NDC letterbox rect (x0, y0, x1, y1)
    float ndcX = lerp(ndc_rect.x, ndc_rect.z, normPos.x);
    float ndcY = lerp(ndc_rect.y, ndc_rect.w, normPos.y);
    
    output.pos = float4(ndcX, ndcY, input.inDepth, 1.0f);
    
    // Lerp UV using the unit quad
    output.uv = lerp(input.inUV.xy, input.inUV.zw, quadPos);
    
    output.shade = input.inShade;
    output.palette = input.inPalette;
    output.outline = input.inOutline;
    
    return output;
}
