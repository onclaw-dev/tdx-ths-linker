cmake_minimum_required(VERSION 3.20)
project(onclaw_tdx_ths VERSION 0.2.7 LANGUAGES CXX)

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
  native/core/ths_auth.cpp
  native/core/ths_session.cpp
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
target_link_libraries(onclaw_tdx_ths_core PUBLIC user32 kernel32 windowsapp winhttp crypt32 bcrypt shell32 advapi32 ole32)

function(add_linker_agent name)
  add_executable(${name} WIN32
    native/agent/main.cpp
    native/agent/http_transport.cpp
    native/agent/agent.rc
  )
  target_link_libraries(${name} PRIVATE onclaw_tdx_ths_core ws2_32 shell32 advapi32)
  target_compile_options(${name} PRIVATE /utf-8 /EHsc)
  target_compile_definitions(${name} PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    ONCLAW_TDX_THS_VERSION="${ONCLAW_TDX_THS_VERSION}"
  )
endfunction()

if(ONCLAW_BUILD_AGENT)
  add_linker_agent(onclaw-tdx-ths-agent)
endif()

if(ONCLAW_BUILD_TESTS)
  enable_testing()
  add_executable(ths_session_test native/core/ths_session_test.cpp)
  target_link_libraries(ths_session_test PRIVATE onclaw_tdx_ths_core)
  target_compile_options(ths_session_test PRIVATE /utf-8 /EHsc)
  add_test(NAME ths_session_test COMMAND ths_session_test)
  if(ONCLAW_BUILD_AGENT)
    add_linker_agent(sector_test_agent)
    target_sources(sector_test_agent PRIVATE native/core/ths_session.cpp)
    target_compile_definitions(sector_test_agent PRIVATE ONCLAW_TEST_SESSION_ROOT)
    find_package(Python3 3.9 COMPONENTS Interpreter REQUIRED)
    add_test(NAME sector_lifetime_test
      COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/native/agent/sector_lifetime_test.py"
              $<TARGET_FILE:sector_test_agent>)
    set_tests_properties(sector_lifetime_test PROPERTIES SKIP_RETURN_CODE 77 RUN_SERIAL TRUE)
  endif()
  add_executable(sectors_test native/core/sectors_test.cpp native/core/tdx_file_sectors_test.cpp native/core/ths_session.cpp)
  target_compile_definitions(sectors_test PRIVATE ONCLAW_TEST_SESSION_ROOT NOMINMAX WIN32_LEAN_AND_MEAN)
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
