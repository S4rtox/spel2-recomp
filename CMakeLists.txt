cmake_minimum_required(VERSION 3.25)
project(spel2_recomp LANGUAGES C CXX)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_LINK_DEPENDS_NO_SHARED ON)
enable_testing()

set(SWARC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/build/swarc_src" CACHE PATH "Patched SwARc source directory")
add_subdirectory("${SWARC_DIR}" swarc)

set(SPEL2_GENERATED_DIR "${CMAKE_CURRENT_SOURCE_DIR}/build/generated" CACHE PATH "Lifted C++ directory")
recomp_add_lifted(spel2_lifted "${SPEL2_GENERATED_DIR}")

if(TARGET spel2_lifted)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(DXVK_D3D11 REQUIRED IMPORTED_TARGET dxvk-d3d11)
  pkg_check_modules(DXVK_DXGI REQUIRED IMPORTED_TARGET dxvk-dxgi)
  pkg_check_modules(VKD3D_SHADER REQUIRED IMPORTED_TARGET libvkd3d-shader)

  add_executable(spel2_recomp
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
    src/hle/gfx/d3d11_dxvk.cpp
    $<TARGET_OBJECTS:spel2_lifted>
  )
  target_include_directories(spel2_recomp PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_compile_features(spel2_recomp PRIVATE cxx_std_20)
  target_link_libraries(spel2_recomp PRIVATE
    recomp_win32
    recomp_ucrt
    recomp_xinput
    recomp_dinput8
    recomp_dbghelp
    PkgConfig::DXVK_D3D11
    PkgConfig::DXVK_DXGI
    PkgConfig::VKD3D_SHADER
  )
  # Keep HLE registrar static initializers in linked shared libraries.
  if(NOT APPLE)
    target_link_options(spel2_recomp PRIVATE "LINKER:--no-as-needed")
  endif()
endif()
