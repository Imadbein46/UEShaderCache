// UEShaderCache - common utilities implementation
#include "common.h"
#include <shlobj.h>
#include <cstdarg>
#include <algorithm>
#include <iterator>
#include <mutex>

namespace usc {

// ---------------------------------------------------------------- Config
static Config g_cfg;
Config& GetConfig() { return g_cfg; }

// GetPrivateProfileString keeps trailing "; comments", so cut them off here.
static std::wstring IniStr(const wchar_t* sec, const wchar_t* key, const wchar_t* def, const std::wstring& ini) {
    wchar_t buf[MAX_PATH * 2] = {};
    GetPrivateProfileStringW(sec, key, def, buf, (DWORD)std::size(buf), ini.c_str());
    std::wstring v = buf;
    for (size_t i = 0; i < v.size(); i++)
        if (v[i] == L';' && (i == 0 || v[i - 1] == L' ' || v[i - 1] == L'\t')) { v.resize(i); break; }
    while (!v.empty() && (v.back() == L' ' || v.back() == L'\t')) v.pop_back();
    return v;
}
static int IniInt(const wchar_t* sec, const wchar_t* key, int def, const std::wstring& ini) {
    std::wstring v = IniStr(sec, key, L"", ini);
    wchar_t* end = nullptr;
    long n = wcstol(v.c_str(), &end, 10);
    return end == v.c_str() ? def : (int)n;
}
static bool IniBool(const wchar_t* sec, const wchar_t* key, bool def, const std::wstring& ini) {
    std::wstring v = IniStr(sec, key, L"", ini);
    for (const wchar_t* w : { L"true", L"yes", L"on" })  if (_wcsicmp(v.c_str(), w) == 0) return true;
    for (const wchar_t* w : { L"false", L"no", L"off" }) if (_wcsicmp(v.c_str(), w) == 0) return false;
    return IniInt(sec, key, def ? 1 : 0, ini) != 0;
}

void LoadConfig(HMODULE self) {
    std::wstring dir = GetModuleDir(self);
    std::wstring ini = dir + L"\\UEShaderCache.ini";
    Config& c = g_cfg;

    c.enabled  = IniBool(L"General", L"Enabled", true, ini);
    c.logLevel = IniInt (L"General", L"LogLevel", 1, ini);
    std::wstring cd = IniStr(L"General", L"CacheDir", L"", ini);
    if (cd.empty()) {
        // default: <exe dir>\ShaderCache
        cd = GetExeDir() + L"\\ShaderCache";
    } else if (cd.size() > 1 && cd[1] != L':' && cd[0] != L'\\') {
        cd = GetExeDir() + L"\\" + cd; // relative to exe
    }
    c.cacheDir = cd;

    c.d3d12PipelineLibrary = IniBool(L"D3D12", L"PipelineLibrary", true, ini);
    c.d3d12SaveOnExit      = IniBool(L"D3D12", L"SaveOnExit", true, ini);
    c.d3d12SaveIntervalSec = IniInt (L"D3D12", L"SaveIntervalSeconds", 60, ini);
    c.d3d12MaxCacheMB      = IniInt (L"D3D12", L"MaxCacheMB", 512, ini);
    // The library is held in memory (twice while saving), so 32-bit games get a lower ceiling.
    const int cacheCeiling = sizeof(void*) == 4 ? 256 : 2047;
    c.d3d12MaxCacheMB      = std::min(std::max(c.d3d12MaxCacheMB, 16), cacheCeiling);
    c.d3d12SaveIntervalSec = std::min(std::max(c.d3d12SaveIntervalSec, 0), 86400);

    c.d3d11HintDriverCache = IniBool(L"D3D11", L"HintDriverCache", true, ini);

    c.ueInjectCVars        = IniBool(L"Unreal", L"InjectCVars", true, ini);
    c.uePSOCache           = IniBool(L"Unreal", L"PSOCache", true, ini);
    c.uePrecompileOnLoad   = IniBool(L"Unreal", L"PrecompileOnLoad", true, ini);
    c.ueAsyncCompile       = IniBool(L"Unreal", L"AsyncCompile", true, ini);
    c.ueDisableGCDuringPSO = IniBool(L"Unreal", L"GCTweaks", true, ini);
    c.ueStreamingTweaks    = IniBool(L"Unreal", L"StreamingTweaks", true, ini);
    c.ueDisablePSOPrecacheStall = IniBool(L"Unreal", L"UE5PSOPrecache", true, ini);
    c.ueBackupIni          = IniBool(L"Unreal", L"BackupIni", true, ini);
    c.ueTexturePoolMB      = std::max(IniInt(L"Unreal", L"TexturePoolMB", -1, ini), -1);

    c.dstorageTune         = IniBool(L"DirectStorage", L"Tune", true, ini);
    c.dstorageStagingMB    = IniInt (L"DirectStorage", L"StagingBufferMB", 256, ini);
    c.dstorageStagingMB    = std::min(std::max(c.dstorageStagingMB, 32), 1024);
    c.dstorageDisableGPUDecompression = IniBool(L"DirectStorage", L"DisableGPUDecompression", false, ini);

    // Write defaults back if the ini doesn't exist yet so users can discover options.
    if (!FileExists(ini)) {
        const char* text =
            "; UEShaderCache.ini - Unreal Engine shader / PSO caching plugin (Ultimate ASI Loader)\r\n"
            "[General]\r\n"
            "Enabled=1\r\n"
            "; 0 = off, 1 = info, 2 = verbose\r\n"
            "LogLevel=1\r\n"
            "; Where to keep the persistent pipeline cache (relative to the game exe, or absolute)\r\n"
            "CacheDir=ShaderCache\r\n"
            "\r\n"
            "[D3D12]\r\n"
            "; Persist compiled Pipeline State Objects between runs via ID3D12PipelineLibrary\r\n"
            "PipelineLibrary=1\r\n"
            "SaveOnExit=1\r\n"
            "; Periodic flush to disk (seconds, 0 = only on exit)\r\n"
            "SaveIntervalSeconds=60\r\n"
            "; Delete and rebuild the cache if it grows past this size\r\n"
            "MaxCacheMB=512\r\n"
            "\r\n"
            "[D3D11]\r\n"
            "; Ask the driver to keep its shader disk cache enabled (helps DX11 UE4 titles)\r\n"
            "HintDriverCache=1\r\n"
            "\r\n"
            "[Unreal]\r\n"
            "; Write stutter-related CVars into the game's Engine.ini (%LOCALAPPDATA%\\<Game>\\Saved\\Config\\...)\r\n"
            "InjectCVars=1\r\n"
            "; Enable UE's own PSO cache (r.ShaderPipelineCache.*)\r\n"
            "PSOCache=1\r\n"
            "; Precompile every cached PSO during loading screens instead of on first use\r\n"
            "PrecompileOnLoad=1\r\n"
            "; Compile PSOs on worker threads / create shaders at load\r\n"
            "AsyncCompile=1\r\n"
            "; Reduce garbage-collection hitching\r\n"
            "GCTweaks=1\r\n"
            "; Async loading time limits\r\n"
            "StreamingTweaks=1\r\n"
            "; Texture pool in MB: empty = leave the game's value, 0 = unlimited (needs plenty of VRAM)\r\n"
            "TexturePoolMB=\r\n"
            "; UE5.1+ PSO precaching tweaks (skip draw instead of stalling when a PSO is not ready)\r\n"
            "UE5PSOPrecache=1\r\n"
            "; Keep a .bak of the original Engine.ini\r\n"
            "BackupIni=1\r\n"
            "\r\n"
            "[DirectStorage]\r\n"
            "; If the game uses DirectStorage (dstorage.dll), enlarge the staging buffer to cut IO hitching\r\n"
            "Tune=1\r\n"
            "StagingBufferMB=256\r\n"
            "; Force CPU decompression (can help GPUs that hitch during GDeflate)\r\n"
            "DisableGPUDecompression=0\r\n";
        WriteFileAtomic(ini, text, strlen(text));
    }
}

// ---------------------------------------------------------------- Logging
static HANDLE     g_log = INVALID_HANDLE_VALUE;
static std::mutex g_logMx;
static volatile bool g_terminating = false;

void SetTerminating() { g_terminating = true; }
bool IsTerminating()  { return g_terminating; }

void LogOpen(HMODULE self) {
    if (g_cfg.logLevel <= 0) return;
    std::wstring p = GetModuleDir(self) + L"\\UEShaderCache.log";
    // Appended, not overwritten: a launcher or helper process must not wipe the game's log.
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &a) && a.nFileSizeLow > 256 * 1024)
        DeleteFileW(p.c_str());
    g_log = CreateFileW(p.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
}

void Log(int level, const char* fmt, ...) {
    if (level > g_cfg.logLevel) return;
    std::unique_lock<std::mutex> lk(g_logMx, std::defer_lock);
    if (!g_terminating) lk.lock();
    else if (!lk.try_lock()) return;
    char buf[2048];
    va_list ap; va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    SYSTEMTIME st; GetLocalTime(&st);
    char line[2200];
    snprintf(line, sizeof(line), "[%02u:%02u:%02u.%03u %lu] %s\r\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
             GetCurrentProcessId(), buf);
    DWORD written = 0;
    if (g_log != INVALID_HANDLE_VALUE) WriteFile(g_log, line, (DWORD)strlen(line), &written, nullptr);
    OutputDebugStringA(line);
}

void LogClose() {
    if (g_log != INVALID_HANDLE_VALUE) { CloseHandle(g_log); g_log = INVALID_HANDLE_VALUE; }
}

// ---------------------------------------------------------------- Paths
std::wstring GetModuleDir(HMODULE m) {
    wchar_t buf[MAX_PATH * 2] = {};
    GetModuleFileNameW(m, buf, (DWORD)std::size(buf));
    std::wstring s(buf);
    size_t p = s.find_last_of(L"\\/");
    return p == std::wstring::npos ? L"." : s.substr(0, p);
}
std::wstring GetExeDir() { return GetModuleDir(nullptr); }

std::wstring GetExeName() {
    wchar_t buf[MAX_PATH * 2] = {};
    GetModuleFileNameW(nullptr, buf, (DWORD)std::size(buf));
    std::wstring s(buf);
    size_t p = s.find_last_of(L"\\/");
    if (p != std::wstring::npos) s = s.substr(p + 1);
    p = s.find_last_of(L'.');
    if (p != std::wstring::npos) s = s.substr(0, p);
    return s;
}

bool EnsureDir(const std::wstring& dir) {
    if (dir.empty()) return false;
    DWORD a = GetFileAttributesW(dir.c_str());
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) return true;
    size_t p = dir.find_last_of(L"\\/");
    if (p != std::wstring::npos && p > 2) EnsureDir(dir.substr(0, p));
    return CreateDirectoryW(dir.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS;
}

bool FileExists(const std::wstring& p) {
    return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
}

std::wstring ProgramOf(const wchar_t* applicationName, const wchar_t* commandLine) {
    if (applicationName && *applicationName) return applicationName;
    std::wstring s = commandLine ? commandLine : L"";
    if (!s.empty() && s[0] == L'"') {
        size_t end = s.find(L'"', 1);
        return s.substr(1, end == std::wstring::npos ? end : end - 1);
    }
    // Unquoted paths may contain spaces, so prefer to cut after ".exe".
    for (size_t i = 0; i + 4 <= s.size(); i++)
        if (_wcsnicmp(s.c_str() + i, L".exe", 4) == 0 && (i + 4 == s.size() || s[i + 4] == L' '))
            return s.substr(0, i + 4);
    return s.substr(0, s.find(L' '));
}

std::string Narrow(const std::wstring& s) {
    if (s.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string r(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), r.data(), n, nullptr, nullptr);
    return r;
}
std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring r(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), r.data(), n);
    return r;
}

bool ReadFileAll(const std::wstring& p, std::vector<uint8_t>& out) {
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart > (1ll << 31)) { CloseHandle(h); return false; }
    out.resize((size_t)sz.QuadPart);
    DWORD rd = 0; bool ok = true;
    size_t off = 0;
    while (off < out.size()) {
        if (!ReadFile(h, out.data() + off, (DWORD)std::min<size_t>(out.size() - off, 1 << 26), &rd, nullptr) || rd == 0) { ok = false; break; }
        off += rd;
    }
    CloseHandle(h);
    return ok;
}

bool WriteFileAtomic(const std::wstring& p, const void* data, size_t size) {
    std::wstring tmp = p + L".tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    const uint8_t* b = (const uint8_t*)data;
    size_t off = 0; bool ok = true;
    while (off < size) {
        DWORD wr = 0;
        if (!WriteFile(h, b + off, (DWORD)std::min<size_t>(size - off, 1 << 26), &wr, nullptr)) { ok = false; break; }
        off += wr;
    }
    FlushFileBuffers(h);
    CloseHandle(h);
    if (!ok) { DeleteFileW(tmp.c_str()); return false; }
    return MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}

// ---------------------------------------------------------------- Unreal detection
static bool DirExists(const std::wstring& d) {
    DWORD a = GetFileAttributesW(d.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

static std::wstring ParentDir(const std::wstring& p) {
    size_t i = p.find_last_of(L"\\/");
    return i == std::wstring::npos ? L"" : p.substr(0, i);
}
static std::wstring LeafName(const std::wstring& p) {
    size_t i = p.find_last_of(L"\\/");
    return i == std::wstring::npos ? p : p.substr(i + 1);
}

bool ParseEngineVersion(const wchar_t* text, int& major, int& minor) {
    const wchar_t* p = text ? wcsstr(text, L"++UE") : nullptr;
    if (!p || (p[4] != L'4' && p[4] != L'5')) return false;
    major = p[4] - L'0';
    minor = 0;
    const wchar_t* r = wcsstr(p, L"Release-");
    if (r && r[8] == p[4] && r[9] == L'.') minor = (int)wcstol(r + 10, nullptr, 10);
    return true;
}

// UE stamps shipping exes with "++UEx+Release-x.y" (authoritative). The numeric
// FileVersion is often the game's own version, so it only counts as a guess.
static void ReadUEVersion(const std::wstring& exe, UEInfo& info, bool& authoritative) {
    DWORD dummy = 0;
    DWORD sz = GetFileVersionInfoSizeW(exe.c_str(), &dummy);
    if (!sz) return;
    std::vector<uint8_t> buf(sz);
    if (!GetFileVersionInfoW(exe.c_str(), 0, sz, buf.data())) return;

    struct LangCp { WORD lang, cp; };
    LangCp* tr = nullptr; UINT len = 0;
    if (VerQueryValueW(buf.data(), L"\\VarFileInfo\\Translation", (LPVOID*)&tr, &len) && tr && len >= sizeof(LangCp)) {
        wchar_t key[64];
        swprintf(key, 64, L"\\StringFileInfo\\%04x%04x\\ProductVersion", tr->lang, tr->cp);
        wchar_t* value = nullptr; UINT n = 0;
        if (VerQueryValueW(buf.data(), key, (LPVOID*)&value, &n) && n &&
            ParseEngineVersion(value, info.majorVersion, info.minorVersion)) { authoritative = true; return; }
    }
    VS_FIXEDFILEINFO* ffi = nullptr;
    if (VerQueryValueW(buf.data(), L"\\", (LPVOID*)&ffi, &len) && ffi) {
        int maj = HIWORD(ffi->dwFileVersionMS), min = LOWORD(ffi->dwFileVersionMS);
        if (maj == 4 || maj == 5) { info.majorVersion = maj; info.minorVersion = min; }
    }
}

UEInfo DetectUnrealAt(const std::wstring& exePath, const std::wstring& localAppData) {
    UEInfo info;
    std::wstring exeDir = ParentDir(exePath);
    std::wstring exeName = LeafName(exePath);
    if (size_t dot = exeName.find_last_of(L'.'); dot != std::wstring::npos) exeName.resize(dot);

    // Layout A (shipping): <Root>\<Project>\Binaries\Win64\<Project>-Win64-Shipping.exe
    // Layout B (launcher): <Root>\<Project>.exe  (tiny bootstrap exe next to Engine\ and <Project>\)
    std::wstring binDir = LeafName(exeDir);          // Win64 / WinGDK / Win32
    std::wstring maybeBinaries = ParentDir(exeDir);  // ...\Binaries
    if (LeafName(maybeBinaries) == L"Binaries") {
        info.projectRoot = ParentDir(maybeBinaries);
        info.projectName = LeafName(info.projectRoot);
        std::wstring root = ParentDir(info.projectRoot);
        if (DirExists(root + L"\\Engine") || DirExists(info.projectRoot + L"\\Content\\Paks")) {
            info.isUnreal = true;
        }
    }
    if (!info.isUnreal && DirExists(exeDir + L"\\Engine") ) {
        // bootstrap exe layout
        info.isUnreal = true;
        // Only an exe-derived name carries a build suffix; folder names such as
        // "Sky-Winter" must stay whole.
        for (const wchar_t* suffix : { L"-Win64-", L"-Win32-", L"-WinGDK-" })
            if (size_t d = exeName.find(suffix); d != std::wstring::npos) exeName.resize(d);
        info.projectName = exeName;
        info.projectRoot = exeDir + L"\\" + exeName;
        if (!DirExists(info.projectRoot)) {
            // Find first dir that contains Binaries\Win64
            WIN32_FIND_DATAW fd;
            HANDLE h = FindFirstFileW((exeDir + L"\\*").c_str(), &fd);
            if (h != INVALID_HANDLE_VALUE) {
                do {
                    if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && wcscmp(fd.cFileName, L"Engine") != 0 && fd.cFileName[0] != L'.') {
                        std::wstring cand = exeDir + L"\\" + fd.cFileName;
                        if (DirExists(cand + L"\\Binaries") || DirExists(cand + L"\\Content")) {
                            info.projectRoot = cand; info.projectName = fd.cFileName; break;
                        }
                    }
                } while (FindNextFileW(h, &fd));
                FindClose(h);
            }
        }
    }
    bool authoritative = false;
    ReadUEVersion(exePath, info, authoritative);
    // Heuristics when version info is missing
    if (info.isUnreal && info.majorVersion == 0) {
        std::wstring root = ParentDir(info.projectRoot);
        if (DirExists(root + L"\\Engine\\Binaries\\ThirdParty\\ShaderConductor") ||
            FileExists(info.projectRoot + L"\\Content\\Paks\\global.utoc") ||
            FileExists(info.projectRoot + L"\\Content\\Paks\\global.ucas"))
            info.majorVersion = 5;
        else
            info.majorVersion = 4;
    }

    if (info.isUnreal && !localAppData.empty()) {
        info.savedConfigRoot = localAppData + L"\\" + info.projectName + L"\\Saved\\Config\\";
        const std::wstring ue5 = info.savedConfigRoot + L"Windows", ue4 = info.savedConfigRoot + L"WindowsNoEditor";
        if (LeafName(exeDir) == L"WinGDK") {
            info.savedConfigDir = info.savedConfigRoot + L"WinGDK";
        } else {
            bool use5 = info.majorVersion >= 5;
            if (!authoritative) {
                // What the game itself has saved beats a guess (IoStore exists in UE4 too).
                bool saved5 = FileExists(ue5 + L"\\GameUserSettings.ini"), saved4 = FileExists(ue4 + L"\\GameUserSettings.ini");
                if (saved5 != saved4)                      use5 = saved5;
                else if (DirExists(ue5) != DirExists(ue4)) use5 = DirExists(ue5);
                if (use5 != (info.majorVersion >= 5)) { info.majorVersion = use5 ? 5 : 4; info.minorVersion = 0; }
            }
            info.savedConfigDir = use5 ? ue5 : ue4;
        }
    }
    return info;
}

const UEInfo& DetectUnreal() {
    static const UEInfo info = [] {
        wchar_t exe[MAX_PATH * 2] = {};
        GetModuleFileNameW(nullptr, exe, (DWORD)std::size(exe));
        wchar_t local[MAX_PATH] = {};
        if (FAILED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, local))) local[0] = 0;
        return DetectUnrealAt(exe, local);
    }();
    return info;
}

// ---------------------------------------------------------------- Hashing
uint64_t FNV1a64(const void* data, size_t len, uint64_t h) {
    const uint8_t* p = (const uint8_t*)data;
    for (size_t i = 0; i < len; i++) { h ^= p[i]; h *= 1099511628211ULL; }
    return h;
}

} // namespace usc
