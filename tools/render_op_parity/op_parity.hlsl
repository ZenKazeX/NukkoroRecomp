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
    else if (op >= 22u && op <= 31u)
    {
        // Multiply-add forms (dx11-parity): DXC writes mul(matrix, vector) of a column-major matrix as a chain of
        // FMad operations; FXC writes the same source as separate mul and add instructions. Third and further
        // operands are made from a and b by exact bit operations (no rounding before the operation under test).
        const float c = asfloat((asuint(b) & 0xFFFFFF00u) | (asuint(a) & 0xFFu));
        const float m0 = asfloat((asuint(a) & 0xFFFF0000u) | ((asuint(b) >> 3) & 0xFFFFu));
        const float m1 = asfloat((asuint(b) & 0xFFFF0000u) | ((asuint(a) >> 5) & 0xFFFFu));
        const float m2 = asfloat((asuint(a) & 0xFFFF0000u) | ((asuint(b) >> 7) & 0xFFFFu));
        const float m3 = asfloat((asuint(b) & 0xFFFF0000u) | ((asuint(a) >> 2) & 0xFFFFu));
        if (op == 22u)
            r = mad(a, b, c);                      // the mad instruction / FMad operation on both
        else if (op == 23u)
        {
#if defined(SHADOW_DXIL)
            r = mad(a, b, c);                      // FMad (what DXC's mul() emits) ...
#else
            r = a * b + c;                         // ... against FXC's separate mul, add (what its mul() emits)
#endif
        }
        else if (op == 24u)
            r = a * b + c;                         // written out on both
        else if (op == 25u)
            r = mad(m3, 1.0, mad(m2, c, mad(m1, b, a * m0)));   // DXC's position chain, as mad on both
        else if (op == 26u)
        {
#if defined(SHADOW_DXIL)
            r = mad(m3, 1.0, mad(m2, c, mad(m1, b, a * m0)));
#else
            r = ((a * m0 + b * m1) + c * m2) + m3;  // FXC's mul(column-major matrix, vector)
#endif
        }
        else if (op == 27u)
        {
#if defined(SHADOW_DXIL)
            r = mad(m3, 1.0, mad(m2, c, mad(m1, b, a * m0)));
#else
            r = dot(float4(a, b, c, 1.0), float4(m0, m1, m2, m3));  // dp4 against the FMad chain
#endif
        }
        else if (op == 28u)
            r = dot(float3(m0, m1, m2), float3(a, b, 1.0));        // the UV rows: a dot with a literal 1 (mesh.hlsl)
        else if (op == 29u)
            r = dot(float4(m0, m1, m2, m3), float4(a, b, c, 1.0)); // the world rows: dot of 4 with a literal 1
        else if (op == 30u)
            r = mad(m1, b, a * m0) + m2;                           // a candidate order for op 28
        else
            r = mad(m0, a, mad(m1, b, m2));                        // another
    }
    g_out.Store(i * 4u, asuint(r));
}
