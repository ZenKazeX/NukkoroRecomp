// Vertex-stage parity probe (pc-engine/dx11-parity PROBLEM_MAP.md): the renderer's own mesh vertex shader, VSMesh,
// as the build compiles it for each API (FXC DXBC for Direct3D 11, DXC DXIL for Direct3D 12), run on the same GPU
// over the same random vertices and constants; every output of every vertex is captured by stream output and compared
// bit for bit. Unlike op_parity (single operations in a compute shader) this compares the exact instruction streams
// the game runs, in the vertex stage. Headless, no rasterisation.
//
//   vs_parity.exe [<directory of the .cso files>] [vertices] [vsmesh | vsstages]

#define NOMINMAX
#include <d3d11_1.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

std::vector<char> read_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return std::vector<char>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

struct Rng {
    std::uint64_t s = 0x9E3779B97F4A7C15ull;
    std::uint32_t next() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return static_cast<std::uint32_t>(s >> 11); }
    float uniform(float lo, float hi) { return lo + (hi - lo) * (next() / 4294967296.0f); }
};

// mesh.hlsl MeshVertex, one stream: position, normal, colour (RGBA8), uv0, uv1.
struct Vertex {
    float position[3];
    float normal[3];
    std::uint8_t colour[4];
    float uv0[2];
    float uv1[2];
};
static_assert(sizeof(Vertex) == 44, "vertex layout");

// mesh.hlsl MeshPixel: position, colour, uv0, uv1, env, depth.
constexpr int kOutputs = 15;
const char* kOutputNames[kOutputs] = {"pos.x", "pos.y", "pos.z", "pos.w", "col.r", "col.g", "col.b", "col.a",
                                      "uv0.x", "uv0.y", "uv1.x", "uv1.y", "env.x", "env.y", "depth"};

// mesh.hlsl cbuffer Lights (b1): 26 registers; cbuffer Draw (b2): 17 registers.
struct Lights {
    float ambient[4];
    std::uint32_t counts[4];
    float directional_colour[4][4];
    float directional_vector[4][4];
    float point_position[8][4];
    float point_colour[8][4];
};
struct Draw {
    float world_view_projection[16];  // register c = column c
    float world_row[3][4];
    float view_row[3][4];
    float colour[4];
    float uv_row[2][4];
    std::uint32_t texture, sampler_index, flags, uv_set;
    float cutoff, ka, coefficient, fog_start;
    float fog_end;
    std::uint32_t fog_colour, fog_enabled;
    float dissolve;
    float void_start, void_end, void_weight, void_pad;
};
static_assert(sizeof(Lights) == 416 && sizeof(Draw) == 272, "constant layouts");

struct Case {
    const char* name;
    std::uint32_t flags;  // mesh.hlsl: 1 P, 2 M, 4 L, 8 X, 16 combined
    bool uv_transform;
    bool rigid;           // the world rows a rotation (else rotation x non-uniform scale)
    std::uint32_t directional, points;
    std::uint32_t uv_set;
};

void fill(const Case& c, Rng& r, Lights* lights, Draw* draw) {
    *lights = Lights{};
    *draw = Draw{};
    for (int i = 0; i < 16; ++i)
        draw->world_view_projection[i] = (i % 4 == 3 || i >= 12) ? r.uniform(-900.0f, 900.0f) : r.uniform(-2.0f, 2.0f);
    // A rotation about a random axis (Rodrigues), optionally scaled per axis, with a translation.
    float axis[3] = {r.uniform(-1, 1), r.uniform(-1, 1), r.uniform(-1, 1)};
    const float n = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
    for (float& a : axis)
        a /= n;
    const float angle = r.uniform(0.0f, 6.28f), cs = std::cos(angle), sn = std::sin(angle);
    const float scale[3] = {c.rigid ? 1.0f : r.uniform(0.5f, 9.0f), c.rigid ? 1.0f : r.uniform(0.5f, 9.0f),
                            c.rigid ? 1.0f : r.uniform(0.5f, 9.0f)};
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col) {
            const float cross = row == col ? 0.0f
                                : (3 + col - row) % 3 == 1 ? -axis[3 - row - col] : axis[3 - row - col];
            const float m = cs * (row == col ? 1.0f : 0.0f) + (1.0f - cs) * axis[row] * axis[col] + sn * cross;
            draw->world_row[row][col] = m * scale[col];
            draw->view_row[row][col] = r.uniform(-1.0f, 1.0f);
        }
        draw->world_row[row][3] = r.uniform(-6000.0f, 6000.0f);
    }
    for (float& v : draw->colour)
        v = r.uniform(0.0f, 1.0f);
    draw->uv_row[0][0] = 1.0f;
    draw->uv_row[1][1] = 1.0f;
    if (c.uv_transform) {
        draw->uv_row[0][2] = r.uniform(-2.0f, 2.0f);
        draw->uv_row[1][2] = r.uniform(-2.0f, 2.0f);
        draw->uv_row[0][0] = r.uniform(0.5f, 2.0f);
        draw->uv_row[0][1] = r.uniform(-0.5f, 0.5f);
        draw->uv_row[1][0] = r.uniform(-0.5f, 0.5f);
        draw->uv_row[1][1] = r.uniform(0.5f, 2.0f);
    }
    draw->texture = 0xFFFFFFFFu;
    draw->flags = c.flags;
    draw->uv_set = c.uv_set;
    draw->ka = r.uniform(0.2f, 1.0f);
    lights->ambient[0] = r.uniform(0.0f, 0.6f);
    lights->ambient[1] = r.uniform(0.0f, 0.6f);
    lights->ambient[2] = r.uniform(0.0f, 0.6f);
    lights->counts[0] = c.directional;
    lights->counts[1] = c.points;
    for (std::uint32_t i = 0; i < c.directional; ++i) {
        float d[3] = {r.uniform(-1, 1), r.uniform(-1, 1), r.uniform(-1, 1)};
        const float length = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        for (int k = 0; k < 3; ++k) {
            lights->directional_vector[i][k] = d[k] / length;
            lights->directional_colour[i][k] = r.uniform(0.0f, 0.8f);
        }
    }
    for (std::uint32_t i = 0; i < c.points; ++i) {
        for (int k = 0; k < 3; ++k) {
            lights->point_position[i][k] = r.uniform(-6000.0f, 6000.0f);
            lights->point_colour[i][k] = r.uniform(0.0f, 2.0f);
        }
        lights->point_position[i][3] = r.uniform(500.0f, 9000.0f);
    }
}

std::vector<Vertex> vertices(std::uint32_t n, Rng& r) {
    std::vector<Vertex> v(n);
    for (Vertex& x : v) {
        for (int k = 0; k < 3; ++k) {
            x.position[k] = r.uniform(-400.0f, 400.0f);
            x.normal[k] = r.uniform(-1.0f, 1.0f);
        }
        const float n2 = std::sqrt(x.normal[0] * x.normal[0] + x.normal[1] * x.normal[1] + x.normal[2] * x.normal[2]);
        for (int k = 0; k < 3; ++k)
            x.normal[k] /= n2 > 0 ? n2 : 1.0f;
        for (int k = 0; k < 4; ++k)
            x.colour[k] = static_cast<std::uint8_t>(r.next());
        for (int k = 0; k < 2; ++k) {
            x.uv0[k] = r.uniform(-4.0f, 4.0f);
            x.uv1[k] = r.uniform(-4.0f, 4.0f);
        }
    }
    return v;
}

struct Device11 {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11GeometryShader> so;
    ComPtr<ID3D11InputLayout> layout;

    bool create(const std::vector<char>& cso) {
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                     &device, nullptr, &context)))
            return false;
        static const D3D11_INPUT_ELEMENT_DESC inputs[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 28, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT, 0, 36, D3D11_INPUT_PER_VERTEX_DATA, 0},
        };
        static const D3D11_SO_DECLARATION_ENTRY outputs[] = {
            {0, "SV_Position", 0, 0, 4, 0}, {0, "COLOR", 0, 0, 4, 0},    {0, "TEXCOORD", 0, 0, 2, 0},
            {0, "TEXCOORD", 1, 0, 2, 0},    {0, "TEXCOORD", 2, 0, 2, 0}, {0, "TEXCOORD", 3, 0, 1, 0},
        };
        const UINT stride = kOutputs * 4;
        return SUCCEEDED(device->CreateVertexShader(cso.data(), cso.size(), nullptr, &vs)) &&
               SUCCEEDED(device->CreateInputLayout(inputs, 5, cso.data(), cso.size(), &layout)) &&
               SUCCEEDED(device->CreateGeometryShaderWithStreamOutput(cso.data(), cso.size(), outputs, 6, &stride, 1,
                                                                      D3D11_SO_NO_RASTERIZED_STREAM, nullptr, &so));
    }

    bool run(const std::vector<Vertex>& in, const Lights& lights, const Draw& draw, std::vector<float>* out) {
        const UINT n = static_cast<UINT>(in.size());
        auto buffer = [&](UINT bytes, UINT bind, D3D11_USAGE usage, UINT cpu, const void* data, ComPtr<ID3D11Buffer>* b) {
            D3D11_BUFFER_DESC d{bytes, usage, bind, cpu, 0, 0};
            D3D11_SUBRESOURCE_DATA s{data, 0, 0};
            return SUCCEEDED(device->CreateBuffer(&d, data ? &s : nullptr, &*b));
        };
        ComPtr<ID3D11Buffer> vb, cb1, cb2, target, staging;
        if (!buffer(n * sizeof(Vertex), D3D11_BIND_VERTEX_BUFFER, D3D11_USAGE_IMMUTABLE, 0, in.data(), &vb) ||
            !buffer(sizeof(Lights), D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_IMMUTABLE, 0, &lights, &cb1) ||
            !buffer(sizeof(Draw), D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_IMMUTABLE, 0, &draw, &cb2) ||
            !buffer(n * kOutputs * 4, D3D11_BIND_STREAM_OUTPUT, D3D11_USAGE_DEFAULT, 0, nullptr, &target) ||
            !buffer(n * kOutputs * 4, 0, D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ, nullptr, &staging))
            return false;
        context->IASetInputLayout(layout.Get());
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
        ID3D11Buffer* vbs[1] = {vb.Get()};
        const UINT stride = sizeof(Vertex), offset = 0;
        context->IASetVertexBuffers(0, 1, vbs, &stride, &offset);
        context->VSSetShader(vs.Get(), nullptr, 0);
        ID3D11Buffer* cbs[2] = {cb1.Get(), cb2.Get()};
        context->VSSetConstantBuffers(1, 2, cbs);
        context->GSSetShader(so.Get(), nullptr, 0);
        ID3D11Buffer* targets[1] = {target.Get()};
        context->SOSetTargets(1, targets, &offset);
        context->Draw(n, 0);
        context->SOSetTargets(0, nullptr, nullptr);
        context->CopyResource(staging.Get(), target.Get());
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m)))
            return false;
        out->assign(static_cast<const float*>(m.pData), static_cast<const float*>(m.pData) + n * kOutputs);
        context->Unmap(staging.Get(), 0);
        return true;
    }
};

struct Device12 {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> pso;
    ComPtr<ID3D12CommandQueue> queue;

    bool create(const std::vector<char>& cso, std::string* why) {
        if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) {
            *why = "device";
            return false;
        }
        D3D12_ROOT_PARAMETER params[2] = {};
        for (int i = 0; i < 2; ++i) {
            params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
            params[i].Descriptor.ShaderRegister = static_cast<UINT>(i + 1);  // b1 the lights, b2 the draw
            params[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        }
        D3D12_ROOT_SIGNATURE_DESC rd{};
        rd.NumParameters = 2;
        rd.pParameters = params;
        rd.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT | D3D12_ROOT_SIGNATURE_FLAG_ALLOW_STREAM_OUTPUT;
        ComPtr<ID3DBlob> blob, errors;
        if (FAILED(D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)) ||
            FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)))) {
            *why = "root signature";
            return false;
        }
        static const D3D12_INPUT_ELEMENT_DESC inputs[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 28, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT, 0, 36, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        };
        static const D3D12_SO_DECLARATION_ENTRY outputs[] = {
            {0, "SV_Position", 0, 0, 4, 0}, {0, "COLOR", 0, 0, 4, 0},    {0, "TEXCOORD", 0, 0, 2, 0},
            {0, "TEXCOORD", 1, 0, 2, 0},    {0, "TEXCOORD", 2, 0, 2, 0}, {0, "TEXCOORD", 3, 0, 1, 0},
        };
        static const UINT stride = kOutputs * 4;
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
        pd.pRootSignature = root.Get();
        pd.VS = {cso.data(), cso.size()};
        pd.StreamOutput.pSODeclaration = outputs;
        pd.StreamOutput.NumEntries = 6;
        pd.StreamOutput.pBufferStrides = &stride;
        pd.StreamOutput.NumStrides = 1;
        pd.StreamOutput.RasterizedStream = D3D12_SO_NO_RASTERIZED_STREAM;
        pd.SampleMask = 0xFFFFFFFFu;
        pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pd.InputLayout = {inputs, 5};
        pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
        pd.SampleDesc.Count = 1;
        if (FAILED(device->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&pso)))) {
            *why = "pipeline state";
            return false;
        }
        D3D12_COMMAND_QUEUE_DESC qd{};
        if (FAILED(device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)))) {
            *why = "queue";
            return false;
        }
        return true;
    }

    bool run(const std::vector<Vertex>& in, const Lights& lights, const Draw& draw, std::vector<float>* out) {
        const UINT n = static_cast<UINT>(in.size());
        const UINT64 out_bytes = static_cast<UINT64>(n) * kOutputs * 4;
        auto buffer = [&](D3D12_HEAP_TYPE type, UINT64 bytes, D3D12_RESOURCE_STATES state, ComPtr<ID3D12Resource>* r) {
            D3D12_HEAP_PROPERTIES hp{};
            hp.Type = type;
            D3D12_RESOURCE_DESC d{};
            d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            d.Width = bytes;
            d.Height = 1;
            d.DepthOrArraySize = 1;
            d.MipLevels = 1;
            d.SampleDesc.Count = 1;
            d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            return SUCCEEDED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, state, nullptr, IID_PPV_ARGS(&*r)));
        };
        // One upload buffer: the vertices, then the two constant blocks (256-aligned), then 8 zero bytes for the counter.
        const UINT64 vb_bytes = static_cast<UINT64>(n) * sizeof(Vertex);
        const UINT64 cb1_at = (vb_bytes + 255) / 256 * 256, cb2_at = cb1_at + 512, zero_at = cb2_at + 512;
        ComPtr<ID3D12Resource> upload, target, counter, readback;
        if (!buffer(D3D12_HEAP_TYPE_UPLOAD, zero_at + 256, D3D12_RESOURCE_STATE_GENERIC_READ, &upload) ||
            !buffer(D3D12_HEAP_TYPE_DEFAULT, out_bytes, D3D12_RESOURCE_STATE_STREAM_OUT, &target) ||
            !buffer(D3D12_HEAP_TYPE_DEFAULT, 8, D3D12_RESOURCE_STATE_COPY_DEST, &counter) ||
            !buffer(D3D12_HEAP_TYPE_READBACK, out_bytes, D3D12_RESOURCE_STATE_COPY_DEST, &readback))
            return false;
        void* p = nullptr;
        if (FAILED(upload->Map(0, nullptr, &p)))
            return false;
        std::memset(p, 0, static_cast<std::size_t>(zero_at + 256));
        std::memcpy(p, in.data(), static_cast<std::size_t>(vb_bytes));
        std::memcpy(static_cast<char*>(p) + cb1_at, &lights, sizeof lights);
        std::memcpy(static_cast<char*>(p) + cb2_at, &draw, sizeof draw);
        upload->Unmap(0, nullptr);
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12GraphicsCommandList> list;
        if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))) ||
            FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), pso.Get(), IID_PPV_ARGS(&list))))
            return false;
        auto barrier = [&](ID3D12Resource* r, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
            D3D12_RESOURCE_BARRIER b{};
            b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition.pResource = r;
            b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            b.Transition.StateBefore = before;
            b.Transition.StateAfter = after;
            list->ResourceBarrier(1, &b);
        };
        list->CopyBufferRegion(counter.Get(), 0, upload.Get(), zero_at, 8);
        barrier(counter.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_STREAM_OUT);
        list->SetGraphicsRootSignature(root.Get());
        list->SetGraphicsRootConstantBufferView(0, upload->GetGPUVirtualAddress() + cb1_at);
        list->SetGraphicsRootConstantBufferView(1, upload->GetGPUVirtualAddress() + cb2_at);
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_POINTLIST);
        const D3D12_VERTEX_BUFFER_VIEW vbv{upload->GetGPUVirtualAddress(), static_cast<UINT>(vb_bytes), sizeof(Vertex)};
        list->IASetVertexBuffers(0, 1, &vbv);
        const D3D12_STREAM_OUTPUT_BUFFER_VIEW sov{target->GetGPUVirtualAddress(), out_bytes, counter->GetGPUVirtualAddress()};
        list->SOSetTargets(0, 1, &sov);
        const D3D12_VIEWPORT viewport{0, 0, 1, 1, 0, 1};
        const D3D12_RECT scissor{0, 0, 1, 1};
        list->RSSetViewports(1, &viewport);
        list->RSSetScissorRects(1, &scissor);
        list->DrawInstanced(n, 1, 0, 0);
        barrier(target.Get(), D3D12_RESOURCE_STATE_STREAM_OUT, D3D12_RESOURCE_STATE_COPY_SOURCE);
        list->CopyBufferRegion(readback.Get(), 0, target.Get(), 0, out_bytes);
        if (FAILED(list->Close()))
            return false;
        ID3D12CommandList* lists[1] = {list.Get()};
        queue->ExecuteCommandLists(1, lists);
        ComPtr<ID3D12Fence> fence;
        if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))) || FAILED(queue->Signal(fence.Get(), 1)))
            return false;
        HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        fence->SetEventOnCompletion(1, event);
        WaitForSingleObject(event, 10000);
        CloseHandle(event);
        if (fence->GetCompletedValue() != 1 || FAILED(readback->Map(0, nullptr, &p)))
            return false;
        out->assign(static_cast<const float*>(p), static_cast<const float*>(p) + n * kOutputs);
        readback->Unmap(0, nullptr);
        return true;
    }
};

std::uint32_t bits(float f) { std::uint32_t u; std::memcpy(&u, &f, 4); return u; }

}  // namespace

int main(int argc, char** argv) {
    const std::string dir = argc > 1 ? argv[1] : ".";
    const std::uint32_t n = argc > 2 ? static_cast<std::uint32_t>(std::stoul(argv[2])) : 65536u;
    const std::string subject = argc > 3 ? argv[3] : "vsmesh";  // vsmesh: VSMesh itself; vsstages: vs_stages.hlsl
    const std::vector<char> cso11 = read_file(dir + "/" + subject + "_11.cso"), cso12 = read_file(dir + "/" + subject + "_12.cso");
    if (cso11.empty() || cso12.empty()) {
        std::fprintf(stderr, "vs_parity: missing %s_11.cso / %s_12.cso in %s\n", subject.c_str(), subject.c_str(), dir.c_str());
        return 2;
    }
    Device11 d11;
    Device12 d12;
    std::string why;
    if (!d11.create(cso11)) {
        std::fprintf(stderr, "vs_parity: Direct3D 11 setup failed\n");
        return 2;
    }
    if (!d12.create(cso12, &why)) {
        std::fprintf(stderr, "vs_parity: Direct3D 12 setup failed (%s)\n", why.c_str());
        return 2;
    }
    const Case cases[] = {
        {"P, identity uv, rigid", 1, false, true, 0, 0, 0},
        {"P M, uv transform, uv set 1", 3, true, true, 0, 0, 1},
        {"L X, 2 directional, rigid", 12, false, true, 2, 0, 0},
        {"L X, 2 directional, scaled world", 12, false, false, 2, 0, 0},
        {"L X, 3 points, rigid", 12, false, true, 0, 3, 0},
        {"P M L X combined, 2 directional + 2 points, scaled", 31, false, false, 2, 2, 0},
        {"M L X, 4 directional + 8 points, scaled, uv transform", 14, true, false, 4, 8, 0},
    };
    int status = 0;
    Rng r;
    std::printf("%s, %u vertices per case: vertices whose output differs between Direct3D 11 and Direct3D 12\n", subject.c_str(), n);
    for (const Case& c : cases) {
        Lights lights;
        Draw draw;
        fill(c, r, &lights, &draw);
        const std::vector<Vertex> in = vertices(n, r);
        std::vector<float> o11, o12;
        if (!d11.run(in, lights, draw, &o11) || !d12.run(in, lights, draw, &o12) || o11.size() != o12.size()) {
            std::printf("%s\tFAILED to run\n", c.name);
            status = 1;
            continue;
        }
        std::uint64_t differ[kOutputs] = {}, any = 0, nonzero = 0;
        std::uint32_t example = ~0u;
        int example_output = 0;
        for (std::uint32_t v = 0; v < n; ++v) {
            bool d = false;
            for (int k = 0; k < kOutputs; ++k) {
                nonzero += o12[v * kOutputs + k] != 0.0f;
                if (bits(o11[v * kOutputs + k]) != bits(o12[v * kOutputs + k])) {
                    ++differ[k];
                    if (!d && example == ~0u) {
                        example = v;
                        example_output = k;
                    }
                    d = true;
                }
            }
            any += d;
        }
        std::printf("%s\tvertices differing %llu\t(nonzero outputs %llu)", c.name, (unsigned long long)any,
                    (unsigned long long)nonzero);
        for (int k = 0; k < kOutputs; ++k)
            if (differ[k])
                std::printf("\t%s %llu", kOutputNames[k], (unsigned long long)differ[k]);
        std::printf("\n");
        if (subject != "vsmesh") {
            // vs_stages.hlsl: which CPU formula gives each API's quotient pos.w = pos.x / pos.z (pos.y: the sum)?
            std::uint64_t hit[2][4] = {};
            for (std::uint32_t v = 0; v < n; ++v) {
                const float x = o12[v * kOutputs + 0], sum = o12[v * kOutputs + 1], len = o12[v * kOutputs + 2];
                volatile float inverse = 1.0f / len;
                volatile float rsq = static_cast<float>(1.0 / std::sqrt(static_cast<double>(sum)));
                const float candidates[4] = {x / len, x * inverse, x * rsq,
                                             static_cast<float>(static_cast<double>(x) / std::sqrt(static_cast<double>(sum)))};
                for (int k = 0; k < 4; ++k) {
                    hit[0][k] += bits(o11[v * kOutputs + 3]) == bits(candidates[k]);
                    hit[1][k] += bits(o12[v * kOutputs + 3]) == bits(candidates[k]);
                }
            }
            for (int a = 0; a < 2; ++a)
                std::printf("#\t%s quotient equals: x / len %llu, x * (1 / len) %llu, x * float(1 / sqrt(sum)) %llu, "
                            "float(x / sqrt(sum)) in double %llu\n", a == 0 ? "d3d11" : "d3d12", (unsigned long long)hit[a][0],
                            (unsigned long long)hit[a][1], (unsigned long long)hit[a][2], (unsigned long long)hit[a][3]);
        }
        if (example != ~0u)
            std::printf("#\tfirst: vertex %u %s d3d11 %.9g (%08X) d3d12 %.9g (%08X)\n", example,
                        kOutputNames[example_output], o11[example * kOutputs + example_output],
                        bits(o11[example * kOutputs + example_output]), o12[example * kOutputs + example_output],
                        bits(o12[example * kOutputs + example_output]));
    }
    return status;
}
