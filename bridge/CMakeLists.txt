cmake_minimum_required(VERSION 3.20)
project(creo_bridge C CXX)

# ---------------------------------------------------------------------------
# Creo install (read-only). Set by scripts/set_creo_env.ps1, or pass
#   -DCREO_COMMON_FILES="C:/Program Files/PTC/Creo 13.4.1.0/Common Files"
# ---------------------------------------------------------------------------
if(NOT CREO_COMMON_FILES)
  if(DEFINED ENV{CREO_COMMON_FILES})
    file(TO_CMAKE_PATH "$ENV{CREO_COMMON_FILES}" CREO_COMMON_FILES)
  else()
    message(FATAL_ERROR "CREO_COMMON_FILES not set. Run scripts/set_creo_env.ps1 first.")
  endif()
endif()

set(PROTK_ROOT    "${CREO_COMMON_FILES}/protoolkit")
set(PROTK_INCLUDE "${PROTK_ROOT}/includes")
set(PROTK_LIBDIR  "${PROTK_ROOT}/x86e_win64/obj")

foreach(f "${PROTK_INCLUDE}/ProToolkit.h" "${PROTK_LIBDIR}/protoolkit_NU.lib")
  if(NOT EXISTS "${f}")
    message(FATAL_ERROR "Pro/TOOLKIT file not found: ${f}")
  endif()
endforeach()

# Creo 13 Toolkit requires the VS 2022 toolset, x64, static CRT (libcmt).
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "Pro/TOOLKIT needs a 64-bit (x64) build environment.")
endif()
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Compile settings shared by all Toolkit code (flags from PTC's make_* files)
add_library(protk_settings INTERFACE)
target_include_directories(protk_settings INTERFACE "${PROTK_INCLUDE}")
target_compile_definitions(protk_settings INTERFACE PRO_MACHINE=36 PRO_OS=4 _WSTDIO_DEFINED _CRT_SECURE_NO_WARNINGS)
target_compile_options(protk_settings INTERFACE /GS /fp:precise)

set(PROTK_SYSLIBS kernel32 user32 wsock32 advapi32 mpr winspool netapi32 psapi gdi32 shell32 comdlg32 ole32 ws2_32)

# ---------------------------------------------------------------------------
# creo_bridge.dll - loaded by Creo via protk.dat (PTC make_install "dll" target)
# ---------------------------------------------------------------------------
add_library(creo_bridge SHARED
  src/creo_bridge_dll.c
  src/commands.c
  src/model_ops.c
  src/server_win.c
  third_party/cjson/cJSON.c)          # cJSON v1.7.18, MIT (third_party/cjson/LICENSE)
target_include_directories(creo_bridge PRIVATE third_party/cjson)
target_link_libraries(creo_bridge PRIVATE protk_settings
  "${PROTK_LIBDIR}/protk_dll_NU.lib"
  "${PROTK_LIBDIR}/ucore.lib"
  "${PROTK_LIBDIR}/udata.lib"
  ${PROTK_SYSLIBS})
# Creo looks up these two entry points by name
target_link_options(creo_bridge PRIVATE /EXPORT:user_initialize /EXPORT:user_terminate)

# protk.dat next to the DLL, with absolute paths -> register this file in Creo
file(TO_NATIVE_PATH "${CMAKE_CURRENT_BINARY_DIR}/creo_bridge.dll" BRIDGE_DLL_PATH)
file(TO_NATIVE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/text" BRIDGE_TEXT_DIR)
configure_file(protk.dat.in "${CMAKE_CURRENT_BINARY_DIR}/protk.dat" @ONLY NEWLINE_STYLE CRLF)

# ---------------------------------------------------------------------------
# Phase 0 async spike (kept for reference; async connect times out on this setup)
# ---------------------------------------------------------------------------
add_executable(spike_extrude spike/spike_extrude.c)
target_link_libraries(spike_extrude PRIVATE protk_settings
  "${PROTK_LIBDIR}/protoolkit_NU.lib"
  "${PROTK_LIBDIR}/pt_asynchronous.lib"   # ProEngineerConnect/Disconnect (as in PTC make_async)
  "${PROTK_LIBDIR}/ucore.lib"
  "${PROTK_LIBDIR}/udata.lib"
  ${PROTK_SYSLIBS})
