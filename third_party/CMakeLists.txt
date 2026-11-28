# SPDX-License-Identifier: Apache-2.0
# Vendored permissive dependencies (see THIRD_PARTY_NOTICES.md).

# nlohmann/json 3.12.0 (MIT), header-only.
add_library(swa_nlohmann_json INTERFACE)
target_include_directories(swa_nlohmann_json INTERFACE
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/nlohmann/include>
  $<INSTALL_INTERFACE:sdk/include>)
add_library(nlohmann_json::nlohmann_json ALIAS swa_nlohmann_json)

# SQLite 3.54.1 amalgamation (public domain) with WAL and FTS5.
add_library(swa_sqlite3 STATIC sqlite/sqlite3.c)
target_include_directories(swa_sqlite3 PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/sqlite)
target_compile_definitions(swa_sqlite3 PRIVATE
  SQLITE_ENABLE_FTS5 SQLITE_THREADSAFE=1 SQLITE_DEFAULT_WAL_SYNCHRONOUS=1 SQLITE_DQS=0
  SQLITE_OMIT_LOAD_EXTENSION SQLITE_DEFAULT_FOREIGN_KEYS=1)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(swa_sqlite3 PRIVATE -w)
endif()
set_target_properties(swa_sqlite3 PROPERTIES POSITION_INDEPENDENT_CODE ON)

# Catch2 v3.16.1 amalgamated (BSL-1.0).
if(SWA_BUILD_TESTS)
  add_library(swa_catch2 STATIC catch2/catch_amalgamated.cpp)
  target_include_directories(swa_catch2 PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/catch2)
endif()
if(SWA_BUILD_TESTS)
  # Variant without Catch2's main() for test runners that need a Qt event loop.
  add_library(swa_catch2_nomain STATIC catch2/catch_amalgamated.cpp)
  target_include_directories(swa_catch2_nomain PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/catch2)
  target_compile_definitions(swa_catch2_nomain PUBLIC CATCH_AMALGAMATED_CUSTOM_MAIN)
endif()
