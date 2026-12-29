cmake_minimum_required(VERSION 3.25)
project(spel2_recomp LANGUAGES C CXX)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_LINK_DEPENDS_NO_SHARED ON)
enable_testing()

option(SPEL2_FAST_FP "Use native IEEE-754 hardware FP fast path for lifted SSE code" ON)
option(SPEL2_THIN_LTO "Build spel2_lifted and spel2_recomp with ThinLTO (-flto=thin) and -O3" ON)
option(SPEL2_DISABLE_RUNTIME_D3DCOMPILER "Disable runtime libvkd3d-shader fallback (require precompiled DXBC cache)" OFF)
if(ANDROID)
  set(SPEL2_DISABLE_RUNTIME_D3DCOMPILER ON CACHE BOOL "" FORCE)
  add_link_options(-Wl,-z,max-page-size=16384 -Wl,-z,common-page-size=16384)
endif()

set(RECOMP_LIFT_NONCALL_EXCEPTIONS OFF CACHE BOOL "" FORCE)
set(SWARC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/build/swarc_src" CACHE PATH "Patched SwARc source directory")
add_subdirectory("${SWARC_DIR}" swarc)

if(NOT CMAKE_CROSSCOMPILING)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(VKD3D_SHADER REQUIRED IMPORTED_TARGET libvkd3d-shader)
  add_executable(spel2_precompile_dxbc
    src/shaders/precompile_dxbc.cpp
    src/shaders/dxbc_cache.cpp
  )
  target_include_directories(spel2_precompile_dxbc PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_compile_features(spel2_precompile_dxbc PRIVATE cxx_std_20)
  target_link_libraries(spel2_precompile_dxbc PRIVATE PkgConfig::VKD3D_SHADER)
endif()

set(SPEL2_RUNTIME_SOURCES
  src/main.cpp
  src/hle/memory_39bit.cpp
  src/hle/win32_fs.cpp
  src/hle/win32_gaps.cpp
  src/hle/user32_gaps.cpp
  src/hle/ucrt_gaps.cpp
  src/hle/vcruntime_gaps.cpp
  src/hle/msvcp140_gaps.cpp
  src/hle/steam_stub.cpp
  src/hle/discord_stub.cpp
  src/hle/fmod_bridge.cpp
  src/hle/input_sdl3.cpp
  src/hle/gfx/d3d11_dxvk.cpp
  src/shaders/dxbc_cache.cpp
)

if(ANDROID)
  set(SPEL2_ANDROID_SYSROOT "${CMAKE_CURRENT_SOURCE_DIR}/build/android/sysroot" CACHE PATH "Staged Android sysroot (SDL3 + dxvk-native)")
  set(SPEL2_ANDROID_MARCH "armv8.2-a+dotprod+rcpc" CACHE STRING "ARM64 -march target for Android build")
  find_library(ANDROID_DXVK_D3D11 dxvk_d3d11 PATHS "${SPEL2_ANDROID_SYSROOT}/lib" NO_DEFAULT_PATH REQUIRED)
  find_library(ANDROID_DXVK_DXGI dxvk_dxgi PATHS "${SPEL2_ANDROID_SYSROOT}/lib" NO_DEFAULT_PATH REQUIRED)

  foreach(_rt recomp_base recomp_log recomp_x86 recomp_x87 recomp_pe recomp_win32 recomp_ucrt)
    if(TARGET ${_rt})
      target_compile_options(${_rt} PRIVATE -O3 "-march=${SPEL2_ANDROID_MARCH}")
    endif()
  endforeach()

  # Clean-room object targets (can be built on CI with zero Spel2.exe / generated/).
  add_library(spel2_runtime_objs OBJECT ${SPEL2_RUNTIME_SOURCES} src/android_jni.cpp)
  set_target_properties(spel2_runtime_objs PROPERTIES POSITION_INDEPENDENT_CODE ON)
  target_include_directories(spel2_runtime_objs PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${SWARC_DIR}/src"
    "${SWARC_DIR}/platforms/win32/src"
    "${SPEL2_ANDROID_SYSROOT}/include"
    "${SPEL2_ANDROID_SYSROOT}/include/dxvk"
    "${SPEL2_ANDROID_SYSROOT}/include/dxvk/windows"
    "${SPEL2_ANDROID_SYSROOT}/include/dxvk/directx"
  )
  target_compile_features(spel2_runtime_objs PRIVATE cxx_std_20)
  target_compile_definitions(spel2_runtime_objs PRIVATE
    SPEL2_DISABLE_RUNTIME_D3DCOMPILER=1
    DXVK_WSI_SDL3=1
  )
  target_compile_options(spel2_runtime_objs PRIVATE "-march=${SPEL2_ANDROID_MARCH}")

  add_library(spel2_lifted_table_obj OBJECT "${SWARC_DIR}/src/x86/lifted_table.cpp")
  set_target_properties(spel2_lifted_table_obj PROPERTIES POSITION_INDEPENDENT_CODE ON)
  target_include_directories(spel2_lifted_table_obj PRIVATE "${SWARC_DIR}/src")
  target_compile_features(spel2_lifted_table_obj PRIVATE cxx_std_20)
  target_compile_definitions(spel2_lifted_table_obj PRIVATE
    RECOMP_FAST_FP=2
    RECOMP_INLINE_DISPATCH=1
  )
  target_compile_options(spel2_lifted_table_obj PRIVATE
    -O3 -g0 -fno-strict-aliasing -ffp-contract=off -fno-fast-math -fno-stack-protector
    "-march=${SPEL2_ANDROID_MARCH}"
  )

  if(SPEL2_THIN_LTO AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    find_program(SPEL2_LLD ld.lld)
    if(SPEL2_LLD)
      target_compile_options(spel2_runtime_objs PRIVATE -O3 -flto=thin)
      target_compile_options(spel2_lifted_table_obj PRIVATE -flto=thin)
    endif()
  endif()
endif()

set(SPEL2_GENERATED_DIR "${CMAKE_CURRENT_SOURCE_DIR}/build/generated" CACHE PATH "Lifted C++ directory")
recomp_add_lifted(spel2_lifted "${SPEL2_GENERATED_DIR}")

if(TARGET spel2_lifted)
  if(SPEL2_FAST_FP)
    target_compile_definitions(spel2_lifted PRIVATE RECOMP_FAST_FP=2 RECOMP_INLINE_DISPATCH=1)
  endif()

  if(ANDROID)
    add_library(spel2 SHARED
      $<TARGET_OBJECTS:spel2_runtime_objs>
      $<TARGET_OBJECTS:spel2_lifted>
    )
    target_compile_options(spel2_lifted PRIVATE -fno-stack-protector "-march=${SPEL2_ANDROID_MARCH}")
    if(SPEL2_THIN_LTO AND CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND SPEL2_LLD)
      target_compile_options(spel2_lifted PRIVATE -O3 -flto=thin)
      target_link_options(spel2 PRIVATE -fuse-ld=lld -flto=thin -Wl,--thinlto-jobs=4)
    endif()
    target_link_libraries(spel2 PRIVATE
      recomp_win32
      recomp_ucrt
      "${ANDROID_DXVK_D3D11}"
      "${ANDROID_DXVK_DXGI}"
      log
      android
      dl
    )
    target_link_options(spel2 PRIVATE "LINKER:--no-as-needed")
  else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(DXVK_D3D11 REQUIRED IMPORTED_TARGET dxvk-d3d11)
    pkg_check_modules(DXVK_DXGI REQUIRED IMPORTED_TARGET dxvk-dxgi)
    if(NOT SPEL2_DISABLE_RUNTIME_D3DCOMPILER)
      pkg_check_modules(VKD3D_SHADER REQUIRED IMPORTED_TARGET libvkd3d-shader)
    endif()

    add_executable(spel2_recomp ${SPEL2_RUNTIME_SOURCES} $<TARGET_OBJECTS:spel2_lifted>)
    target_include_directories(spel2_recomp PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_features(spel2_recomp PRIVATE cxx_std_20)
    if(SPEL2_DISABLE_RUNTIME_D3DCOMPILER)
      target_compile_definitions(spel2_recomp PRIVATE SPEL2_DISABLE_RUNTIME_D3DCOMPILER=1)
    endif()
    if(SPEL2_THIN_LTO AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
      find_program(SPEL2_LLD ld.lld)
      if(SPEL2_LLD)
        target_compile_options(spel2_lifted PRIVATE -O3 -flto=thin)
        target_compile_options(spel2_recomp PRIVATE -O3 -flto=thin)
        target_link_options(spel2_recomp PRIVATE -fuse-ld=lld -flto=thin -Wl,--thinlto-jobs=4)
      endif()
    endif()
    target_link_libraries(spel2_recomp PRIVATE
      recomp_win32
      recomp_ucrt
      recomp_dbghelp
      PkgConfig::DXVK_D3D11
      PkgConfig::DXVK_DXGI
    )
    if(NOT SPEL2_DISABLE_RUNTIME_D3DCOMPILER)
      target_link_libraries(spel2_recomp PRIVATE PkgConfig::VKD3D_SHADER)
    endif()
    # Keep HLE registrar static initializers in linked shared libraries.
    if(NOT APPLE)
      target_link_options(spel2_recomp PRIVATE "LINKER:--no-as-needed")
    endif()
  endif()
endif()
