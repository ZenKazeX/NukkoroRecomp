// Resource binding, one shader source for two APIs (pc-engine/dx11 ARCHITECTURE_MAP.md section 5).
//
// Direct3D 12 (DXC, SM 6.6): every texture, buffer and sampler is fetched from the descriptor heaps by an index the
// constant blocks carry (bindless). Direct3D 11 (FXC, SM 5.0, SHADOW_D3D11 defined): there are no heaps to index; each
// shader declares its resources at fixed registers and the D3D11 renderer binds the resource the index names to that
// register before the draw (render_d3d11/d3d11_renderer.cpp). The index stays in the block either way: the shaders
// still test it against 0xFFFFFFFF ("none"), so the math, the branches and the constant layouts are the same bytes on
// both APIs.
//
//   RESOURCE(global, index)  the D3D11 global, or ResourceDescriptorHeap[index]
//   SAMPLER(global, index)   the D3D11 global, or SamplerDescriptorHeap[index]
#ifndef SHADOW_BINDING_HLSLI
#define SHADOW_BINDING_HLSLI
#if defined(SHADOW_D3D11)
// `texture` is a reserved word of FXC's language (the legacy effect syntax); the constant blocks' field keeps its
// name in the source and its place in the layout.
#define texture texture_index
#define RESOURCE(global, index) global
#define SAMPLER(global, index) global
#else
#define RESOURCE(global, index) ResourceDescriptorHeap[index]
#define SAMPLER(global, index) SamplerDescriptorHeap[index]
#endif

// Lengths that give the same bits on both APIs (docs/visibility-layer/W5_NOTES.md 6, measured on this GPU by
// tools/render_op_parity). dot() is the same on both: DXC emits the Dot2 / Dot3 / Dot4 operations and FXC the dp2 / dp3 /
// dp4 instructions, and the driver evaluates them alike (262,144 of 262,144 results equal). length() is not: DXC
// writes it out as separately rounded multiplies and adds, (x*x + y*y) + z*z, while FXC emits dp3, so about 1 result in
// 16 differs in the last bit (and every lit vertex, normal and fog depth downstream of it). On Direct3D 11 SLENGTH
// writes the sum out in DXC's order (precise: never fused or reordered); on Direct3D 12 it is length() itself, so the
// DXIL is unchanged.
//   SLENGTH(v)   length(v) of a float3
#if defined(SHADOW_D3D11)
float shadow_length(float3 v)
{
    precise const float sum = (v.x * v.x + v.y * v.y) + v.z * v.z;
    precise const float r = sqrt(sum);
    return r;
}
#define SLENGTH(v) shadow_length(v)
#else
#define SLENGTH(v) length(v)
#endif
// A column-major float4x4 times a point (w = 1): clip positions (pc-engine/dx11-parity PROBLEM_MAP.md 7, measured by
// tools/render_op_parity ops 22-27). DXC writes mul(m, float4(p, 1)) per component as a chain of FMad operations,
//   FMad(m[i][3], 1, FMad(m[i][2], p.z, FMad(m[i][1], p.y, p.x * m[i][0]))),
// and the driver evaluates a precise FMad fused (one rounding: 1,048,576 of 1,048,576 results equal fma()). FXC writes
// the same source as separate mul and add instructions, which a precise shader must round separately: 213,605 of
// 1,048,576 chain results differ in the last bit, so every vertex position, and the depth, coverage and interpolants
// behind it, differed between the two APIs. On Direct3D 11 the chain is written with mad(), which FXC emits as the
// mad instruction and the driver fuses exactly like FMad (1,048,576 of 1,048,576 equal); on Direct3D 12 it is mul()
// itself, so the DXIL is unchanged.
//   SMUL_POINT(m, p)   mul(m, float4(p, 1.0)) of a float4x4 m and a float3 p
#if defined(SHADOW_D3D11)
float4 shadow_mul_point(float4x4 m, float3 p)
{
    precise float4 r;
    [unroll] for (uint i = 0; i < 4; ++i)
        r[i] = mad(m[i][3], 1.0, mad(m[i][2], p.z, mad(m[i][1], p.y, p.x * m[i][0])));
    return r;
}
#define SMUL_POINT(m, p) shadow_mul_point(m, p)
#else
#define SMUL_POINT(m, p) mul(m, float4(p, 1.0))
#endif
// A float3 divided by its own length (normals, the direction to a point light): PROBLEM_MAP.md 8, measured by
// tools/render_op_parity vs_parity (the renderer's VSMesh on both APIs, every output of 65,536 vertices per case).
// The driver evaluates DXIL's v / sqrt(s) as v * rsq(s) (one reciprocal square root, then a multiply), but DXBC's
// div by a sqrt as v * rcp(sqrt(s)): 24,050 of 65,536 quotients differed in the last bit, and with them every lit
// colour and every environment coordinate. On Direct3D 11 the quotient is written v * rsqrt(s), which FXC emits as
// rsq + mul and the driver evaluates exactly as it does the DXIL (0 of 65,536 differ); s is SLENGTH's sum, in its
// order. On Direct3D 12 it is the division itself, so the DXIL is unchanged.
//   SDIV_LENGTH(v, length)   v / length, where length is SLENGTH(v)
#if defined(SHADOW_D3D11)
float3 shadow_div_length(float3 v)
{
    precise const float sum = (v.x * v.x + v.y * v.y) + v.z * v.z;
    precise const float inverse = rsqrt(sum);
    precise const float3 r = v * inverse;
    return r;
}
#define SDIV_LENGTH(v, length) shadow_div_length(v)
#else
#define SDIV_LENGTH(v, length) ((v) / (length))
#endif
#endif
