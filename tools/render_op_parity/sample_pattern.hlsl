// The 4x multisample pattern each API gives a render target of sample count 4, quality 0 (the scene targets of both
// renderers): the pixel shader writes GetRenderTargetSamplePosition(0..3) to u1 (op_parity.cpp, W5_NOTES.md 6).
#if defined(SHADOW_DXIL)
#define ROOT [RootSignature("RootFlags(ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT), UAV(u1)")]
#else
#define ROOT
#endif

RWByteAddressBuffer g_out : register(u1);

ROOT float4 VSFull(uint id : SV_VertexID) : SV_Position
{
    const float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}

ROOT float4 PSPattern(float4 p : SV_Position) : SV_Target
{
    for (uint i = 0; i < 4; ++i)
    {
        const float2 s = GetRenderTargetSamplePosition(i);
        g_out.Store2(i * 8u, asuint(s));
    }
    g_out.Store(32u, (uint)GetRenderTargetSampleCount());
    return float4(1, 1, 1, 1);
}

// Attribute interpolation (op_parity.cpp): one perspective triangle over a 64 x 64 target; every pixel stores its
// interpolated attributes and SV_Position.zw bit for bit, so both APIs' interpolation can be compared.
struct Varying
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
    float4 colour : COLOR0;
};

ROOT Varying VSInterp(uint id : SV_VertexID)
{
    static const float4 p[3] = {float4(-0.93, -0.87, 0.31, 1.3), float4(2.71, -1.13, 0.77, 2.9),
                                float4(-1.19, 3.37, 0.13, 0.7)};
    static const float2 t[3] = {float2(0.123, 7.77), float2(13.371, -2.5), float2(-4.21, 0.333)};
    static const float4 c[3] = {float4(0.2, 0.9, 0.31, 1.0), float4(0.73, 0.11, 0.5, 0.4), float4(0.05, 0.6, 0.99, 0.8)};
    Varying o;
    o.position = p[id] * float4(p[id].w, p[id].w, 1.0, 1.0);
    o.uv = t[id];
    o.colour = c[id];
    return o;
}

ROOT float4 PSInterp(Varying i) : SV_Target
{
    const uint at = ((uint)i.position.y * 64u + (uint)i.position.x) * 32u;
    g_out.Store4(at, asuint(float4(i.uv, i.position.zw)));
    g_out.Store4(at + 16u, asuint(i.colour));
    return float4(1, 1, 1, 1);
}
