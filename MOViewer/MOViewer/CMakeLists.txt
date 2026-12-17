cmake_minimum_required(VERSION 3.20)
project(MOViewer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# 必須在建立任何 target 之前設定，核心庫與 exe 的 CRT 才會一致（WebView2LoaderStatic 需要 /MT）
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)

# ── 可攜核心：解析 + xlsx + 指令層（Windows 以外也能編，用來跑測試）──
add_library(mo_core STATIC
  src/engine.cpp src/gaussian_core.cpp src/xlsx_writer.cpp)
target_include_directories(mo_core PUBLIC src)
if(MSVC)
  target_compile_options(mo_core PRIVATE /W4 /utf-8 /permissive-)
else()
  target_compile_options(mo_core PRIVATE -Wall -Wextra)
endif()

add_executable(core_cli EXCLUDE_FROM_ALL tests/core_cli.cpp)
target_link_libraries(core_cli PRIVATE mo_core)

if(NOT WIN32)
  message(STATUS "非 Windows：只建置 mo_core。可用 `cmake --build . --target core_cli` 建測試用 CLI。")
  return()
endif()

# ── WebView2 SDK（NuGet 套件，第一次設定時自動下載；也可用 -DWEBVIEW2_ROOT=<已解壓路徑> 指定）──
set(WEBVIEW2_VERSION "1.0.2739.15" CACHE STRING "Microsoft.Web.WebView2 NuGet version")
if(NOT WEBVIEW2_ROOT)
  set(WEBVIEW2_ROOT "${CMAKE_BINARY_DIR}/_deps/webview2")
  if(NOT EXISTS "${WEBVIEW2_ROOT}/build/native/include/WebView2.h")
    set(_zip "${CMAKE_BINARY_DIR}/_deps/webview2.zip")
    message(STATUS "下載 Microsoft.Web.WebView2 ${WEBVIEW2_VERSION} ...")
    file(DOWNLOAD
      "https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/${WEBVIEW2_VERSION}/microsoft.web.webview2.${WEBVIEW2_VERSION}.nupkg"
      "${_zip}" STATUS _st TLS_VERIFY ON)
    list(GET _st 0 _code)
    if(NOT _code EQUAL 0)
      message(FATAL_ERROR "下載 WebView2 SDK 失敗：${_st}\n"
        "請手動下載 nupkg、解壓縮，然後加上 -DWEBVIEW2_ROOT=<解壓路徑> 重新設定。")
    endif()
    file(ARCHIVE_EXTRACT INPUT "${_zip}" DESTINATION "${WEBVIEW2_ROOT}")
  endif()
endif()

if(CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "ARM64")
  set(_arch arm64)
elseif(CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "X86")
  set(_arch x86)
else()
  set(_arch x64)
endif()

# 靜態連結 CRT + WebView2LoaderStatic → 單一 exe，不需要另附 WebView2Loader.dll
add_executable(MOViewer WIN32 src/main.cpp src/app.rc)
set_source_files_properties(src/app.rc PROPERTIES OBJECT_DEPENDS "${CMAKE_SOURCE_DIR}/ui/index.html")
target_include_directories(MOViewer PRIVATE "${WEBVIEW2_ROOT}/build/native/include")
target_compile_definitions(MOViewer PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(MOViewer PRIVATE /W4 /utf-8 /permissive- /EHsc)
target_link_libraries(MOViewer PRIVATE mo_core
  "${WEBVIEW2_ROOT}/build/native/${_arch}/WebView2LoaderStatic.lib"
  ole32 oleaut32 shell32 shlwapi user32 advapi32 dwmapi psapi runtimeobject uuid)

# Debug 版：把 ui/ 複製到 exe 旁，改 index.html 後重開程式即可看到變更（不用重編）
add_custom_command(TARGET MOViewer POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/ui" "$<TARGET_FILE_DIR:MOViewer>/ui")
