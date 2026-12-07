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
