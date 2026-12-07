// Op parity probe (W5, docs/visibility-layer/W5_NOTES.md 6): runs op_parity.hlsl's operations on the same GPU through
// Direct3D 11 (FXC DXBC, op_parity_11.cso) and Direct3D 12 (DXC DXIL, op_parity_12.cso) over the same inputs, and
// reports per operation how many results are bit-equal between the two, and against the correctly rounded result
// where one exists. Headless (no window), one small dispatch per operation; exit 0 when both APIs ran.
//
//   op_parity.exe [<directory of the .cso files>] [count]

#define NOMINMAX
#include <d3d11_1.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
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

std::uint32_t bits(float f) { std::uint32_t u; std::memcpy(&u, &f, 4); return u; }
float from_bits(std::uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; }

// Distance in units in the last place (same-sign ordering of the bit patterns).
std::int64_t ulp(float x, float y) {
    if (std::isnan(x) || std::isnan(y))
        return (std::isnan(x) && std::isnan(y)) ? 0 : (1ll << 40);
    auto key = [](float f) -> std::int64_t {
        const std::int32_t i = static_cast<std::int32_t>(bits(f));
        return i < 0 ? -static_cast<std::int64_t>(i & 0x7FFFFFFF) : static_cast<std::int64_t>(i);
    };
    return std::llabs(key(x) - key(y));
}

struct Rng {
    std::uint64_t s = 0x9E3779B97F4A7C15ull;
    std::uint32_t next() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return static_cast<std::uint32_t>(s >> 11); }
    float uniform(float lo, float hi) { return lo + (hi - lo) * (next() / 4294967296.0f); }
    float wide() {  // random sign, exponent 2^-20 .. 2^20, random mantissa
        const std::uint32_t e = 127 - 20 + next() % 41;
        return from_bits(((next() & 1u) << 31) | (e << 23) | (next() & 0x7FFFFFu));
    }
};

constexpr std::uint32_t kOps = 17;
const char* kNames[kOps] = {"a / b", "sqrt(|a|)", "sin(a)", "cos(a)", "length(a, b, a/2)", "fog factor", "a * b + b",
                            "dot 4 (precise)", "dot 3 (precise)", "dot 2 (precise)", "length (native)", "SLENGTH", "mul(float4x4, v)", "dot 4 native", "dot 3 native", "dot 2 native", "a.b written out, not precise"};

std::vector<float> inputs(std::uint32_t op, std::uint32_t n) {
    Rng r;
    r.s += op * 0x1234567ull;
    std::vector<float> v(2u * n);
    for (std::uint32_t i = 0; i < n; ++i) {
        float a = 0, b = 1;
        switch (op) {
        case 0: a = r.wide(); b = r.wide(); break;
        case 1: a = r.wide(); break;
        case 2: case 3: a = (i & 1u) ? r.uniform(-8.0f, 8.0f) : r.uniform(-1000.0f, 1000.0f); break;
        case 4: a = r.uniform(-1000.0f, 1000.0f); b = r.uniform(-1000.0f, 1000.0f); break;
        case 5: a = r.uniform(0.0f, 30000.0f); b = r.uniform(0.0f, 30000.0f); break;
        default: a = r.wide(); b = r.wide(); break;
        }
        v[2 * i] = a;
        v[2 * i + 1] = b;
    }
    return v;
}

// The correctly rounded result where the operation has one (IEEE division, square root; the unfused multiply-add).
bool reference(std::uint32_t op, float a, float b, float* out) {
    switch (op) {
    case 0: *out = static_cast<float>(static_cast<double>(a) / static_cast<double>(b)); return true;
    case 1: *out = static_cast<float>(std::sqrt(static_cast<double>(std::fabs(a)))); return true;
    case 6: { volatile float p = a * b; *out = p + b; return true; }
    default: return false;
    }
}

bool run11(const std::vector<char>& cso, std::uint32_t op, const std::vector<float>& in, std::vector<float>* out) {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device,
                                 nullptr, &context)))
        return false;
    ComPtr<ID3D11ComputeShader> cs;
    if (FAILED(device->CreateComputeShader(cso.data(), cso.size(), nullptr, &cs)))
        return false;
    const std::uint32_t n = static_cast<std::uint32_t>(in.size() / 2);
    auto raw = [&](UINT bytes, const void* data, ComPtr<ID3D11Buffer>* buffer, ComPtr<ID3D11UnorderedAccessView>* uav) {
        D3D11_BUFFER_DESC d{};
        d.ByteWidth = bytes;
        d.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
        D3D11_SUBRESOURCE_DATA s{data, 0, 0};
        if (FAILED(device->CreateBuffer(&d, data ? &s : nullptr, &*buffer)))
            return false;
        D3D11_UNORDERED_ACCESS_VIEW_DESC u{};
        u.Format = DXGI_FORMAT_R32_TYPELESS;
        u.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        u.Buffer.NumElements = bytes / 4;
        u.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
        return SUCCEEDED(device->CreateUnorderedAccessView(buffer->Get(), &u, &*uav));
    };
    ComPtr<ID3D11Buffer> bin, bout, cb, staging;
    ComPtr<ID3D11UnorderedAccessView> uin, uout;
    if (!raw(n * 8u, in.data(), &bin, &uin) || !raw(n * 4u, nullptr, &bout, &uout))
        return false;
    const std::uint32_t root[4] = {op, n, 0, 0};
    D3D11_BUFFER_DESC cd{16, D3D11_USAGE_IMMUTABLE, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    D3D11_SUBRESOURCE_DATA cs_data{root, 0, 0};
    if (FAILED(device->CreateBuffer(&cd, &cs_data, &cb)))
        return false;
    D3D11_BUFFER_DESC sd{n * 4u, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0};
    if (FAILED(device->CreateBuffer(&sd, nullptr, &staging)))
        return false;
    context->CSSetShader(cs.Get(), nullptr, 0);
    ID3D11UnorderedAccessView* uavs[2] = {uin.Get(), uout.Get()};
    context->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
    ID3D11Buffer* cbs[1] = {cb.Get()};
    context->CSSetConstantBuffers(0, 1, cbs);
    context->Dispatch((n + 63) / 64, 1, 1);
    context->CopyResource(staging.Get(), bout.Get());
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m)))
        return false;
    out->assign(static_cast<const float*>(m.pData), static_cast<const float*>(m.pData) + n);
    context->Unmap(staging.Get(), 0);
    return true;
}

bool run12(const std::vector<char>& cso, std::uint32_t op, const std::vector<float>& in, std::vector<float>* out) {
    ComPtr<ID3D12Device> device;
    if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))))
        return false;
    ComPtr<ID3D12RootSignature> root_signature;
    if (FAILED(device->CreateRootSignature(0, cso.data(), cso.size(), IID_PPV_ARGS(&root_signature))))
        return false;
    D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
    pd.pRootSignature = root_signature.Get();
    pd.CS = {cso.data(), cso.size()};
    ComPtr<ID3D12PipelineState> pso;
    if (FAILED(device->CreateComputePipelineState(&pd, IID_PPV_ARGS(&pso))))
        return false;
    const std::uint32_t n = static_cast<std::uint32_t>(in.size() / 2);
    auto buffer = [&](D3D12_HEAP_TYPE type, UINT64 bytes, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state,
                      ComPtr<ID3D12Resource>* r) {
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
        d.Flags = flags;
        return SUCCEEDED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, state, nullptr, IID_PPV_ARGS(&*r)));
    };
    ComPtr<ID3D12Resource> upload, bin, bout, readback;
    if (!buffer(D3D12_HEAP_TYPE_UPLOAD, n * 8u, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ, &upload) ||
        !buffer(D3D12_HEAP_TYPE_DEFAULT, n * 8u, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON, &bin) ||
        !buffer(D3D12_HEAP_TYPE_DEFAULT, n * 4u, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON, &bout) ||
        !buffer(D3D12_HEAP_TYPE_READBACK, n * 4u, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST, &readback))
        return false;
    void* p = nullptr;
    if (FAILED(upload->Map(0, nullptr, &p)))
        return false;
    std::memcpy(p, in.data(), n * 8u);
    upload->Unmap(0, nullptr);
    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    if (FAILED(device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue))) ||
        FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))) ||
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
    barrier(bin.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    list->CopyBufferRegion(bin.Get(), 0, upload.Get(), 0, n * 8u);
    barrier(bin.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    barrier(bout.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    list->SetComputeRootSignature(root_signature.Get());
    const std::uint32_t root[4] = {op, n, 0, 0};
    list->SetComputeRoot32BitConstants(0, 4, root, 0);
    list->SetComputeRootUnorderedAccessView(1, bin->GetGPUVirtualAddress());
    list->SetComputeRootUnorderedAccessView(2, bout->GetGPUVirtualAddress());
    list->Dispatch((n + 63) / 64, 1, 1);
    barrier(bout.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->CopyBufferRegion(readback.Get(), 0, bout.Get(), 0, n * 4u);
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
    out->assign(static_cast<const float*>(p), static_cast<const float*>(p) + n);
    readback->Unmap(0, nullptr);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    const std::string dir = argc > 1 ? argv[1] : ".";
    const std::uint32_t n = argc > 2 ? static_cast<std::uint32_t>(std::stoul(argv[2])) : (1u << 20);
    const std::vector<char> cso11 = read_file(dir + "/op_parity_11.cso"), cso12 = read_file(dir + "/op_parity_12.cso");
    if (cso11.empty() || cso12.empty()) {
        std::fprintf(stderr, "op_parity: missing op_parity_11.cso / op_parity_12.cso in %s\n", dir.c_str());
        return 2;
    }
    std::printf("op\tname\tcount\tdx11_eq_dx12\tmax_ulp_11_12\tdx12_eq_ref\tdx11_eq_ref\tmax_ulp_12_ref\tmax_ulp_11_ref\n");
    int status = 0;
    for (std::uint32_t op = 0; op < kOps; ++op) {
        const std::vector<float> in = inputs(op, n);
        std::vector<float> r11, r12;
        if (!run11(cso11, op, in, &r11) || !run12(cso12, op, in, &r12)) {
            std::printf("%u\t%s\tFAILED to run\n", op, kNames[op]);
            status = 1;
            continue;
        }
        std::uint64_t eq = 0, eq12 = 0, eq11 = 0, refs = 0;
        std::int64_t max_d = 0, max12 = 0, max11 = 0;
        std::uint32_t example = ~0u;
        for (std::uint32_t i = 0; i < n; ++i) {
            if (bits(r11[i]) == bits(r12[i]))
                ++eq;
            else if (example == ~0u)
                example = i;
            max_d = std::max(max_d, ulp(r11[i], r12[i]));
            float ref = 0;
            if (reference(op, in[2 * i], in[2 * i + 1], &ref)) {
                ++refs;
                eq12 += bits(r12[i]) == bits(ref);
                eq11 += bits(r11[i]) == bits(ref);
                max12 = std::max(max12, ulp(r12[i], ref));
                max11 = std::max(max11, ulp(r11[i], ref));
            }
        }
        if (refs)
            std::printf("%u\t%s\t%u\t%llu\t%lld\t%llu\t%llu\t%lld\t%lld\n", op, kNames[op], n, (unsigned long long)eq,
                        (long long)max_d, (unsigned long long)eq12, (unsigned long long)eq11, (long long)max12,
                        (long long)max11);
        else
            std::printf("%u\t%s\t%u\t%llu\t%lld\t-\t-\t-\t-\n", op, kNames[op], n, (unsigned long long)eq, (long long)max_d);
        if (example != ~0u)
            std::printf("#\t%s first difference: a %.9g b %.9g -> dx11 %.9g (%08X) dx12 %.9g (%08X)\n", kNames[op],
                        in[2 * example], in[2 * example + 1], r11[example], bits(r11[example]), r12[example],
                        bits(r12[example]));
    }
    return status;
}
