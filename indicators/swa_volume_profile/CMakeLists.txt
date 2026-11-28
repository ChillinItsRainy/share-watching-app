# SPDX-License-Identifier: Apache-2.0
# Indicator script project (SWA Indicator Profile). Built by SWA's BuildService:
#   cmake -S <script> -B <build> -G Ninja -DCMAKE_PREFIX_PATH=<sdk> && cmake --build <build>
cmake_minimum_required(VERSION 3.24)
project(swa_volume_profile LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
find_package(TradingFramework CONFIG REQUIRED)
if(NOT SWA_PLUGIN_TARGET)
  set(SWA_PLUGIN_TARGET swa_volume_profile)
endif()
ntf_add_study_plugin(${SWA_PLUGIN_TARGET} SOURCES plugin.cpp study.hpp INDICATOR_PROFILE)
