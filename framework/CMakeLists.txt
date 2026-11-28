# SPDX-License-Identifier: Apache-2.0
# Native C++ Trading Framework (NTF): trading_core, the indicator SDK and the plugin helper.

set(NTF_SOURCES
  src/core/core.cpp
  src/time/timeframe.cpp
  src/time/tz.cpp
  src/time/session.cpp
  src/data/market_data.cpp
  src/series/ops.cpp
  src/ta/ta.cpp
  src/inputs/inputs.cpp
  src/chart/chart.cpp
  src/runtime/study.cpp
  src/runtime/runner.cpp
  src/runtime/engine.cpp
  src/plugin/export_adapter.cpp
  src/plugin/host.cpp
)

add_library(trading_core STATIC ${NTF_SOURCES})
add_library(Trading::trading_core ALIAS trading_core)
target_include_directories(trading_core PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:sdk/include>)
target_link_libraries(trading_core PUBLIC swa_nlohmann_json)
target_compile_features(trading_core PUBLIC cxx_std_20)
set_target_properties(trading_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
find_package(Threads REQUIRED)
target_link_libraries(trading_core PUBLIC Threads::Threads)
if(UNIX)
  target_link_libraries(trading_core PUBLIC ${CMAKE_DL_LIBS})
endif()

# ------------------------------------------------------------------ indicator SDK (build tree)
# A study plugin project does: find_package(TradingFramework CONFIG REQUIRED) with
# CMAKE_PREFIX_PATH pointing at ${NTF_SDK_DIR}, then ntf_add_study_plugin(<target> SOURCES ...).
set(NTF_SDK_DIR ${CMAKE_BINARY_DIR}/sdk CACHE INTERNAL "Build-tree indicator SDK")
set(NTF_SDK_CMAKE_DIR ${NTF_SDK_DIR}/lib/cmake/TradingFramework)
export(TARGETS trading_core swa_nlohmann_json NAMESPACE Trading:: FILE ${NTF_SDK_CMAKE_DIR}/TradingFrameworkTargets.cmake)
set(NTF_SDK_CXX_COMPILER "${CMAKE_CXX_COMPILER}")
set(NTF_SDK_CXX_COMPILER_ID "${CMAKE_CXX_COMPILER_ID}")
set(NTF_SDK_CXX_COMPILER_VERSION "${CMAKE_CXX_COMPILER_VERSION}")
configure_file(cmake/TradingFrameworkConfig.cmake.in ${NTF_SDK_CMAKE_DIR}/TradingFrameworkConfig.cmake @ONLY)
configure_file(cmake/NtfStudyPlugin.cmake ${NTF_SDK_CMAKE_DIR}/NtfStudyPlugin.cmake COPYONLY)

include(cmake/NtfStudyPlugin.cmake)

# Relocatable SDK (component "sdk"). The app's build also installs it into <bin>/sdk, so a copied
# bin folder can build indicator scripts on a PC that has a compatible toolchain.
install(TARGETS trading_core swa_nlohmann_json EXPORT TradingFrameworkTargets
  ARCHIVE DESTINATION sdk/lib COMPONENT sdk LIBRARY DESTINATION sdk/lib COMPONENT sdk)
install(DIRECTORY include/ DESTINATION sdk/include COMPONENT sdk)
install(DIRECTORY ${PROJECT_SOURCE_DIR}/third_party/nlohmann/include/ DESTINATION sdk/include COMPONENT sdk)
install(EXPORT TradingFrameworkTargets NAMESPACE Trading:: DESTINATION sdk/lib/cmake/TradingFramework COMPONENT sdk)
install(FILES ${NTF_SDK_CMAKE_DIR}/TradingFrameworkConfig.cmake cmake/NtfStudyPlugin.cmake
  DESTINATION sdk/lib/cmake/TradingFramework COMPONENT sdk)
