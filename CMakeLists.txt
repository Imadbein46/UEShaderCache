cmake_minimum_required(VERSION 3.16)
project(UEShaderCache VERSION 1.1.0 LANGUAGES C CXX RC)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)

# MSVC: one static C runtime for every target, MinHook included, so players need no
# redistributable. Mixing it with the default DLL runtime fails to link on Win32.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

if(NOT WIN32)
    message(FATAL_ERROR "This plugin targets Windows. Use -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake (or i686) to cross compile.")
endif()

# ---- MinHook (vendored, static) -------------------------------------------------------
set(MINHOOK_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook)
add_library(minhook STATIC
    ${MINHOOK_DIR}/src/buffer.c
    ${MINHOOK_DIR}/src/hook.c
    ${MINHOOK_DIR}/src/trampoline.c
    ${MINHOOK_DIR}/src/hde/hde32.c
    ${MINHOOK_DIR}/src/hde/hde64.c)
target_include_directories(minhook PUBLIC ${MINHOOK_DIR}/include)

# ---- D3D12 headers ---------------------------------------------------------------------
# MinGW-w64 older than 12 lacks pipeline libraries (Ubuntu 24.04 ships 11). Fetch two
# pinned, checksummed headers in that case. Offline: -DUSC_D3D12_HEADER_DIR=<dir>.
set(USC_D3D12_HEADER_DIR "" CACHE PATH "Directory with a newer d3d12.h and d3dcommon.h")
if(MINGW AND NOT USC_D3D12_HEADER_DIR)
    include(CheckCXXSourceCompiles)
    check_cxx_source_compiles("#include <windows.h>
        #include <d3d12.h>
        int main() { ID3D12PipelineLibrary1* a = nullptr; ID3D12Device2* b = nullptr; return a || b; }"
        USC_SYSTEM_D3D12_OK)
    if(NOT USC_SYSTEM_D3D12_OK)
        set(USC_D3D12_HEADER_DIR ${CMAKE_BINARY_DIR}/d3d12-headers)
        set(url https://raw.githubusercontent.com/mingw-w64/mingw-w64/v12.0.0/mingw-w64-headers/include)
        file(DOWNLOAD ${url}/d3d12.h ${USC_D3D12_HEADER_DIR}/d3d12.h TLS_VERIFY ON
             EXPECTED_HASH SHA256=736975a5cd80870fbf129c19109270f71f084e759747370ed59692c9653bcccb)
        file(DOWNLOAD ${url}/d3dcommon.h ${USC_D3D12_HEADER_DIR}/d3dcommon.h TLS_VERIFY ON
             EXPECTED_HASH SHA256=7930b1be14441fc5d08af72ffd167b4869f6a8c633642c8ecf0c3c3a6015f10e)
    endif()
endif()
if(USC_D3D12_HEADER_DIR)
    include_directories(BEFORE ${USC_D3D12_HEADER_DIR})
endif()

# ---- Plugin ---------------------------------------------------------------------------
add_library(UEShaderCache SHARED
    src/dllmain.cpp
    src/common.cpp
    src/d3d12_cache.cpp
    src/pso_hash.cpp
    src/engine_ini.cpp
    src/ue_cvars.cpp
    src/dstorage_tune.cpp
    src/version.rc)

target_compile_definitions(UEShaderCache PRIVATE
    UNICODE _UNICODE
    _WIN32_WINNT=0x0A00
    USC_VERSION="${PROJECT_VERSION}")
target_link_libraries(UEShaderCache PRIVATE minhook version dxgi ole32)

set_target_properties(UEShaderCache PROPERTIES
    PREFIX ""
    SUFFIX ".asi"
    OUTPUT_NAME "UEShaderCache")

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(UEShaderCache PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-cast-function-type -fno-exceptions)
    # Fully static: no libgcc/libstdc++/winpthread DLL dependencies
    target_link_options(UEShaderCache PRIVATE -static -static-libgcc -static-libstdc++ -Wl,--gc-sections -s)
    # Stable export name on both x86 (no @-decoration) and x64
    target_link_options(UEShaderCache PRIVATE -Wl,--kill-at)
elseif(MSVC)
    target_compile_options(UEShaderCache PRIVATE /W4 /EHs-c- /GR-)
endif()

install(TARGETS UEShaderCache RUNTIME DESTINATION . LIBRARY DESTINATION .)

# ---- Tests ----------------------------------------------------------------------------
option(USC_BUILD_TESTS "Build the unit tests" OFF)
if(USC_BUILD_TESTS)
    enable_testing()
    add_executable(usc_tests tests/unit.cpp src/common.cpp src/pso_hash.cpp src/engine_ini.cpp src/ue_cvars.cpp)
    target_include_directories(usc_tests PRIVATE src)
    target_compile_definitions(usc_tests PRIVATE UNICODE _UNICODE _WIN32_WINNT=0x0A00)
    target_link_libraries(usc_tests PRIVATE version shell32)
    if(MINGW)
        target_link_options(usc_tests PRIVATE -static)
    endif()
    add_test(NAME unit COMMAND usc_tests)
endif()
