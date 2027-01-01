// UEShaderCache - stable identity for D3D12 pipeline state descriptions
#include "pso_hash.h"
#include <cstddef>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace usc::psohash {

// Root signature pointer -> hash of its serialized blob.
static std::mutex g_rsMx;
static std::unordered_map<void*, uint64_t> g_rootSigHashes;

void RememberRootSignature(void* rs, const void* blob, size_t length) {
    uint64_t h = FNV1a64(blob, length);
    std::lock_guard<std::mutex> lk(g_rsMx);
    if (g_rootSigHashes.size() >= 65536) g_rootSigHashes.clear(); // pathological; keep bounded
    g_rootSigHashes[rs] = h;
}

// ------------------------------------------------------------------ hashing helpers
// D3D12_PIPELINE_STATE_FLAGS bit 0, ignored for identity. Microsoft's headers call it
// ..._FLAG_TOOL_DEBUG and MinGW's ..._FLAG_DEBUG, so neither name builds everywhere.
static constexpr UINT kToolDebugFlag = 0x1;

// Sub-object types newer than the MinGW / older SDK headers.
enum : int {
    SUBOBJ_DEPTH_STENCIL2 = 26, SUBOBJ_RASTERIZER1 = 27, SUBOBJ_RASTERIZER2 = 28,
    SUBOBJ_SERIALIZED_ROOT_SIGNATURE = 29, // { const void*, SIZE_T }, same layout as shader bytecode
};
// Sizes of the newer structs (bytes), see d3d12.h in the Agility SDK.
enum : size_t { SZ_DEPTH_STENCIL_DESC2 = 60, SZ_RASTERIZER_DESC1 = 44, SZ_RASTERIZER_DESC2 = 40 };

struct Hasher {
    uint64_t h = 1469598103934665603ULL;
    void bytes(const void* p, size_t n) { if (p && n) h = FNV1a64(p, n, h); }
    template <class T> void pod(const T& v) { bytes(&v, sizeof(T)); }
    void u32(uint32_t v) { pod(v); }
    void bytecode(const D3D12_SHADER_BYTECODE& bc) {
        u32((uint32_t)bc.BytecodeLength);
        if (bc.pShaderBytecode && bc.BytecodeLength) bytes(bc.pShaderBytecode, bc.BytecodeLength);
    }
    void rootSig(ID3D12RootSignature* rs) {
        uint64_t v = 0;
        if (rs) {
            std::lock_guard<std::mutex> lk(g_rsMx);
            auto it = g_rootSigHashes.find(rs);
            v = it != g_rootSigHashes.end() ? it->second : 0xDEAD0000ull;   // unknown -> still deterministic-ish; runtime validates
        }
        pod(v);
    }
    void inputLayout(const D3D12_INPUT_LAYOUT_DESC& il) {
        u32(il.NumElements);
        for (UINT i = 0; i < il.NumElements && il.pInputElementDescs; i++) {
            const auto& e = il.pInputElementDescs[i];
            if (e.SemanticName) bytes(e.SemanticName, strlen(e.SemanticName));
            u32(e.SemanticIndex); u32(e.Format); u32(e.InputSlot); u32(e.AlignedByteOffset);
            u32(e.InputSlotClass); u32(e.InstanceDataStepRate);
        }
    }
    void streamOutput(const D3D12_STREAM_OUTPUT_DESC& so) {
        u32(so.NumEntries); u32(so.NumStrides); u32(so.RasterizedStream);
        for (UINT i = 0; i < so.NumEntries && so.pSODeclaration; i++) {
            const auto& d = so.pSODeclaration[i];
            u32(d.Stream); if (d.SemanticName) bytes(d.SemanticName, strlen(d.SemanticName));
            u32(d.SemanticIndex); pod(d.StartComponent); pod(d.ComponentCount); pod(d.OutputSlot);
        }
        for (UINT i = 0; i < so.NumStrides && so.pBufferStrides; i++) u32(so.pBufferStrides[i]);
    }
    // The structs below contain compiler padding; zero it in a copy before hashing.
    void blend(const void* src) {
        uint8_t b[sizeof(D3D12_BLEND_DESC)]; memcpy(b, src, sizeof(b));
        for (int i = 0; i < 8; i++) // 3 bytes after each UINT8 RenderTargetWriteMask
            memset(b + offsetof(D3D12_BLEND_DESC, RenderTarget) + i * sizeof(D3D12_RENDER_TARGET_BLEND_DESC)
                     + offsetof(D3D12_RENDER_TARGET_BLEND_DESC, RenderTargetWriteMask) + 1, 0, 3);
        bytes(b, sizeof(b));
    }
    template <class T> void depthStencil(const void* src) { // T = DESC or DESC1
        uint8_t b[sizeof(T)]; memcpy(b, src, sizeof(b));
        memset(b + offsetof(T, StencilWriteMask) + 1, 0, 2);
        bytes(b, sizeof(b));
    }
    void depthStencil2(const void* src) { // masks live inside each face; see SZ_DEPTH_STENCIL_DESC2
        uint8_t b[SZ_DEPTH_STENCIL_DESC2]; memcpy(b, src, sizeof(b));
        memset(b + 34, 0, 2); memset(b + 54, 0, 2);
        bytes(b, sizeof(b));
    }
    void renderTargets(const DXGI_FORMAT* formats, UINT used) {
        DXGI_FORMAT f[8] = {};
        for (UINT i = 0; i < 8 && i < used; i++) f[i] = formats[i];
        bytes(f, sizeof(f));
    }
    void viewInstancing(const D3D12_VIEW_INSTANCING_DESC& vi) {
        u32(vi.ViewInstanceCount); u32(vi.Flags);
        for (UINT i = 0; i < vi.ViewInstanceCount && vi.pViewInstanceLocations; i++) pod(vi.pViewInstanceLocations[i]);
    }
};

uint64_t HashGraphics(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d) {
    Hasher H; H.u32('G');
    H.rootSig(d.pRootSignature);
    H.bytecode(d.VS); H.bytecode(d.PS); H.bytecode(d.DS); H.bytecode(d.HS); H.bytecode(d.GS);
    H.streamOutput(d.StreamOutput);
    H.blend(&d.BlendState); H.u32(d.SampleMask); H.pod(d.RasterizerState);
    H.depthStencil<D3D12_DEPTH_STENCIL_DESC>(&d.DepthStencilState);
    H.inputLayout(d.InputLayout);
    H.u32(d.IBStripCutValue); H.u32(d.PrimitiveTopologyType);
    H.u32(d.NumRenderTargets); H.renderTargets(d.RTVFormats, d.NumRenderTargets); H.u32(d.DSVFormat);
    H.pod(d.SampleDesc); H.u32(d.NodeMask); H.u32(d.Flags & ~kToolDebugFlag);
    return H.h;
}

uint64_t HashCompute(const D3D12_COMPUTE_PIPELINE_STATE_DESC& d) {
    Hasher H; H.u32('C');
    H.rootSig(d.pRootSignature);
    H.bytecode(d.CS); H.u32(d.NodeMask); H.u32(d.Flags & ~kToolDebugFlag);
    return H.h;
}

uint64_t HashStream(const D3D12_PIPELINE_STATE_STREAM_DESC& sd) {
    Hasher H; H.u32('S');
    const uint8_t* p   = (const uint8_t*)sd.pPipelineStateSubobjectStream;
    const uint8_t* end = p + sd.SizeInBytes;
    const size_t ptrAlign = sizeof(void*);
    auto alignUp = [](size_t v, size_t a) { return (v + a - 1) & ~(a - 1); };

    while (p + sizeof(UINT) <= end) {
        UINT type = *(const UINT*)p;
        size_t dataSize = 0, dataAlign = 4;
        switch ((int)type) {
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE: dataSize = sizeof(void*); dataAlign = ptrAlign; break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS: case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS:
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DS: case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_HS:
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_GS: case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS:
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS: case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS:
            dataSize = sizeof(D3D12_SHADER_BYTECODE); dataAlign = ptrAlign; break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_STREAM_OUTPUT: dataSize = sizeof(D3D12_STREAM_OUTPUT_DESC); dataAlign = ptrAlign; break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND: dataSize = sizeof(D3D12_BLEND_DESC); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK: dataSize = sizeof(UINT); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER: dataSize = sizeof(D3D12_RASTERIZER_DESC); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL: dataSize = sizeof(D3D12_DEPTH_STENCIL_DESC); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT: dataSize = sizeof(D3D12_INPUT_LAYOUT_DESC); dataAlign = ptrAlign; break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_IB_STRIP_CUT_VALUE: dataSize = sizeof(UINT); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY: dataSize = sizeof(UINT); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS: dataSize = sizeof(D3D12_RT_FORMAT_ARRAY); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT: dataSize = sizeof(DXGI_FORMAT); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC: dataSize = sizeof(DXGI_SAMPLE_DESC); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_NODE_MASK: dataSize = sizeof(UINT); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO: dataSize = sizeof(D3D12_CACHED_PIPELINE_STATE); dataAlign = ptrAlign; break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_FLAGS: dataSize = sizeof(UINT); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL1: dataSize = sizeof(D3D12_DEPTH_STENCIL_DESC1); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VIEW_INSTANCING: dataSize = sizeof(D3D12_VIEW_INSTANCING_DESC); dataAlign = ptrAlign; break;
        case SUBOBJ_DEPTH_STENCIL2: dataSize = SZ_DEPTH_STENCIL_DESC2; break;
        case SUBOBJ_RASTERIZER1:    dataSize = SZ_RASTERIZER_DESC1; break;
        case SUBOBJ_RASTERIZER2:    dataSize = SZ_RASTERIZER_DESC2; break;
        case SUBOBJ_SERIALIZED_ROOT_SIGNATURE: dataSize = sizeof(D3D12_SHADER_BYTECODE); dataAlign = ptrAlign; break;
        default:
            LOGV("D3D12: unknown PSO stream subobject type %u - not caching", type);
            return 0;
        }
        const uint8_t* data = p + alignUp(sizeof(UINT), dataAlign);
        size_t total = alignUp((data - p) + dataSize, ptrAlign);
        if (p + total > end) return 0;

        H.u32(type);
        switch ((int)type) {
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE: H.rootSig(*(ID3D12RootSignature* const*)data); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS:
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS: case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS:
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DS: case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_HS:
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_GS: case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS:
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS:
        case SUBOBJ_SERIALIZED_ROOT_SIGNATURE:
            H.bytecode(*(const D3D12_SHADER_BYTECODE*)data); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_STREAM_OUTPUT: H.streamOutput(*(const D3D12_STREAM_OUTPUT_DESC*)data); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT:  H.inputLayout(*(const D3D12_INPUT_LAYOUT_DESC*)data); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VIEW_INSTANCING: H.viewInstancing(*(const D3D12_VIEW_INSTANCING_DESC*)data); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO: break; // driver blob, not part of identity
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_FLAGS: H.u32(*(const UINT*)data & ~kToolDebugFlag); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND: H.blend(data); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL: H.depthStencil<D3D12_DEPTH_STENCIL_DESC>(data); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL1: H.depthStencil<D3D12_DEPTH_STENCIL_DESC1>(data); break;
        case SUBOBJ_DEPTH_STENCIL2: H.depthStencil2(data); break;
        case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS: {
            const auto* rt = (const D3D12_RT_FORMAT_ARRAY*)data;
            H.renderTargets(rt->RTFormats, rt->NumRenderTargets); H.u32(rt->NumRenderTargets);
            break;
        }
        default: H.bytes(data, dataSize); break;
        }
        p += total;
    }
    return H.h;
}

} // namespace usc::psohash
