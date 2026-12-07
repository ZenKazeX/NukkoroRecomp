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
#endif
