cmake_minimum_required(VERSION 3.20)
project(onclaw_tdx_ths VERSION 0.2.5 LANGUAGES CXX)

if(NOT WIN32)
  message(FATAL_ERROR "onclaw-tdx-ths currently supports Windows only")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(ONCLAW_TDX_THS_VERSION "${PROJECT_VERSION}" CACHE STRING "Agent version")
option(ONCLAW_BUILD_AGENT "Build the Web Agent executable" ON)
option(ONCLAW_BUILD_TESTS "Build native tests" OFF)

if(MSVC AND NOT DEFINED CMAKE_MSVC_RUNTIME_LIBRARY)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

add_library(onclaw_tdx_ths_core STATIC
  native/core/sectors.cpp
  native/core/sector_providers.cpp
  native/core/tdx_file_sectors.cpp
  native/core/linker_runtime.cpp
  native/core/linker.cpp
  native/core/module_scanner.cpp
  native/core/tdx_linker.cpp
  native/core/ths_linker.cpp
)
target_include_directories(onclaw_tdx_ths_core PUBLIC native/core)
target_compile_definitions(onclaw_tdx_ths_core PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
# In C++17, the C++/WinRT headers exposed by sectors.h include <experimental/coroutine>.
# MSVC 14.52 requires this opt-in until we can use standard C++20 coroutines.
target_compile_definitions(onclaw_tdx_ths_core PUBLIC
  $<$<COMPILE_LANG_AND_ID:CXX,MSVC>:_SILENCE_EXPERIMENTAL_COROUTINE_DEPRECATION_WARNINGS>
)
target_compile_options(onclaw_tdx_ths_core PRIVATE /utf-8 /EHsc)
target_link_libraries(onclaw_tdx_ths_core PUBLIC user32 kernel32 windowsapp winhttp)

if(ONCLAW_BUILD_AGENT)
  add_executable(onclaw-tdx-ths-agent WIN32
    native/agent/main.cpp
    native/agent/http_transport.cpp
    native/agent/agent.rc
  )
  target_link_libraries(onclaw-tdx-ths-agent PRIVATE onclaw_tdx_ths_core ws2_32 shell32 advapi32)
  target_compile_options(onclaw-tdx-ths-agent PRIVATE /utf-8 /EHsc)
  target_compile_definitions(onclaw-tdx-ths-agent PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    ONCLAW_TDX_THS_VERSION="${ONCLAW_TDX_THS_VERSION}"
  )
endif()

if(ONCLAW_BUILD_TESTS)
  enable_testing()
  add_executable(sectors_test native/core/sectors_test.cpp native/core/tdx_file_sectors_test.cpp)
  target_link_libraries(sectors_test PRIVATE onclaw_tdx_ths_core)
  target_compile_options(sectors_test PRIVATE /utf-8 /EHsc)
  add_test(NAME sectors_test COMMAND sectors_test)
  add_executable(onclaw_tdx_ths_runtime_test native/core/linker_runtime_test.cpp)
  target_link_libraries(onclaw_tdx_ths_runtime_test PRIVATE onclaw_tdx_ths_core)
  target_compile_options(onclaw_tdx_ths_runtime_test PRIVATE /utf-8 /EHsc)
  add_test(NAME onclaw_tdx_ths_runtime_test COMMAND onclaw_tdx_ths_runtime_test)
  add_executable(onclaw_tdx_ths_http_transport_test
    native/agent/http_transport.cpp
    native/agent/http_transport_test.cpp
  )
  target_include_directories(onclaw_tdx_ths_http_transport_test PRIVATE native/agent)
  target_link_libraries(onclaw_tdx_ths_http_transport_test PRIVATE ws2_32)
  target_compile_options(onclaw_tdx_ths_http_transport_test PRIVATE /utf-8 /EHsc)
  target_compile_definitions(onclaw_tdx_ths_http_transport_test PRIVATE
    WIN32_LEAN_AND_MEAN NOMINMAX)
  add_test(NAME onclaw_tdx_ths_http_transport_test
    COMMAND onclaw_tdx_ths_http_transport_test)
endif()
