# UEShaderCache 1.1 — plan

**What and why.** 1.0 caches PSOs, but it can also remove a player's own settings, corrupt
`Engine.ini`, and it does not build with Ubuntu 24.04's MinGW. 1.1 makes it safe and buildable,
and lets players see whether it is helping.

One fact shapes the scope: many D3D12 drivers already have a Windows-managed shader disk cache.
The pipeline library mainly helps when that cache is cleared, and it cannot remove first-run stutter.

| # | Step | Files | Test |
|---|------|-------|------|
| 1 | Build on MinGW 11 (fetch pinned newer D3D12 headers) | CMakeLists.txt | clean x64 and x86 builds |
| 2 | Full exe name in cache file name; adopt the old file | d3d12_cache.cpp | smoke: file name, hit after rename |
| 3 | `Engine.ini`: user's values win; UTF-16/BOM safe; never overwrite an unreadable file; keep read-only; missing END marker keeps text | engine_ini.*, ue_cvars.cpp | unit |
| 4 | `InjectCVars=0` / `Enabled=0` remove what was added | ue_cvars.cpp, dllmain.cpp | unit + smoke |
| 5 | Texture pool left alone unless `TexturePoolMB` is set | ue_cvars.cpp, common.* | unit |
| 6 | Ignore struct padding in PSO hash (same names as 1.0 for zeroed structs) | pso_hash.* | unit + smoke |
| 7 | Fix DEPTH_STENCIL2 id (26); support serialized root signature | pso_hash.cpp | unit + smoke |
| 8 | Lock same-PSO loads; load the library once; exit waits for a running save; save when idle | d3d12_cache.cpp | smoke (threads) |
| 9 | Project names containing `-Win`; correct a wrong UE4/UE5 guess from saved settings | common.cpp | unit |
| 10 | Inline ini comments, true/false, range limits | common.cpp | unit |
| 11 | No unload with live hooks; no blocking locks while the process dies | dllmain.cpp, d3d12_cache.cpp | smoke exit |
| 12 | Stats with compile time on every exit path; report the Windows disk cache | d3d12_cache.cpp | smoke log |
| 13 | Unit and smoke tests, CI for MSVC and MinGW | tests/, .github/ | — |

**Not included.** Replaying recorded PSOs at startup (large, needs real-hardware testing),
DX11 or Vulkan caching, anti-cheat handling, changes to the GC values.
