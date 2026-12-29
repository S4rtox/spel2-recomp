cmake_minimum_required(VERSION 3.22)
if(POLICY CMP0091)
  cmake_policy(SET CMP0091 NEW)
endif()
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
project(spel2_portable_host LANGUAGES C CXX)

include(FetchContent)

set(REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")
set(SWARC_DIR "${REPO_ROOT}/build/swarc_src" CACHE PATH "Patched SwARc source directory")

set(ZYDIS_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_DOXYGEN OFF CACHE BOOL "" FORCE)
set(ZYDIS_BUILD_SHARED_LIB OFF CACHE BOOL "" FORCE)
set(ZYCORE_BUILD_SHARED_LIB OFF CACHE BOOL "" FORCE)
FetchContent_Declare(zydis
  GIT_REPOSITORY https://github.com/zyantific/zydis.git
  GIT_TAG a2278f1d254e492f6a6b39f6cb5d1f5d515659dc  # v4.1.1
  GIT_SUBMODULES dependencies/zycore
  GIT_SHALLOW FALSE)
FetchContent_MakeAvailable(zydis)

# Standalone, zero-DLL recomp_lift (no SDL3, LLVM, ffmpeg, or FreeType required).
add_executable(recomp_lift
  "${SWARC_DIR}/tools/lifter_x86/main.cpp"
  "${SWARC_DIR}/tools/lifter_x86/program.cpp"
  "${SWARC_DIR}/tools/lifter_x86/function.cpp"
  "${SWARC_DIR}/tools/lifter_x86/emit.cpp"
  "${SWARC_DIR}/tools/lifter_x86/x87test.cpp"
  "${SWARC_DIR}/platforms/win32/lifter/pe_reader.cpp"
  "${SWARC_DIR}/platforms/win32/src/win32/pe_image.cpp"
  "${SWARC_DIR}/platforms/win32/src/win32/unwind.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/guest_memory_host.cpp"
)
target_include_directories(recomp_lift PRIVATE
  "${SWARC_DIR}/src"
  "${SWARC_DIR}/platforms/win32/src"
  "${SWARC_DIR}/tools/lifter_x86"
)
target_compile_features(recomp_lift PRIVATE cxx_std_20)
target_link_libraries(recomp_lift PRIVATE Zydis)
if(MSVC)
  target_compile_options(recomp_lift PRIVATE
    /O2 /EHsc /D_CRT_SECURE_NO_WARNINGS /DNOMINMAX
    "/FI${CMAKE_CURRENT_SOURCE_DIR}/msvc_compat.h")
endif()

# Standalone spel2_precompile_dxbc (uses d3dcompiler_47.dll on Windows, libvkd3d-shader on Linux).
add_executable(spel2_precompile_dxbc
  "${REPO_ROOT}/src/shaders/precompile_dxbc.cpp"
  "${REPO_ROOT}/src/shaders/dxbc_cache.cpp"
)
target_include_directories(spel2_precompile_dxbc PRIVATE "${REPO_ROOT}/src")
target_compile_features(spel2_precompile_dxbc PRIVATE cxx_std_20)
if(WIN32)
  if(MSVC)
    target_compile_options(spel2_precompile_dxbc PRIVATE /O2 /EHsc /D_CRT_SECURE_NO_WARNINGS /DNOMINMAX)
  endif()
else()
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(VKD3D_SHADER REQUIRED IMPORTED_TARGET libvkd3d-shader)
  target_link_libraries(spel2_precompile_dxbc PRIVATE PkgConfig::VKD3D_SHADER)
endif()
