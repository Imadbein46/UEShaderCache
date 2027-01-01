// UEShaderCache - inject stutter-related console variables into the game's user Engine.ini
//
// Unreal reads %LOCALAPPDATA%\<Project>\Saved\Config\Windows[NoEditor]\Engine.ini very early
// during FConfigCacheIni init, long before the RHI is created - so we must write the file before
// the game gets that far. Ultimate ASI Loader loads .asi plugins from DllMain of a proxy DLL
// (dinput8/version/winmm...) which happens before the game's entry point runs -> we're early enough.
//
// The merge rules (the user's own values win, removal, encodings) live in engine_ini.cpp.

#include "ue_cvars.h"
#include "engine_ini.h"
#include <string>
#include <vector>

namespace usc::ue {

using ini::KV;

static std::vector<KV> BuildCVars(const UEInfo& ue) {
    const Config& c = GetConfig();
    std::vector<KV> v;
    const bool ue5 = ue.majorVersion >= 5;
    const int  minor = ue.minorVersion;

    if (c.uePSOCache) {
        // Unreal's bundled PSO cache (the .stablepc / .upipelinecache files shipped in Content/PipelineCaches)
        v.push_back({"r.ShaderPipelineCache.Enabled", "1"});
        // Record PSOs the game encounters into the user cache so *next* run precompiles them
        v.push_back({"r.ShaderPipelineCache.SaveUserCache", "1"});
        v.push_back({"r.ShaderPipelineCache.LogPSO", "0"});
        v.push_back({"r.ShaderPipelineCache.SaveBoundPSOLog", "0"});
        v.push_back({"r.ShaderPipelineCache.AutoSaveTime", "30"});
        v.push_back({"r.ShaderPipelineCache.SaveAfterPSOsLogged", "0"}); // rely on AutoSaveTime
        // Mask off nothing: precompile all recorded PSOs (0 = ignore game mask)
        v.push_back({"r.ShaderPipelineCache.GameFileMaskEnabled", "0"});
        v.push_back({"r.ShaderPipelineCache.PreCompileMask", "-1"});
        // Reload cache when a new PSO cache file appears (e.g. after DLC)
        v.push_back({"r.ShaderPipelineCache.ReportPSO", "0"});
        v.push_back({"r.ShaderPipelineCache.PrintNewPSODescriptors", "0"});
    }
    if (c.uePrecompileOnLoad) {
        // 0 = paused, 1 = fast (all at once, best done under a loading screen), 2 = background/trickle
        v.push_back({"r.ShaderPipelineCache.StartupMode", "1"});
        // Compile as many as possible per frame while in "fast" mode (ms budget) - stalls are fine on a loading screen
        v.push_back({"r.ShaderPipelineCache.BatchTime", "16.0"});
        v.push_back({"r.ShaderPipelineCache.BatchSize", "50"});
        v.push_back({"r.ShaderPipelineCache.PrecompileBatchTime", "16.0"});
        v.push_back({"r.ShaderPipelineCache.PrecompileBatchSize", "50"});
        v.push_back({"r.ShaderPipelineCache.BackgroundBatchTime", "2.0"});
        v.push_back({"r.ShaderPipelineCache.BackgroundBatchSize", "5"});
        // Let the loading screen wait for precompile to finish rather than hitching in gameplay
        v.push_back({"r.ShaderPipelineCache.ClearOnPrecompileComplete", "0"});
    }
    if (c.ueAsyncCompile) {
        // Compile PSOs on the RHI worker threads instead of the render thread
        v.push_back({"r.AsyncPipelineCompile", "1"});
        v.push_back({"r.CreateShadersOnLoad", "1"});
        // Precompile shaders for materials at load instead of when first drawn
        v.push_back({"r.ShaderPipelineCache.LazyLoadShadersWhenPSOCacheIsPresent", "0"});
        v.push_back({"r.D3D12.PSO.DiskCache", "1"});
        v.push_back({"r.D3D12.PSO.DriverOptimizedDiskCache", "1"});
        v.push_back({"D3D12.PSO.DiskCache", "1"});
        v.push_back({"D3D12.PSO.DriverOptimizedDiskCache", "1"});
    }
    if (ue5 && c.ueDisablePSOPrecacheStall) {
        // UE5.1+ PSO precaching system - compile in the background and skip a draw instead of blocking.
        v.push_back({"r.PSOPrecaching", "1"});
        v.push_back({"r.PSOPrecache.Components", "1"});
        v.push_back({"r.PSOPrecache.Resources", "1"});
        v.push_back({"r.PSOPrecache.GlobalShaders", "1"});
        v.push_back({"r.PSOPrecache.ProxyCreationWhenPSOReady", "1"});
        v.push_back({"r.PSOPrecache.ProxyCreationDelayStrategy", "0"}); // 0 = skip, 1 = use default material
        v.push_back({"r.PSOPrecache.ComputeShadersDuringLoading", "1"});
        v.push_back({"r.PSOPrecache.NaniteShaders", "1"});
        if (minor >= 3) {
            v.push_back({"r.PSOPrecache.MinimalPSOs", "0"});
            v.push_back({"r.PSOPrecache.LoadPSOsFromDisk", "1"});
        }
        v.push_back({"r.SkipDrawOnPSOPrecaching", "1"});
        // 5.x shader library loading
        v.push_back({"r.ShaderLibrary.PrintExtendedStats", "0"});
        v.push_back({"r.ShaderCodeLibrary.SeparateLoadingCache", "1"});
    }
    if (c.ueDisableGCDuringPSO) {
        // Big GC sweeps cause frame spikes; spread them out and make them incremental
        v.push_back({"gc.TimeBetweenPurgingPendingKillObjects", "900"});
        v.push_back({"gc.NumRetriesBeforeForcingGC", "5"});
        v.push_back({"gc.MinDesiredObjectsPerSubTask", "20"});
        v.push_back({"gc.CreateGCClusters", "1"});
        v.push_back({"gc.ActorClusteringEnabled", "1"});
        if (ue5) {
            v.push_back({"gc.IncrementalBeginDestroyEnabled", "1"});
            v.push_back({"gc.AllowIncrementalReachability", "1"});
            v.push_back({"gc.AllowIncrementalGather", "1"});
        }
    }
    if (c.ueStreamingTweaks) {
        // Streaming: spend a bit more CPU per frame on IO instead of hitching later
        v.push_back({"s.AsyncLoadingThreadEnabled", "1"});
        v.push_back({"s.AsyncLoadingTimeLimit", "4.0"});
        v.push_back({"s.LevelStreamingActorsUpdateTimeLimit", "4.0"});
        v.push_back({"s.UnregisterComponentsTimeLimit", "4.0"});
        v.push_back({"s.PriorityAsyncLoadingExtraTime", "8.0"});
        v.push_back({"s.LevelStreamingComponentsRegistrationGranularity", "5"});
        v.push_back({"s.LevelStreamingComponentsUnregistrationGranularity", "5"});
        v.push_back({"r.Streaming.UseAllMips", "0"});
        v.push_back({"r.Streaming.FramesForFullUpdate", "1"});
        v.push_back({"r.Streaming.LimitPoolSizeToVRAM", "1"});
    }
    // Off unless asked for: an unlimited pool (0) can exhaust VRAM on smaller cards.
    if (c.ueTexturePoolMB >= 0)
        v.push_back({"r.Streaming.PoolSize", std::to_string(c.ueTexturePoolMB)});
    return v;
}

// Adds, updates or (with an empty list) removes our settings in one Engine.ini.
bool ApplyEngineIni(const std::wstring& iniPath, const std::vector<KV>& cvars, const std::string& comment) {
    const std::wstring keysPath = iniPath + L".usc.keys";
    const std::wstring bakPath  = iniPath + L".usc.bak";

    std::vector<uint8_t> raw;
    std::string original;
    if (FileExists(iniPath)) {
        if (!ReadFileAll(iniPath, raw)) {
            LOGI("UE: cannot read %s (err %lu) - leaving it untouched", Narrow(iniPath).c_str(), GetLastError());
            return false;
        }
        original.assign(raw.begin(), raw.end());
    }
    std::vector<uint8_t> keysRaw;
    std::string keys;
    if (ReadFileAll(keysPath, keysRaw)) keys.assign(keysRaw.begin(), keysRaw.end());

    ini::Result r = ini::Merge(original, cvars, ini::ParseKeys(keys), comment);
    if (!r.ok) { LOGI("UE: unsupported text encoding in %s - leaving it untouched", Narrow(iniPath).c_str()); return false; }
    for (const auto& k : r.keptUser) LOGV("UE: keeping your own value for %s", k.c_str());
    if (!r.keptUser.empty()) LOGI("UE: %zu CVars already set by you were left as they are", r.keptUser.size());

    if (r.changed) {
        if (GetConfig().ueBackupIni && !original.empty() && !FileExists(bakPath) &&
            original.find("UEShaderCache BEGIN") == std::string::npos)
            WriteFileAtomic(bakPath, original.data(), original.size());

        // A read-only Engine.ini is usually deliberate: lift the flag, write, put it back.
        DWORD attrs = GetFileAttributesW(iniPath.c_str());
        bool readOnly = attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY);
        if (readOnly) SetFileAttributesW(iniPath.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
        bool ok = WriteFileAtomic(iniPath, r.bytes.data(), r.bytes.size());
        DWORD err = GetLastError();
        if (readOnly) SetFileAttributesW(iniPath.c_str(), attrs);
        if (!ok) { LOGI("UE: failed to write %s (err %lu)", Narrow(iniPath).c_str(), err); return false; }
        LOGI("UE: %s %s (%zu CVars)", cvars.empty() ? "removed our settings from" : "wrote", Narrow(iniPath).c_str(), r.injected.size());
    } else if (!cvars.empty()) {
        LOGI("UE: Engine.ini already up to date (%s)", Narrow(iniPath).c_str());
    }

    if (r.injected.empty()) {
        DeleteFileW(keysPath.c_str());
    } else {
        std::string now = ini::SerializeKeys(r.injected);
        if (now != keys) WriteFileAtomic(keysPath, now.data(), now.size());
    }
    return true;
}

void RemoveCVars() {
    const UEInfo& ue = DetectUnreal();
    if (!ue.isUnreal || ue.savedConfigRoot.empty()) return;
    for (const wchar_t* platform : { L"Windows", L"WindowsNoEditor", L"WinGDK" }) {
        std::wstring ini = ue.savedConfigRoot + platform + L"\\Engine.ini";
        if (FileExists(ini)) ApplyEngineIni(ini, {}, "");
    }
}

bool InjectCVars() {
    const Config& c = GetConfig();
    const UEInfo& ue = DetectUnreal();
    if (!c.ueInjectCVars) { RemoveCVars(); return false; }
    if (!ue.isUnreal) { LOGI("UE: game not recognised as Unreal Engine - CVar injection skipped"); return false; }
    if (ue.savedConfigDir.empty()) return false;

    std::vector<KV> cvars = BuildCVars(ue);
    if (cvars.empty()) { RemoveCVars(); return false; }

    EnsureDir(ue.savedConfigDir);
    std::string comment = "Detected Unreal Engine " + std::to_string(ue.majorVersion) + "." +
                          std::to_string(ue.minorVersion) + " - project '" + Narrow(ue.projectName) + "'";
    return ApplyEngineIni(ue.savedConfigDir + L"\\Engine.ini", cvars, comment);
}

} // namespace usc::ue
