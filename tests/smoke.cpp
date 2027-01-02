// End-to-end smoke test: a tiny "game" that loads UEShaderCache.asi and creates PSOs.
// Usage: smoke.exe <path-to-asi> [padding-byte] [linger|terminate]
//   linger:    wait before exiting, so a periodic save can run
//   terminate: quit with TerminateProcess, as Unreal games usually do
//   launcher:  only start native\\game.exe and quit, like a game launcher
// Run twice: the second run should be all cache hits, even with a different padding byte.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <cstdio>
#include <cstring>
#include <cstddef>
#include <cstdlib>
#include <vector>

#define CHECK(x) do { HRESULT hr_ = (x); if (FAILED(hr_)) { printf("FAIL line %d: 0x%08lx\n", __LINE__, (unsigned long)hr_); return 1; } } while (0)

// DEPTH_STENCIL2 is newer than MinGW's headers (layout from Microsoft's d3d12.h).
struct StencilFace1 { D3D12_STENCIL_OP fail, depthFail, pass; D3D12_COMPARISON_FUNC func; UINT8 readMask, writeMask; };
struct DepthStencil2 { BOOL depth; D3D12_DEPTH_WRITE_MASK writeMask; D3D12_COMPARISON_FUNC func; BOOL stencil; StencilFace1 front, back; BOOL bounds; };
static_assert(sizeof(DepthStencil2) == 60, "layout");

typedef HRESULT (WINAPI* CompileFn)(const void*, SIZE_T, const char*, const D3D_SHADER_MACRO*, ID3DInclude*, const char*, const char*, UINT, UINT, ID3DBlob**, ID3DBlob**);
static CompileFn g_compile;

static ID3DBlob* Compile(const char* src, const char* target) {
    ID3DBlob *out = nullptr, *err = nullptr;
    if (FAILED(g_compile(src, strlen(src), nullptr, nullptr, nullptr, "main", target, 0, 0, &out, &err))) {
        printf("shader error: %s\n", err ? (const char*)err->GetBufferPointer() : "?");
        ExitProcess(2);
    }
    return out;
}

static ID3D12Device* g_dev;
static D3D12_COMPUTE_PIPELINE_STATE_DESC g_shared;
static volatile LONG g_threadFail;
static DWORD WINAPI SamePso(LPVOID) {
    for (int i = 0; i < 50; i++) {
        ID3D12PipelineState* p = nullptr;
        if (FAILED(g_dev->CreateComputePipelineState(&g_shared, __uuidof(ID3D12PipelineState), (void**)&p))) InterlockedIncrement(&g_threadFail);
        else p->Release();
    }
    return 0;
}

int main(int argc, char** argv) {
    if (argc < 2 || !LoadLibraryA(argv[1])) { printf("cannot load plugin (err %lu)\n", GetLastError()); return 1; }

    if (argc > 3 && !strcmp(argv[3], "launcher")) {
        STARTUPINFOA si{}; si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        char cmd[] = "\"native\\game.exe\" UEShaderCache.asi 0 --token=SECRET";
        if (!CreateProcessA(nullptr, cmd, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return 1;
        WaitForSingleObject(pi.hProcess, INFINITE);
        ExitProcess(0);
    }

    g_compile = (CompileFn)GetProcAddress(LoadLibraryA("d3dcompiler_47.dll"), "D3DCompile");
    HMODULE d3d12 = LoadLibraryA("d3d12.dll");
    auto create = (PFN_D3D12_CREATE_DEVICE)GetProcAddress(d3d12, "D3D12CreateDevice");
    auto serialize = (PFN_D3D12_SERIALIZE_ROOT_SIGNATURE)GetProcAddress(d3d12, "D3D12SerializeRootSignature");
    CHECK(create(nullptr, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), (void**)&g_dev));

    D3D12_ROOT_SIGNATURE_DESC rsd{};
    rsd.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    ID3DBlob *rsBlob = nullptr, *rsErr = nullptr;
    CHECK(serialize(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &rsBlob, &rsErr));
    ID3D12RootSignature* rs = nullptr;
    CHECK(g_dev->CreateRootSignature(0, rsBlob->GetBufferPointer(), rsBlob->GetBufferSize(), __uuidof(ID3D12RootSignature), (void**)&rs));

    // compute PSOs
    for (int i = 1; i <= 3; i++) {
        char src[128];
        snprintf(src, sizeof(src), "[numthreads(%d,1,1)] void main() {}", i);
        ID3DBlob* cs = Compile(src, "cs_5_0");
        D3D12_COMPUTE_PIPELINE_STATE_DESC d{};
        d.pRootSignature = rs; d.CS = { cs->GetBufferPointer(), cs->GetBufferSize() };
        ID3D12PipelineState* p = nullptr;
        CHECK(g_dev->CreateComputePipelineState(&d, __uuidof(ID3D12PipelineState), (void**)&p));
        p->Release();
    }

    // graphics PSO
    ID3DBlob* vs = Compile("float4 main(uint i : SV_VertexID) : SV_Position { return float4(i, 0, 0, 1); }", "vs_5_0");
    ID3DBlob* ps = Compile("float4 main() : SV_Target { return 1; }", "ps_5_0");
    D3D12_GRAPHICS_PIPELINE_STATE_DESC g;
    memset(&g, 0, sizeof(g));
    // Applications need not zero struct padding: fill it with whatever the caller asks for.
    const int pad = argc > 2 ? atoi(argv[2]) : 0;
    for (auto& rt : g.BlendState.RenderTarget)
        memset((char*)&rt + offsetof(D3D12_RENDER_TARGET_BLEND_DESC, RenderTargetWriteMask) + 1, pad, 3);
    memset((char*)&g.DepthStencilState + offsetof(D3D12_DEPTH_STENCIL_DESC, StencilWriteMask) + 1, pad, 2);
    g.pRootSignature = rs;
    g.VS = { vs->GetBufferPointer(), vs->GetBufferSize() };
    g.PS = { ps->GetBufferPointer(), ps->GetBufferSize() };
    g.BlendState.RenderTarget[0].RenderTargetWriteMask = 0xF;
    g.SampleMask = 0xFFFFFFFF;
    g.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    g.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    g.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    g.NumRenderTargets = 1; g.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM; g.SampleDesc.Count = 1;
    ID3D12PipelineState* gp = nullptr;
    CHECK(g_dev->CreateGraphicsPipelineState(&g, __uuidof(ID3D12PipelineState), (void**)&gp));
    gp->Release();

    // stream PSO (ID3D12Device2)
    ID3D12Device2* dev2 = nullptr;
    CHECK(g_dev->QueryInterface(__uuidof(ID3D12Device2), (void**)&dev2));
    ID3DBlob* cs4 = Compile("[numthreads(4,1,1)] void main() {}", "cs_5_0");
    struct alignas(void*) SubRS { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type; ID3D12RootSignature* v; };
    struct alignas(void*) SubCS { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type; D3D12_SHADER_BYTECODE v; };
    struct { SubRS rs; SubCS cs; } stream{};
    stream.rs = { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE, rs };
    stream.cs = { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS, { cs4->GetBufferPointer(), cs4->GetBufferSize() } };
    D3D12_PIPELINE_STATE_STREAM_DESC sd = { sizeof(stream), &stream };
    ID3D12PipelineState* sp = nullptr;
    CHECK(dev2->CreatePipelineState(&sd, __uuidof(ID3D12PipelineState), (void**)&sp));
    sp->Release();

    // graphics stream PSO using DEPTH_STENCIL2
    struct alignas(void*) SubVS { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type; D3D12_SHADER_BYTECODE v; };
    struct alignas(void*) SubDS2 { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type; DepthStencil2 v; };
    struct alignas(void*) SubRT { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type; D3D12_RT_FORMAT_ARRAY v; };
    struct alignas(void*) SubTopo { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type; D3D12_PRIMITIVE_TOPOLOGY_TYPE v; };
    struct { SubRS rs; SubVS vs; SubVS ps; SubDS2 ds; SubRT rt; SubTopo topo; } gs;
    memset(&gs, 0, sizeof(gs));
    gs.rs = { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE, rs };
    gs.vs = { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS, g.VS };
    gs.ps = { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS, g.PS };
    gs.ds.type = (D3D12_PIPELINE_STATE_SUBOBJECT_TYPE)26;
    gs.rt.type = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS;
    gs.rt.v.NumRenderTargets = 1; gs.rt.v.RTFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    gs.topo = { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY, D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE };
    D3D12_PIPELINE_STATE_STREAM_DESC gsd = { sizeof(gs), &gs };
    ID3D12PipelineState* gsp = nullptr;
    CHECK(dev2->CreatePipelineState(&gsd, __uuidof(ID3D12PipelineState), (void**)&gsp));
    gsp->Release();

    // many threads asking for the same PSO at once
    ID3DBlob* cs5 = Compile("[numthreads(5,1,1)] void main() {}", "cs_5_0");
    g_shared.pRootSignature = rs; g_shared.CS = { cs5->GetBufferPointer(), cs5->GetBufferSize() };
    HANDLE t[8];
    for (auto& h : t) h = CreateThread(nullptr, 0, SamePso, nullptr, 0, nullptr);
    WaitForMultipleObjects(8, t, TRUE, INFINITE);
    if (g_threadFail) { printf("FAIL: %ld threaded creations failed\n", g_threadFail); return 1; }

    printf("OK\n");
    fflush(stdout);
    const char* mode = argc > 3 ? argv[3] : "";
    if (!strcmp(mode, "linger")) Sleep(9000);
    if (!strcmp(mode, "terminate")) TerminateProcess(GetCurrentProcess(), 0);
    ExitProcess(0);
}
