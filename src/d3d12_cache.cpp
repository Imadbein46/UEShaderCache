// UEShaderCache - D3D12 persistent PSO cache via ID3D12PipelineLibrary
//
// How it works
// ------------
//  * D3D12CreateDevice is hooked so we learn about every ID3D12Device the game creates.
//  * The device vtable entries CreateGraphicsPipelineState / CreateComputePipelineState /
//    (ID3D12Device2) CreatePipelineState are hooked (they live in d3d12.dll code, so one hook
//    covers every device instance).
//  * Every PSO description is hashed (shader bytecode + fixed-function state). The hash becomes
//    the name of the PSO inside an ID3D12PipelineLibrary.
//  * On a cache HIT the driver deserialises the pre-compiled PSO in microseconds instead of
//    compiling it (tens/hundreds of ms) -> no hitch.
//  * On a MISS we call the original Create* and Store the result in the library.
//  * The library is serialised to <CacheDir>\<exe>_d3d12_<vendor>_<device>.pipelinelib on a
//    timer (preferably while no PSOs are being created), on ExitProcess/TerminateProcess
//    and when the plugin detaches.
//
// The D3D12 runtime validates the stored description against the requested one, and it also
// validates driver/adapter version, so a stale or colliding entry simply results in a miss.

#include "d3d12_cache.h"
#include "pso_hash.h"
#include <d3d12.h>
#include <dxgi1_4.h>
#include <MinHook.h>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <iterator>
#include <atomic>
#include <memory>
#include <chrono>

#ifndef D3D12_ERROR_DRIVER_VERSION_MISMATCH
#define D3D12_ERROR_DRIVER_VERSION_MISMATCH ((HRESULT)0x887E0002L)
#endif
#ifndef D3D12_ERROR_ADAPTER_NOT_FOUND
#define D3D12_ERROR_ADAPTER_NOT_FOUND ((HRESULT)0x887E0001L)
#endif

namespace usc::d3d12 {

// ------------------------------------------------------------------ vtable indices
// ID3D12Device (IUnknown 0-2, ID3D12Object 3-6)
enum : size_t {
    VT_Device_CreateGraphicsPipelineState = 10,
    VT_Device_CreateComputePipelineState  = 11,
    VT_Device_CreateRootSignature         = 16,
    VT_Device_GetAdapterLuid              = 43,
    VT_Device1_CreatePipelineLibrary      = 44,
    VT_Device2_CreatePipelineState        = 47,
};

// ------------------------------------------------------------------ globals
typedef HRESULT (WINAPI* PFN_D3D12CreateDevice_t)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);
typedef HRESULT (STDMETHODCALLTYPE* PFN_CreateGraphicsPSO)(ID3D12Device*, const D3D12_GRAPHICS_PIPELINE_STATE_DESC*, REFIID, void**);
typedef HRESULT (STDMETHODCALLTYPE* PFN_CreateComputePSO)(ID3D12Device*, const D3D12_COMPUTE_PIPELINE_STATE_DESC*, REFIID, void**);
typedef HRESULT (STDMETHODCALLTYPE* PFN_CreatePSO)(ID3D12Device2*, const D3D12_PIPELINE_STATE_STREAM_DESC*, REFIID, void**);
typedef HRESULT (STDMETHODCALLTYPE* PFN_CreateRootSig)(ID3D12Device*, UINT, const void*, SIZE_T, REFIID, void**);
typedef void    (WINAPI* PFN_ExitProcess_t)(UINT);
typedef BOOL    (WINAPI* PFN_TerminateProcess_t)(HANDLE, UINT);

static PFN_D3D12CreateDevice_t g_origCreateDevice = nullptr;
static PFN_CreateGraphicsPSO   g_origCreateGraphics = nullptr;
static PFN_CreateComputePSO    g_origCreateCompute  = nullptr;
static PFN_CreatePSO           g_origCreateStream   = nullptr;
static PFN_CreateRootSig       g_origCreateRootSig  = nullptr;
static PFN_ExitProcess_t       g_origExitProcess    = nullptr;
static PFN_TerminateProcess_t  g_origTerminateProcess = nullptr;
static decltype(&CreateProcessW) g_origCreateProcessW = nullptr;
static decltype(&CreateProcessA) g_origCreateProcessA = nullptr;

// For the log: why a process may end with nothing cached.
static std::atomic<bool> g_deviceSeen{false};
static std::atomic<bool> g_exitReported{false};
static uint64_t          g_startMs = 0;

static std::atomic<bool> g_vtableHooked{false};
static std::mutex        g_installMx;

static std::atomic<long>      g_created{0}, g_loaded{0}, g_stored{0}, g_skipped{0};
static std::atomic<long long> g_compileUs{0};
static std::atomic<uint64_t>  g_lastPsoMs{0};   // lets the saver pick a quiet moment

// The runtime does not allow two threads to load the same PSO at once.
static std::mutex g_loadMx[64];

// Re-entrancy guard: LoadGraphicsPipeline etc. must never recurse into our hooks.
static thread_local int t_reentry = 0;
struct ReentryGuard { ReentryGuard() { ++t_reentry; } ~ReentryGuard() { --t_reentry; } };

// ------------------------------------------------------------------ per-adapter library
struct Library {
    ID3D12Device1*          device  = nullptr;   // AddRef'd, keeps device alive for Serialize()
    ID3D12PipelineLibrary*  lib     = nullptr;
    std::vector<uint8_t>    blob;                // backing memory for CreatePipelineLibrary
    std::wstring            path;
    std::shared_timed_mutex rw;                  // shared: Load/Store, exclusive: Serialize
    std::timed_mutex        saveMx;              // one serialise + write at a time
    std::atomic<bool>       dirty{false};
    std::atomic<long>       storedSinceSave{0};
    bool                    unsupported = false;
};
static std::mutex g_libsMx;
static std::mutex g_createMx;   // only one thread reads the library file
static std::map<uint64_t, std::shared_ptr<Library>> g_libs;   // key = adapter LUID

static uint64_t LuidKey(const LUID& l) { return ((uint64_t)(uint32_t)l.HighPart << 32) | (uint32_t)l.LowPart; }

static std::wstring AdapterCachePath(const LUID& luid, std::wstring& legacyPath) {
    UINT vendor = 0, devId = 0, sub = 0, rev = 0;
    HMODULE dxgi = GetModuleHandleW(L"dxgi.dll");
    if (!dxgi) dxgi = LoadLibraryW(L"dxgi.dll");
    if (dxgi) {
        auto pCreate = (HRESULT (WINAPI*)(REFIID, void**))GetProcAddress(dxgi, "CreateDXGIFactory1");
        IDXGIFactory4* f = nullptr;
        if (pCreate && SUCCEEDED(pCreate(__uuidof(IDXGIFactory4), (void**)&f)) && f) {
            IDXGIAdapter1* a = nullptr;
            if (SUCCEEDED(f->EnumAdapterByLuid(luid, __uuidof(IDXGIAdapter1), (void**)&a)) && a) {
                DXGI_ADAPTER_DESC1 d{};
                if (SUCCEEDED(a->GetDesc1(&d))) {
                    vendor = d.VendorId; devId = d.DeviceId; sub = d.SubSysId; rev = d.Revision;
                    LOGI("D3D12: adapter '%s' vendor=%04X device=%04X", Narrow(d.Description).c_str(), vendor, devId);
                }
                a->Release();
            }
            f->Release();
        }
    }
    wchar_t suffix[64];
    swprintf(suffix, 64, L"_d3d12_%04X_%04X_%08X_%02X.pipelinelib", vendor, devId, sub, rev);
    const std::wstring base = GetConfig().cacheDir + L"\\", exe = GetExeName();
    // 1.0 MinGW builds formatted the name with "%s" and kept only its first letter.
    legacyPath = base + exe.substr(0, 1) + suffix;
    return base + exe + suffix;
}

static uint64_t FileSizeOf(const std::wstring& p) {
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &a)) return 0;
    return ((uint64_t)a.nFileSizeHigh << 32) | a.nFileSizeLow;
}

static std::shared_ptr<Library> GetLibrary(ID3D12Device* dev) {
    LUID luid = dev->GetAdapterLuid();
    uint64_t key = LuidKey(luid);
    std::shared_ptr<Library> found;
    auto lookUp = [&] {
        std::lock_guard<std::mutex> lk(g_libsMx);
        auto it = g_libs.find(key);
        if (it == g_libs.end()) return false;
        if (!it->second->unsupported) found = it->second;
        return true;
    };
    if (lookUp()) return found;
    std::lock_guard<std::mutex> creating(g_createMx);
    if (lookUp()) return found;

    auto L = std::make_shared<Library>();
    // Check feature support first
    D3D12_FEATURE_DATA_SHADER_CACHE sc{};
    if (FAILED(dev->CheckFeatureSupport(D3D12_FEATURE_SHADER_CACHE, &sc, sizeof(sc))) ||
        !(sc.SupportFlags & D3D12_SHADER_CACHE_SUPPORT_LIBRARY)) {
        LOGI("D3D12: driver does not support pipeline libraries (flags=0x%X); PSO caching disabled for this adapter", sc.SupportFlags);
        L->unsupported = true;
    } else if (FAILED(dev->QueryInterface(__uuidof(ID3D12Device1), (void**)&L->device)) || !L->device) {
        LOGI("D3D12: ID3D12Device1 unavailable; PSO caching disabled");
        L->unsupported = true;
    } else {
        if (sc.SupportFlags & D3D12_SHADER_CACHE_SUPPORT_AUTOMATIC_DISK_CACHE)
            LOGI("D3D12: this driver also has an automatic shader disk cache; our library is the backup if it is cleared");
        else
            LOGI("D3D12: no automatic shader disk cache reported; our library is what persists PSOs");
        EnsureDir(GetConfig().cacheDir);
        std::wstring legacy;
        L->path = AdapterCachePath(luid, legacy);
        const std::wstring from = !FileExists(L->path) && FileExists(legacy) ? legacy : L->path;

        HRESULT hr = E_FAIL;
        const uint64_t onDisk = FileSizeOf(from);
        if (onDisk > ((uint64_t)GetConfig().d3d12MaxCacheMB << 20)) {
            LOGI("D3D12: cache file %llu MB exceeds MaxCacheMB=%d, rebuilding", (unsigned long long)(onDisk >> 20), GetConfig().d3d12MaxCacheMB);
        } else if (onDisk && ReadFileAll(from, L->blob) && !L->blob.empty()) {
            hr = L->device->CreatePipelineLibrary(L->blob.data(), L->blob.size(), __uuidof(ID3D12PipelineLibrary), (void**)&L->lib);
            if (FAILED(hr)) {
                const char* why = hr == D3D12_ERROR_DRIVER_VERSION_MISMATCH ? "driver version changed" :
                                  hr == D3D12_ERROR_ADAPTER_NOT_FOUND ? "adapter changed" :
                                  hr == E_INVALIDARG ? "blob corrupt" : "unknown";
                LOGI("D3D12: existing pipeline library rejected (0x%08X: %s) - rebuilding", (unsigned)hr, why);
                L->lib = nullptr;
                L->blob.clear();
            } else {
                LOGI("D3D12: loaded pipeline library %s (%zu KB)", Narrow(from).c_str(), L->blob.size() >> 10);
                if (from != L->path) L->dirty = true; // write it back under the full name
            }
        }
        if (!L->lib) {
            hr = L->device->CreatePipelineLibrary(nullptr, 0, __uuidof(ID3D12PipelineLibrary), (void**)&L->lib);
            if (FAILED(hr) || !L->lib) {
                LOGI("D3D12: CreatePipelineLibrary failed 0x%08X; PSO caching disabled", (unsigned)hr);
                L->unsupported = true;
                L->device->Release(); L->device = nullptr;
            } else {
                LOGI("D3D12: created new empty pipeline library -> %s", Narrow(L->path).c_str());
                L->dirty = true; // so an (empty) file gets written and path is validated early
            }
        }
    }

    std::lock_guard<std::mutex> lk(g_libsMx);
    g_libs[key] = L;
    return L->unsupported ? nullptr : L;
}

static void SaveLibrary(Library& L, const char* reason) {
    if (!L.lib) return;
    // Timed, never forever: during exit another thread may be frozen mid-Store.
    const auto wait = std::chrono::seconds(IsTerminating() ? 0 : 10);
    // Waiting here lets an exit finish a periodic save instead of killing it halfway.
    std::unique_lock<std::timed_mutex> saving(L.saveMx, std::defer_lock);
    if (!saving.try_lock_for(wait)) { LOGI("D3D12: save skipped, another save is stuck [%s]", reason); return; }
    if (!L.dirty.exchange(false)) return;
    std::unique_lock<std::shared_timed_mutex> lk(L.rw, std::defer_lock);
    if (!lk.try_lock_for(wait)) { LOGI("D3D12: save skipped, library busy [%s]", reason); L.dirty = true; return; }
    SIZE_T size = L.lib->GetSerializedSize();
    if (!size) return;
    std::vector<uint8_t> out(size);
    HRESULT hr = L.lib->Serialize(out.data(), size);
    lk.unlock();
    if (FAILED(hr)) { LOGI("D3D12: Serialize failed 0x%08X", (unsigned)hr); L.dirty = true; return; }
    if (!WriteFileAtomic(L.path, out.data(), out.size())) {
        LOGI("D3D12: failed to write %s (err %lu)", Narrow(L.path).c_str(), GetLastError());
        L.dirty = true;
        return;
    }
    long n = L.storedSinceSave.exchange(0);
    LOGI("D3D12: saved pipeline library (%zu KB, +%ld PSOs) [%s]", out.size() >> 10, n, reason);
}

void SaveAll(const char* reason) {
    std::vector<std::shared_ptr<Library>> libs;
    {
        std::unique_lock<std::mutex> lk(g_libsMx, std::defer_lock);
        if (!IsTerminating()) lk.lock();
        else if (!lk.try_lock()) return;
        for (auto& kv : g_libs) libs.push_back(kv.second);
    }
    for (auto& L : libs) SaveLibrary(*L, reason);
}

Stats GetStats() {
    Stats s;
    s.created = g_created; s.loaded = g_loaded; s.stored = g_stored; s.skipped = g_skipped;
    s.compileMs = g_compileUs / 1000.0;
    return s;
}

static void LogStats() {
    Stats s = GetStats();
    LOGI("D3D12: session stats - hits=%ld misses(compiled)=%ld stored=%ld skipped=%ld, %.0f ms spent compiling",
         s.loaded, s.created, s.stored, s.skipped, s.compileMs);
}

static void MakeName(wchar_t out[32], uint64_t h) { swprintf(out, 32, L"usc_%016llx", (unsigned long long)h); }

// ------------------------------------------------------------------ hooks
static HRESULT STDMETHODCALLTYPE Hook_CreateRootSignature(ID3D12Device* self, UINT nodeMask, const void* blob, SIZE_T blobLen, REFIID riid, void** ppv) {
    HRESULT hr = g_origCreateRootSig(self, nodeMask, blob, blobLen, riid, ppv);
    if (SUCCEEDED(hr) && ppv && *ppv && blob && blobLen) {
        psohash::RememberRootSignature(*ppv, blob, blobLen);
    }
    return hr;
}

// Common path: load from the library, otherwise compile (timed) and store.
template <class Load, class Create>
static HRESULT Cached(Library& L, uint64_t hash, void** ppv, Load load, Create create) {
    g_lastPsoMs = GetTickCount64();
    wchar_t name[32]; MakeName(name, hash);
    {
        std::shared_lock<std::shared_timed_mutex> lk(L.rw);
        std::lock_guard<std::mutex> samePso(g_loadMx[hash % std::size(g_loadMx)]);
        HRESULT hr = load(name);
        if (SUCCEEDED(hr)) { g_loaded++; return hr; }
    }
    LARGE_INTEGER t0, t1, freq;
    QueryPerformanceCounter(&t0);
    HRESULT hr = create();
    QueryPerformanceCounter(&t1);
    g_lastPsoMs = GetTickCount64();
    if (SUCCEEDED(hr) && *ppv) {
        g_created++;
        if (QueryPerformanceFrequency(&freq)) g_compileUs += (t1.QuadPart - t0.QuadPart) * 1000000 / freq.QuadPart;
        std::shared_lock<std::shared_timed_mutex> lk(L.rw);
        HRESULT shr = L.lib->StorePipeline(name, (ID3D12PipelineState*)*ppv);
        if (SUCCEEDED(shr)) { g_stored++; L.dirty = true; L.storedSinceSave++; }
        else LOGV("D3D12: StorePipeline failed 0x%08X", (unsigned)shr); // e.g. another thread stored it first
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hook_CreateGraphicsPipelineState(ID3D12Device* self, const D3D12_GRAPHICS_PIPELINE_STATE_DESC* desc, REFIID riid, void** ppv) {
    if (t_reentry || !desc || !ppv) return g_origCreateGraphics(self, desc, riid, ppv);
    ReentryGuard g;
    auto L = GetLibrary(self);
    if (!L) return g_origCreateGraphics(self, desc, riid, ppv);
    return Cached(*L, psohash::HashGraphics(*desc), ppv,
        [&](const wchar_t* name) { return L->lib->LoadGraphicsPipeline(name, desc, riid, ppv); },
        [&] { return g_origCreateGraphics(self, desc, riid, ppv); });
}

static HRESULT STDMETHODCALLTYPE Hook_CreateComputePipelineState(ID3D12Device* self, const D3D12_COMPUTE_PIPELINE_STATE_DESC* desc, REFIID riid, void** ppv) {
    if (t_reentry || !desc || !ppv) return g_origCreateCompute(self, desc, riid, ppv);
    ReentryGuard g;
    auto L = GetLibrary(self);
    if (!L) return g_origCreateCompute(self, desc, riid, ppv);
    return Cached(*L, psohash::HashCompute(*desc), ppv,
        [&](const wchar_t* name) { return L->lib->LoadComputePipeline(name, desc, riid, ppv); },
        [&] { return g_origCreateCompute(self, desc, riid, ppv); });
}

static HRESULT STDMETHODCALLTYPE Hook_CreatePipelineState(ID3D12Device2* self, const D3D12_PIPELINE_STATE_STREAM_DESC* desc, REFIID riid, void** ppv) {
    if (t_reentry || !desc || !ppv || !desc->pPipelineStateSubobjectStream) return g_origCreateStream(self, desc, riid, ppv);
    ReentryGuard g;
    auto L = GetLibrary(self);
    if (!L) return g_origCreateStream(self, desc, riid, ppv);

    // Stream PSOs need ID3D12PipelineLibrary1::LoadPipeline
    uint64_t h = psohash::HashStream(*desc);
    ID3D12PipelineLibrary1* lib1 = nullptr;
    if (!h || FAILED(L->lib->QueryInterface(__uuidof(ID3D12PipelineLibrary1), (void**)&lib1)) || !lib1) {
        g_skipped++;
        return g_origCreateStream(self, desc, riid, ppv);
    }
    HRESULT hr = Cached(*L, h, ppv,
        [&](const wchar_t* name) { return lib1->LoadPipeline(name, desc, riid, ppv); },
        [&] { return g_origCreateStream(self, desc, riid, ppv); });
    lib1->Release();
    return hr;
}

static void HookDeviceVTable(ID3D12Device* dev) {
    if (g_vtableHooked.load()) return;
    std::lock_guard<std::mutex> lk(g_installMx);
    if (g_vtableHooked.load()) return;

    void** vt = *(void***)dev;
    MH_STATUS s1 = MH_CreateHook(vt[VT_Device_CreateGraphicsPipelineState], (void*)&Hook_CreateGraphicsPipelineState, (void**)&g_origCreateGraphics);
    MH_STATUS s2 = MH_CreateHook(vt[VT_Device_CreateComputePipelineState],  (void*)&Hook_CreateComputePipelineState,  (void**)&g_origCreateCompute);
    MH_STATUS s3 = MH_CreateHook(vt[VT_Device_CreateRootSignature],         (void*)&Hook_CreateRootSignature,         (void**)&g_origCreateRootSig);
    MH_STATUS s4 = MH_ERROR_NOT_CREATED;
    ID3D12Device2* dev2 = nullptr;
    if (SUCCEEDED(dev->QueryInterface(__uuidof(ID3D12Device2), (void**)&dev2)) && dev2) {
        void** vt2 = *(void***)dev2;
        s4 = MH_CreateHook(vt2[VT_Device2_CreatePipelineState], (void*)&Hook_CreatePipelineState, (void**)&g_origCreateStream);
        dev2->Release();
    }
    MH_EnableHook(MH_ALL_HOOKS);
    LOGI("D3D12: device vtable hooked (graphics=%d compute=%d rootsig=%d stream=%d)", s1, s2, s3, s4);
    g_vtableHooked = true;
}

static HRESULT WINAPI Hook_D3D12CreateDevice(IUnknown* adapter, D3D_FEATURE_LEVEL fl, REFIID riid, void** ppDevice) {
    HRESULT hr = g_origCreateDevice(adapter, fl, riid, ppDevice);
    if (SUCCEEDED(hr) && ppDevice && *ppDevice) {
        ID3D12Device* dev = nullptr;
        if (SUCCEEDED(((IUnknown*)*ppDevice)->QueryInterface(__uuidof(ID3D12Device), (void**)&dev)) && dev) {
            g_deviceSeen = true;
            LOGI("D3D12: device created (feature level 0x%X)", fl);
            HookDeviceVTable(dev);
            dev->Release();
        }
    }
    return hr;
}

// ------------------------------------------------------------------ process exit
static void ReportExit(const char* how, UINT code) {
    if (g_exitReported.exchange(true)) return;
    LOGI("Process exiting via %s (code %u) after %.1f s", how, code, (GetTickCount64() - g_startMs) / 1000.0);
    if (g_deviceSeen) { LogStats(); return; }
    std::string libs;
    for (const char* name : { "d3d9.dll", "d3d11.dll", "vulkan-1.dll", "opengl32.dll" })
        if (GetModuleHandleA(name)) libs += std::string(" ") + name;
    LOGI("D3D12: no Direct3D 12 device was seen in this process, so there was nothing to cache.%s%s",
         libs.empty() ? "" : " Other graphics libraries loaded:", libs.c_str());
    LOGI("If the game ran anyway, it is a different program (launchers often start one from a subfolder): "
         "the .asi has to be loaded by that one. Only Direct3D 12 pipelines can be cached.");
}
static void WINAPI Hook_ExitProcess(UINT code) {
    if (GetConfig().d3d12SaveOnExit) SaveAll("ExitProcess");
    ReportExit("ExitProcess", code);
    g_origExitProcess(code);
}
static BOOL WINAPI Hook_TerminateProcess(HANDLE h, UINT code) {
    // Unreal usually quits this way.
    if (h == GetCurrentProcess() || GetProcessId(h) == GetCurrentProcessId()) {
        if (GetConfig().d3d12SaveOnExit) SaveAll("TerminateProcess");
        ReportExit("TerminateProcess", code);
    }
    return g_origTerminateProcess(h, code);
}

static void ReportChild(const std::wstring& program, const PROCESS_INFORMATION* pi) {
    LOGI("This process started another program (pid %lu): %s", pi ? pi->dwProcessId : 0, Narrow(program).c_str());
}
static BOOL WINAPI Hook_CreateProcessW(LPCWSTR app, LPWSTR cmd, LPSECURITY_ATTRIBUTES pa, LPSECURITY_ATTRIBUTES ta, BOOL inherit,
                                       DWORD flags, LPVOID env, LPCWSTR dir, LPSTARTUPINFOW si, LPPROCESS_INFORMATION pi) {
    const std::wstring program = ProgramOf(app, cmd); // read before Windows can touch the buffer
    BOOL ok = g_origCreateProcessW(app, cmd, pa, ta, inherit, flags, env, dir, si, pi);
    const DWORD err = GetLastError();
    if (ok) ReportChild(program, pi);
    SetLastError(err);
    return ok;
}
static BOOL WINAPI Hook_CreateProcessA(LPCSTR app, LPSTR cmd, LPSECURITY_ATTRIBUTES pa, LPSECURITY_ATTRIBUTES ta, BOOL inherit,
                                       DWORD flags, LPVOID env, LPCSTR dir, LPSTARTUPINFOA si, LPPROCESS_INFORMATION pi) {
    auto wide = [](LPCSTR a) {
        std::wstring w;
        int n = a ? MultiByteToWideChar(CP_ACP, 0, a, -1, nullptr, 0) : 0;
        if (n > 1) { w.resize(n - 1); MultiByteToWideChar(CP_ACP, 0, a, -1, &w[0], n); }
        return w;
    };
    const std::wstring program = ProgramOf(wide(app).c_str(), wide(cmd).c_str());
    BOOL ok = g_origCreateProcessA(app, cmd, pa, ta, inherit, flags, env, dir, si, pi);
    const DWORD err = GetLastError();
    if (ok) ReportChild(program, pi);
    SetLastError(err);
    return ok;
}

static DWORD WINAPI SaverThread(LPVOID) {
    const uint64_t interval = (uint64_t)GetConfig().d3d12SaveIntervalSec * 1000;
    uint64_t last = GetTickCount64();
    for (;;) {
        Sleep(500);
        const uint64_t lastPso = g_lastPsoMs; // read before the clock, so now >= lastPso
        const uint64_t now = GetTickCount64();
        if (now - last < interval) continue;
        // Serializing holds up PSO creation, so wait for a quiet spell, but not forever.
        if (now - lastPso < 2000 && now - last < 3 * interval) continue;
        SaveAll("periodic");
        last = now;
    }
    return 0;
}

// ------------------------------------------------------------------ install
bool Install() {
    HMODULE d3d12 = LoadLibraryW(L"d3d12.dll");
    if (!d3d12) { LOGI("D3D12: d3d12.dll not available"); return false; }
    void* target = (void*)GetProcAddress(d3d12, "D3D12CreateDevice");
    if (!target) return false;

    if (MH_CreateHook(target, (void*)&Hook_D3D12CreateDevice, (void**)&g_origCreateDevice) != MH_OK) {
        LOGI("D3D12: failed to hook D3D12CreateDevice");
        return false;
    }

    // Process hooks: saving on exit, and the log's explanation of what the process did.
    g_startMs = GetTickCount64();
    HMODULE kb = GetModuleHandleW(L"kernelbase.dll");
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    auto hook = [&](const char* name, void* detour, void** original) {
        void* fn = kb ? (void*)GetProcAddress(kb, name) : nullptr;
        if (!fn && k32) fn = (void*)GetProcAddress(k32, name);
        if (fn) MH_CreateHook(fn, detour, original);
    };
    hook("ExitProcess", (void*)&Hook_ExitProcess, (void**)&g_origExitProcess);
    hook("TerminateProcess", (void*)&Hook_TerminateProcess, (void**)&g_origTerminateProcess);
    hook("CreateProcessW", (void*)&Hook_CreateProcessW, (void**)&g_origCreateProcessW);
    hook("CreateProcessA", (void*)&Hook_CreateProcessA, (void**)&g_origCreateProcessA);
    MH_EnableHook(MH_ALL_HOOKS);

    if (GetConfig().d3d12SaveIntervalSec > 0) {
        HANDLE t = CreateThread(nullptr, 0, SaverThread, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
    }
    LOGI("D3D12: D3D12CreateDevice hooked; PSO cache dir = %s", Narrow(GetConfig().cacheDir).c_str());
    return true;
}

} // namespace usc::d3d12
