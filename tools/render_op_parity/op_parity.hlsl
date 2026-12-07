// Op parity probe (W5, docs/visibility-layer/W5_NOTES.md): one float operation of the renderer's shaders, evaluated by
// the same GPU through the Direct3D 11 path (FXC, DXBC) and the Direct3D 12 path (DXC, DXIL), compared on the CPU.
// u0: input pairs (a, b) as raw floats; u1: one result per pair. b0.x: the operation.

#if defined(SHADOW_DXIL)
#define ROOT [RootSignature("RootConstants(num32BitConstants=4, b0), UAV(u0), UAV(u1)")]
#else
#define ROOT
#endif

cbuffer Root : register(b0)
{
    uint op;
    uint count;
    uint pad0;
    uint pad1;
};
// The ordered dot products the D3D11 shaders use (shaders/binding.hlsli SLENGTH).
#include "../../runtime/lift/render/shaders/binding.hlsli"
RWByteAddressBuffer g_in : register(u0);
RWByteAddressBuffer g_out : register(u1);

ROOT [numthreads(64, 1, 1)]
void CSOp(uint3 id : SV_DispatchThreadID)
{
    const uint i = id.x;
    if (i >= count)
        return;
    const float a = asfloat(g_in.Load(i * 8u));
    const float b = asfloat(g_in.Load(i * 8u + 4u));
    precise float r = 0.0;
    if (op == 0u)
        r = a / b;                                 // division (fog, normalisation, attenuation)
    else if (op == 1u)
        r = sqrt(abs(a));                          // sqrt
    else if (op == 2u || op == 3u)
    {
        precise float s, c;                        // particles.hlsl's rotation
        sincos(a, s, c);
        r = op == 2u ? s : c;
    }
    else if (op == 4u)
        r = length(float3(a, b, 0.5 * a));         // mesh.hlsl's normal length
    else if (op == 5u)
        r = saturate((a - b) / max(abs(b) + 1.0 - b, 1e-6));  // fog-shaped factor
    else if (op == 6u)
        r = a * b + b;                             // precise multiply-add (contraction check)
    else if (op >= 7u && op <= 16u)
    {
        precise const float4 u = float4(a, b, 0.5 * a + 1.0, 0.25 * b - 3.0);
        precise const float4 v = float4(b, -a, 0.75, 1.25) * 0.125;
        if (op == 7u)
            r = dot(u, v);                        // dot of 4 (mesh world rows, uv rows with w)
        else if (op == 8u)
            r = dot(u.xyz, v.xyz);                // dot of 3 (normals, uv rows)
        else if (op == 9u)
            r = dot(u.xy, v.xy);
        else if (op == 10u)
            r = length(u.xyz);                     // length (normal lengths), through the macro-free path
        else if (op == 11u)
            r = SLENGTH(u.xyz);
        else if (op == 13u)
            r = dot(u, v);                         // native dot on both (dp4 / Dot4)
        else if (op == 14u)
            r = dot(u.xyz, v.xyz);
        else if (op == 15u)
            r = dot(u.xy, v.xy);
        else if (op == 16u)
        {
            float4 nu = u, nv = v;                 // not precise: may the drivers contract?
            r = nu.x * nv.x + nu.y * nv.y + nu.z * nv.z;
        }
        else
        {
            precise const float4x4 m = float4x4(u, v, u.wzyx, v.yxwz);
            r = dot(mul(m, float4(v.xyz, 1.0)), float4(1.0, 0.0, 0.0, 0.0));  // matrix x vector (positions)
        }
    }
    else if (op == 17u)
        r = float(asuint(a) & 0xFFu) / 255.0;     // fog colour bytes
    else if (op == 18u)
        r = a / 255.0;                            // division by a literal
    else if (op == 19u)
    {
        precise const float s = saturate(abs(b) / (abs(b) + 1.0));
        r = lerp(a, b, s);                         // the fog blend
    }
    else if (op == 20u)
        r = saturate(a * b);                       // mul_sat
    else if (op == 21u)
        r = saturate((a - b) / max(abs(a) + abs(b) - b, 1e-6));  // div_sat (fog factor shape)
    g_out.Store(i * 4u, asuint(r));
}
