// wall3d_vs.hlsl - Instanced 3D Wall Slabs in exact JA2 isometric projection.
// 36 vertices per box (12 triangles) generated from SV_VertexID.

struct WallInstance {
    float2 gridXY;
    float  orient;   // 0 = along X (TOP_LEFT), 1 = along Y (TOP_RIGHT)
    float  heightPx; // e.g. 50.0
    float  depthNDC;
    uint   matId;    // 0=plaster, 1=metal, 2=brick, 3=wood
    float2 pad;
};

StructuredBuffer<WallInstance> g_walls : register(t0, space0);

cbuffer WallVSConstants : register(b0, space1) {
    float4 cam_params;    // xy = camGridXY, zw = viewOffXY
    float4 canvas_params; // xy = canvasSize, zw = unused
};

struct VSOutput {
    float4 pos      : SV_Position;
    float3 worldPos : TEXCOORD0; // (wx, wy, wz)
    float3 normal   : TEXCOORD1;
    nointerpolation uint matId : TEXCOORD2;
    float2 pixelPos : TEXCOORD3;
};

static const float3 kBoxPos[36] = {
    // +Z (top)
    float3(0,0,1), float3(1,0,1), float3(1,1,1),
    float3(0,0,1), float3(1,1,1), float3(0,1,1),
    // +Y (front-left)
    float3(0,1,0), float3(1,1,0), float3(1,1,1),
    float3(0,1,0), float3(1,1,1), float3(0,1,1),
    // -Y (back-right)
    float3(1,0,0), float3(0,0,0), float3(0,0,1),
    float3(1,0,0), float3(0,0,1), float3(1,0,1),
    // +X (front-right)
    float3(1,1,0), float3(1,0,0), float3(1,0,1),
    float3(1,1,0), float3(1,0,1), float3(1,1,1),
    // -X (back-left)
    float3(0,0,0), float3(0,1,0), float3(0,1,1),
    float3(0,0,0), float3(0,1,1), float3(0,0,1),
    // -Z (bottom)
    float3(0,1,0), float3(0,0,0), float3(1,0,0),
    float3(0,1,0), float3(1,0,0), float3(1,1,0)
};

static const float3 kBoxNorm[6] = {
    float3( 0,  0,  1),
    float3( 0,  1,  0),
    float3( 0, -1,  0),
    float3( 1,  0,  0),
    float3(-1,  0,  0),
    float3( 0,  0, -1)
};

VSOutput vs_main(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    WallInstance w = g_walls[iid];
    float3 lp = kBoxPos[vid];
    float3 n  = kBoxNorm[vid / 6u];

    float thick = 0.16f;
    float3 size = (w.orient < 0.5f) ? float3(1.0f, thick, w.heightPx) : float3(thick, 1.0f, w.heightPx);
    float3 base = float3(w.gridXY.x, w.gridXY.y, 0.0f);
    float3 wp   = base + lp * size;

    float dGX = wp.x - cam_params.x;
    float dGY = wp.y - cam_params.y;
    float dCX = (dGX - dGY) * 20.0f;
    float dCY = (dGX + dGY) * 10.0f - wp.z;
    float2 px = float2(cam_params.z + dCX, cam_params.w + dCY);

    float2 ndc = float2(
        (px.x / max(1.0f, canvas_params.x)) * 2.0f - 1.0f,
        1.0f - (px.y / max(1.0f, canvas_params.y)) * 2.0f
    );

    VSOutput o;
    o.pos      = float4(ndc.x, ndc.y, w.depthNDC - lp.z * 0.0005f, 1.0f);
    o.worldPos = wp;
    o.normal   = n;
    o.matId    = w.matId;
    o.pixelPos = px;
    return o;
}
