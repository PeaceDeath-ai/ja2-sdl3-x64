// mesh3d_vs.hlsl — Vertex stage for 3D skeletal/static character & vehicle meshes in JA2 2.5D isometric view.
cbuffer MeshVSConstants : register(b0, space1) {
    float4 ndc_rect;      // letterboxed canvas NDC (x0, y0_top, x1, y1_bottom)
    float2 canvas_size;   // logical game canvas size in pixels
    float2 world_origin;  // anchor point on game canvas in pixels (feet/base)
    float4 model_params;  // x = yawRad, y = scale, z = baseDepthNDC, w = depthScale
    float4 tint_color;    // RGBA tint
};

struct VS_INPUT {
    float3 inPos    : TEXCOORD0; // local space: X right, Y up, Z towards camera
    float3 inNormal : TEXCOORD1;
    float2 inUV     : TEXCOORD2;
    float4 inColor  : TEXCOORD3;
};

struct VS_OUTPUT {
    float4 pos       : SV_Position;
    float3 worldNorm : TEXCOORD0;
    float2 uv        : TEXCOORD1;
    float4 color     : TEXCOORD2;
    float2 pixelPos  : TEXCOORD3;
};

VS_OUTPUT vs_main(VS_INPUT input) {
    VS_OUTPUT output;

    float c = cos(model_params.x);
    float s = sin(model_params.x);
    float sc = model_params.y;

    float rx = (input.inPos.x * c - input.inPos.z * s) * sc;
    float rz = (input.inPos.x * s + input.inPos.z * c) * sc;
    float ry = input.inPos.y * sc;

    float nx = input.inNormal.x * c - input.inNormal.z * s;
    float nz = input.inNormal.x * s + input.inNormal.z * c;
    output.worldNorm = normalize(float3(nx, input.inNormal.y, nz));

    // 2:1 isometric projection into JA2 canvas pixels (Y grows downward)
    float2 pixelPos = float2(
        world_origin.x + rx,
        world_origin.y + rz * 0.5f - ry
    );
    output.pixelPos = pixelPos;

    float2 normPos = pixelPos / max(float2(1.0f, 1.0f), canvas_size);
    float ndcX = lerp(ndc_rect.x, ndc_rect.z, normPos.x);
    float ndcY = lerp(ndc_rect.y, ndc_rect.w, normPos.y);
    float depth = saturate(model_params.z - (rz * 0.5f + ry * 0.25f) * model_params.w);

    output.pos = float4(ndcX, ndcY, depth, 1.0f);
    output.uv = input.inUV;
    output.color = input.inColor * tint_color;
    return output;
}
