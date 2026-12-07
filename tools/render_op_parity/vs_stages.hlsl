// vs_parity's second subject: the steps of mesh.hlsl's normal and lighting math one per output, with VSMesh's inputs,
// constants and output signature, so the probe names the first step whose bits differ between the two compilers.
// Compile flags as the renderer's (build.cmd). Outputs (vs_parity's names):
//   pos.x  dot3(view_row[0].xyz, normal)           pos.y  the sum of squares of the three dots, (x x + y y) + z z
//   pos.z  sqrt of that                             pos.w  the first dot / the length
//   col.r  0.5 + 0.5 x that quotient                col.g  dot4(world_row[0], (position, 1))
//   col.b  max(0, dot3(normal, -directional_vector[0]))   col.a  directional_colour[0].r x col.b
//   uv0.x  ambient.r x ka                           uv0.y  saturate(uv0.x + col.a)
//   uv1.x  the three dots' first, squared           uv1.y  x x + y y
//   env.x  the SLENGTH macro of the three dots      env.y  second dot / the length      depth  third dot / the length
#include "../../runtime/lift/render/shaders/binding.hlsli"

cbuffer Lights : register(b1)
{
    float4 ambient;
    uint4 light_counts;
    float4 directional_colour[4];
    float4 directional_vector[4];
    float4 point_position[8];
    float4 point_colour[8];
};

cbuffer Draw : register(b2)
{
    float4x4 world_view_projection;
    float4 world_row[3];
    float4 view_row[3];
    float4 colour;
    float4 uv_row[2];
    uint texture_index;
    uint sampler_index;
    uint flags;
    uint uv_set;
    float cutoff;
    float ka;
    float coefficient;
    float fog_start;
    float fog_end;
    uint fog_colour;
    uint fog_enabled;
    float dissolve;
    float void_start;
    float void_end;
    float void_weight;
    float void_pad;
};

struct MeshVertex
{
    float3 position : POSITION;
    float3 normal : NORMAL;
    float4 colour : COLOR0;
    float2 uv0 : TEXCOORD0;
    float2 uv1 : TEXCOORD1;
};

struct MeshPixel
{
    float4 position : SV_Position;
    float4 colour : COLOR0;
    float2 uv0 : TEXCOORD0;
    float2 uv1 : TEXCOORD1;
    float2 env : TEXCOORD2;
    float depth : TEXCOORD3;
};

MeshPixel VSStages(MeshVertex v)
{
    MeshPixel o;
    precise const float3 n = float3(dot(view_row[0].xyz, v.normal), dot(view_row[1].xyz, v.normal),
                                    dot(view_row[2].xyz, v.normal));
    precise const float xx = n.x * n.x;
    precise const float xy = n.x * n.x + n.y * n.y;
    precise const float sum = (n.x * n.x + n.y * n.y) + n.z * n.z;
    precise const float len = sqrt(sum);
#if defined(QFORM) && QFORM == 1
    precise const float inverse = 1.0 / len;
    precise const float3 q = n * inverse;
#elif defined(QFORM) && QFORM == 2
    precise const float3 q = float3(n.x / len, n.y / len, n.z / len);
#elif defined(QFORM) && QFORM == 4
    precise const float inverse = rsqrt(sum);
    precise const float3 q = n * inverse;
#elif defined(QFORM) && QFORM == 5
    precise const float inverse = 1.0 / sqrt(sum);
    precise const float3 q = n * inverse;
#elif defined(QFORM) && QFORM == 3
    precise const float3 q = n * rcp(len);
#else
    precise const float3 q = n / len;
#endif
    precise const float half_x = 0.5 + 0.5 * q.x;
    precise const float world_x = dot(world_row[0], float4(v.position, 1.0));
    precise const float ndl = max(0.0, dot(v.normal, -directional_vector[0].xyz));
    precise const float lit = directional_colour[0].r * ndl;
    precise const float amb = ambient.r * ka;
    precise const float total = saturate(amb + lit);
    precise const float macro_length = SLENGTH(n);
    o.position = float4(n.x, sum, len, q.x);
    o.colour = float4(half_x, world_x, ndl, lit);
    o.uv0 = float2(amb, total);
    o.uv1 = float2(xx, xy);
    o.env = float2(macro_length, q.y);
    o.depth = q.z;
    return o;
}
