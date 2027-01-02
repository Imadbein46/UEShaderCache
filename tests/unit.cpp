// UEShaderCache unit tests: Engine.ini handling, config, UE detection and PSO hashing.
#include "common.h"
#include "engine_ini.h"
#include "pso_hash.h"
#include "ue_cvars.h"
#include <cstddef>
#include <cstring>

using namespace usc;
using ini::KV;

static int g_failed = 0, g_checks = 0;
#define CHECK(c) do { g_checks++; if (!(c)) { g_failed++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

static size_t Count(const std::string& s, const std::string& what) {
    size_t n = 0;
    for (size_t p = s.find(what); p != std::string::npos; p = s.find(what, p + what.size())) n++;
    return n;
}
static bool Has(const std::string& s, const std::string& what) { return s.find(what) != std::string::npos; }

static const std::vector<KV> kWanted = { { "r.One", "1" }, { "r.Streaming.PoolSize", "0" } };

// ------------------------------------------------------------------ Engine.ini merge
static void TestMerge() {
    auto a = ini::Merge("", kWanted, {}, "note");
    CHECK(a.changed && a.injected.size() == 2 && Has(a.bytes, "[SystemSettings]\r\nr.One=1\r\n"));
    CHECK(!ini::Merge(a.bytes, kWanted, a.injected, "note").changed);          // idempotent

    // the user's own value wins and is never removed
    const std::string user = "[SystemSettings]\r\nr.streaming.poolsize=3000\r\n";
    auto u = ini::Merge(user, kWanted, {}, "");
    CHECK(u.keptUser.size() == 1 && u.injected.size() == 1);
    CHECK(Has(u.bytes, "r.streaming.poolsize=3000") && !Has(u.bytes, "r.Streaming.PoolSize=0"));

    // removal gives the user's file back
    CHECK(ini::Merge(u.bytes, {}, u.injected, "").bytes == user);
    CHECK(!ini::Merge(user, {}, {}, "").changed);                              // nothing of ours: hands off
    CHECK(!ini::Merge("[Core]\nA=1\n", {}, {}, "").changed);

    // a BEGIN marker without END must not swallow what follows
    auto b = ini::Merge("; >>> UEShaderCache BEGIN\r\n[Mine]\r\nKeep=1\r\n", kWanted, {}, "");
    CHECK(Has(b.bytes, "[Mine]\r\nKeep=1") && Count(b.bytes, "UEShaderCache BEGIN") == 1);

    // lines appended after our block stay in [SystemSettings]
    auto t = ini::Merge(a.bytes + "r.Later=5\r\n", {}, a.injected, "");
    CHECK(Has(t.bytes, "[SystemSettings]\r\nr.Later=5"));

    // the game rewrote the file and dropped the comments: our lines are still ours
    const std::string rewritten = "[SystemSettings]\r\nr.One=1\r\nr.Streaming.PoolSize=0\r\nr.Mine=2\r\n";
    auto w = ini::Merge(rewritten, kWanted, kWanted, "");
    CHECK(Count(w.bytes, "r.One=1") == 1 && w.injected.size() == 2 && Has(w.bytes, "r.Mine=2"));
    CHECK(ini::Merge(rewritten, {}, kWanted, "").bytes == "[SystemSettings]\r\nr.Mine=2\r\n");
    // ...unless the user has since changed the value
    auto ch = ini::Merge("[SystemSettings]\r\nr.One=7\r\n", kWanted, kWanted, "");
    CHECK(Has(ch.bytes, "r.One=7") && !Has(ch.bytes, "r.One=1"));

    // encodings
    const std::wstring wide = L"[SystemSettings]\r\nName=\x0645\x0631\x062D\x0628\x0627\r\n";
    std::string u16 = "\xFF\xFE";
    u16.append((const char*)wide.data(), wide.size() * 2);
    auto x = ini::Merge(u16, kWanted, {}, "");
    CHECK(x.changed && x.bytes.compare(0, u16.size() - 4, u16, 0, u16.size() - 4) == 0 && x.bytes.size() % 2 == 0);
    CHECK(ini::Merge(x.bytes, {}, x.injected, "").bytes == u16);
    auto bom = ini::Merge("\xEF\xBB\xBF[SystemSettings]\r\nr.One=9\r\n", kWanted, {}, "");
    CHECK(bom.bytes.compare(0, 3, "\xEF\xBB\xBF") == 0 && bom.keptUser.size() == 1);
    CHECK(!ini::Merge(std::string("\xFE\xFF\0[", 4), kWanted, {}, "").ok);

    CHECK(ini::ParseKeys(ini::SerializeKeys(kWanted)).size() == 2);
}

// ------------------------------------------------------------------ files on disk
static std::wstring g_tmp;
static void RemoveTree(const std::wstring& dir) {
    WIN32_FIND_DATAW f;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &f);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(f.cFileName, L".") == 0 || wcscmp(f.cFileName, L"..") == 0) continue;
            const std::wstring p = dir + L"\\" + f.cFileName;
            SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL);
            if (f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) RemoveTree(p);
            else DeleteFileW(p.c_str());
        } while (FindNextFileW(h, &f));
        FindClose(h);
    }
    RemoveDirectoryW(dir.c_str());
}
static void Put(const std::wstring& p, const std::string& s) {
    EnsureDir(p.substr(0, p.find_last_of(L'\\')));
    WriteFileAtomic(p, s.data(), s.size());
}
static std::string Get(const std::wstring& p) {
    std::vector<uint8_t> b;
    return ReadFileAll(p, b) ? std::string(b.begin(), b.end()) : std::string();
}

static void TestApply() {
    const std::wstring f = g_tmp + L"\\cfg\\Engine.ini";
    const std::string user = "[SystemSettings]\r\nr.Mine=2\r\n";
    Put(f, user);
    SetFileAttributesW(f.c_str(), FILE_ATTRIBUTE_READONLY);
    CHECK(ue::ApplyEngineIni(f, kWanted, "x"));
    CHECK(GetFileAttributesW(f.c_str()) & FILE_ATTRIBUTE_READONLY);           // still protected
    CHECK(Has(Get(f), "r.One=1") && Has(Get(f), "r.Mine=2"));
    CHECK(Get(f + L".usc.bak") == user && FileExists(f + L".usc.keys"));
    CHECK(ue::ApplyEngineIni(f, {}, ""));
    CHECK(Get(f) == user && !FileExists(f + L".usc.keys"));

    // a file we cannot read must not be replaced
    SetFileAttributesW(f.c_str(), FILE_ATTRIBUTE_NORMAL);
    HANDLE lock = CreateFileW(f.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(lock != INVALID_HANDLE_VALUE);
    CHECK(!ue::ApplyEngineIni(f, kWanted, ""));
    CloseHandle(lock);
    CHECK(Get(f) == user);
}

// ------------------------------------------------------------------ log and process names
static void TestLog() {
    CHECK(ProgramOf(nullptr, L"\"C:\\My Games\\native\\game.exe\" -token=abc") == L"C:\\My Games\\native\\game.exe");
    CHECK(ProgramOf(nullptr, L"C:\\My Games\\game.EXE -token=abc") == L"C:\\My Games\\game.EXE");
    CHECK(ProgramOf(L"a.exe", L"b.exe -x") == L"a.exe");
    CHECK(ProgramOf(nullptr, L"cmd /c x") == L"cmd");
    CHECK(ProgramOf(nullptr, nullptr).empty());

    // a second process (or session) adds to the log instead of wiping it
    const std::wstring f = GetExeDir() + L"\\UEShaderCache.log";
    DeleteFileW(f.c_str());
    for (const char* line : { "first", "second" }) { LogOpen(nullptr); LOGI("%s", line); LogClose(); }
    const std::string log = Get(f);
    CHECK(Has(log, "first") && Has(log, "second"));
    DeleteFileW(f.c_str());
}

// ------------------------------------------------------------------ config
static void TestConfig() {
    const std::wstring f = GetExeDir() + L"\\UEShaderCache.ini";
    DeleteFileW(f.c_str());
    LoadConfig(nullptr); // writes the default file
    CHECK(FileExists(f) && GetConfig().ueTexturePoolMB == -1 && GetConfig().enabled);

    Put(f, "[General]\r\nEnabled=true\r\nLogLevel=2   ; verbose\r\nCacheDir=Cache    ; relative or absolute\r\n"
           "[D3D12]\r\nMaxCacheMB=999999\r\nSaveOnExit=no\r\n[Unreal]\r\nTexturePoolMB=0\r\n"
           "[DirectStorage]\r\nStagingBufferMB=4096 ; too big\r\n");
    LoadConfig(nullptr);
    const Config& c = GetConfig();
    CHECK(c.enabled && c.logLevel == 2 && !c.d3d12SaveOnExit);
    CHECK(c.cacheDir == GetExeDir() + L"\\Cache");
    CHECK(c.d3d12MaxCacheMB == (sizeof(void*) == 4 ? 256 : 2047));
    CHECK(c.dstorageStagingMB == 1024 && c.ueTexturePoolMB == 0);
    DeleteFileW(f.c_str());
}

// ------------------------------------------------------------------ Unreal detection
static void TestDetect() {
    int maj = 0, min = 0;
    CHECK(ParseEngineVersion(L"++UE5+Release-5.3-CL-27405482", maj, min) && maj == 5 && min == 3);
    CHECK(ParseEngineVersion(L"++UE4+Release-4.27-CL-1", maj, min) && maj == 4 && min == 27);
    CHECK(!ParseEngineVersion(L"1.0.0.0", maj, min));

    const std::wstring root = g_tmp + L"\\Sky-Winter", local = g_tmp + L"\\Local";
    const std::wstring exe = root + L"\\Binaries\\Win64\\Sky-Winter-Win64-Shipping.exe";
    Put(exe, "x");
    Put(root + L"\\Content\\Paks\\global.utoc", "x"); // IoStore: present in UE4 games too
    UEInfo u = DetectUnrealAt(exe, local);
    CHECK(u.isUnreal && u.projectName == L"Sky-Winter" && u.majorVersion == 5);

    const std::wstring saved = local + L"\\Sky-Winter\\Saved\\Config\\";
    Put(saved + L"Windows\\Engine.ini", "x");        // left by an earlier wrong guess
    Put(saved + L"WindowsNoEditor\\GameUserSettings.ini", "x"); // written by the game
    u = DetectUnrealAt(exe, local);
    CHECK(u.majorVersion == 4 && u.savedConfigDir == saved + L"WindowsNoEditor");

    const std::wstring gdk = g_tmp + L"\\Pass\\Binaries\\WinGDK\\Pass-WinGDK-Shipping.exe";
    Put(gdk, "x");
    Put(g_tmp + L"\\Pass\\Content\\Paks\\a.pak", "x");
    u = DetectUnrealAt(gdk, local);
    CHECK(u.savedConfigDir == local + L"\\Pass\\Saved\\Config\\WinGDK");
}

// ------------------------------------------------------------------ PSO hashing
template <class T> struct alignas(void*) Sub { D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type; T v; };
struct Bytes60 { uint32_t w[15]; };

static void TestHash() {
    static char vs[] = "vertex-shader", ps[] = "pixel-shader";
    void* rs = (void*)0x1234;
    const char blob[] = "root-signature-blob";
    psohash::RememberRootSignature(rs, blob, sizeof(blob));

    D3D12_GRAPHICS_PIPELINE_STATE_DESC g;
    memset(&g, 0, sizeof(g));
    g.pRootSignature = (ID3D12RootSignature*)rs; g.VS = { vs, sizeof(vs) }; g.PS = { ps, sizeof(ps) };
    g.BlendState.RenderTarget[0].RenderTargetWriteMask = 0xF; g.DepthStencilState.StencilReadMask = 0xFF;
    g.NumRenderTargets = 1; g.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM; g.SampleDesc.Count = 1; g.SampleMask = 0xFFFFFFFF;
    D3D12_COMPUTE_PIPELINE_STATE_DESC c;
    memset(&c, 0, sizeof(c));
    c.pRootSignature = (ID3D12RootSignature*)rs; c.CS = { vs, sizeof(vs) };

    // values produced by 1.0: existing libraries must keep working
    const uint64_t base = psohash::HashGraphics(g);
    CHECK(base == 0xf969b01fa8a06772ULL);
    CHECK(psohash::HashCompute(c) == 0x6f43b09c8f3ced25ULL);

    D3D12_GRAPHICS_PIPELINE_STATE_DESC n = g; // garbage in padding and unused slots
    for (auto& rt : n.BlendState.RenderTarget)
        memset((char*)&rt + offsetof(D3D12_RENDER_TARGET_BLEND_DESC, RenderTargetWriteMask) + 1, 0xCD, 3);
    memset((char*)&n.DepthStencilState + offsetof(D3D12_DEPTH_STENCIL_DESC, StencilWriteMask) + 1, 0xCD, 2);
    n.RTVFormats[5] = DXGI_FORMAT_R32_FLOAT;
    CHECK(psohash::HashGraphics(n) == base);
    n.BlendState.RenderTarget[0].RenderTargetWriteMask = 0x7; // a real difference still counts
    CHECK(psohash::HashGraphics(n) != base);

    // stream: DEPTH_STENCIL2 (26) with garbage padding, serialized root signature (29)
    struct { Sub<D3D12_SHADER_BYTECODE> cs; Sub<Bytes60> ds; Sub<D3D12_SHADER_BYTECODE> rs; } s;
    memset(&s, 0, sizeof(s));
    s.cs.type = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS; s.cs.v = { vs, sizeof(vs) };
    s.ds.type = (D3D12_PIPELINE_STATE_SUBOBJECT_TYPE)26;
    s.rs.type = (D3D12_PIPELINE_STATE_SUBOBJECT_TYPE)29; s.rs.v = { blob, sizeof(blob) };
    D3D12_PIPELINE_STATE_STREAM_DESC sd = { sizeof(s), &s };
    const uint64_t h = psohash::HashStream(sd);
    CHECK(h != 0);
    memset((char*)&s.ds.v + 34, 0xCD, 2); memset((char*)&s.ds.v + 54, 0xCD, 2);
    CHECK(psohash::HashStream(sd) == h);
    s.ds.v.w[0] = 1;
    CHECK(psohash::HashStream(sd) != h);
    s.ds.type = (D3D12_PIPELINE_STATE_SUBOBJECT_TYPE)200; // unknown: do not cache
    CHECK(psohash::HashStream(sd) == 0);
}

int main() {
    wchar_t tmp[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, tmp);
    // unique per run: process ids get reused, and left-over files would change the results
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    g_tmp = std::wstring(tmp) + L"usc_tests_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(now.QuadPart);
    EnsureDir(g_tmp);
    TestMerge(); TestApply(); TestLog(); TestConfig(); TestDetect(); TestHash();
    RemoveTree(g_tmp);
    printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
