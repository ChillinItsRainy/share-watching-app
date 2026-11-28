# SPDX-License-Identifier: Apache-2.0
# ntf_add_study_plugin(<target> SOURCES <files...> [INDICATOR_PROFILE])
#
# Builds a study as an NTF C-ABI v1 plugin module named <target>.ntfplugin.<dll|so|dylib>
# (NTF spec section 14.6): a MODULE library that defines NTF_PLUGIN_IMPLEMENTATION, links
# trading_core statically, hides every symbol except ntf_get_plugin_api_v1 and, with MinGW,
# links the C++ runtime statically so the module does not depend on the host's runtime DLLs.
include_guard(GLOBAL)

# Windows: every plugin module carries a version resource naming the study (enable_language must
# run at file scope).
if(WIN32)
  enable_language(RC)
endif()

function(ntf_add_study_plugin target)
  cmake_parse_arguments(ARG "INDICATOR_PROFILE" "" "SOURCES" ${ARGN})
  if(NOT ARG_SOURCES)
    message(FATAL_ERROR "ntf_add_study_plugin(${target}): SOURCES is required")
  endif()
  add_library(${target} MODULE ${ARG_SOURCES})
  target_compile_features(${target} PRIVATE cxx_std_20)
  target_compile_definitions(${target} PRIVATE NTF_PLUGIN_IMPLEMENTATION)
  if(ARG_INDICATOR_PROFILE)
    target_compile_definitions(${target} PRIVATE NTF_PROFILE_INDICATOR)
  endif()
  if(TARGET Trading::trading_core)
    target_link_libraries(${target} PRIVATE Trading::trading_core)
  else()
    target_link_libraries(${target} PRIVATE trading_core)
  endif()
  set_target_properties(${target} PROPERTIES
    PREFIX ""
    SUFFIX ".ntfplugin${CMAKE_SHARED_MODULE_SUFFIX}"
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON)
  if(MINGW)
    target_link_options(${target} PRIVATE -static -static-libgcc -static-libstdc++)
  endif()
  if(WIN32)
    set(_rc "${CMAKE_CURRENT_BINARY_DIR}/${target}_version.rc")
    set(_q "\"")
    file(WRITE "${_rc}" "#include <windows.h>\n")
    file(APPEND "${_rc}" "VS_VERSION_INFO VERSIONINFO\n FILEVERSION 1,0,0,0\n PRODUCTVERSION 1,0,0,0\n")
    file(APPEND "${_rc}" " FILEOS VOS_NT_WINDOWS32\n FILETYPE VFT_DLL\nBEGIN\n BLOCK ${_q}StringFileInfo${_q}\n BEGIN\n")
    file(APPEND "${_rc}" "  BLOCK ${_q}080904b0${_q}\n  BEGIN\n")
    file(APPEND "${_rc}" "   VALUE ${_q}FileDescription${_q}, ${_q}NTF indicator plugin ${target}${_q}\n")
    file(APPEND "${_rc}" "   VALUE ${_q}ProductName${_q}, ${_q}Share Watching App indicator${_q}\n")
    file(APPEND "${_rc}" "   VALUE ${_q}CompanyName${_q}, ${_q}Share Watching App user script${_q}\n")
    file(APPEND "${_rc}" "   VALUE ${_q}InternalName${_q}, ${_q}${target}${_q}\n")
    file(APPEND "${_rc}" "   VALUE ${_q}OriginalFilename${_q}, ${_q}${target}.ntfplugin.dll${_q}\n")
    file(APPEND "${_rc}" "   VALUE ${_q}LegalCopyright${_q}, ${_q}Apache License 2.0${_q}\n")
    file(APPEND "${_rc}" "  END\n END\n BLOCK ${_q}VarFileInfo${_q}\n BEGIN\n  VALUE ${_q}Translation${_q}, 0x809, 1200\n END\nEND\n")
    target_sources(${target} PRIVATE "${_rc}")
  endif()
endfunction()
