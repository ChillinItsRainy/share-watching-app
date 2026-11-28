// SPDX-License-Identifier: Apache-2.0
// NTF plugin export adapter: TRADING_EXPORT_PLUGIN(Class) implements the C ABI v1 entry point by
// running the study in an embedded StudyRunner (NTF spec §14.4). Use it in exactly one source file
// of a plugin module; Class must also carry TRADING_REGISTER_STUDY.
#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "trading/plugin/ntf_abi_v1.h"
#include "trading/runtime/runner.hpp"
#include "trading/runtime/study.hpp"

namespace trading::plugin::detail {

struct ExportInfo {
    std::string id;
    std::uint32_t version{1};
    runtime::StudyFactory factory;
    bool indicator_profile{false};
};

// Implemented in trading_core (plugin/export_adapter.cpp).
std::int32_t get_plugin_api(std::uint32_t requested_abi_version, const ntf_plugin_api_v1** out_api,
                            ntf_error_v1* error, const ExportInfo* info);

}  // namespace trading::plugin::detail

#if defined(NTF_PROFILE_INDICATOR)
#define NTF_DETAIL_PROFILE_FLAG true
#else
#define NTF_DETAIL_PROFILE_FLAG false
#endif

#define TRADING_EXPORT_PLUGIN(Class)                                                                     \
    namespace {                                                                                          \
    const ::trading::plugin::detail::ExportInfo& ntf_export_info_() {                                    \
        static const ::trading::plugin::detail::ExportInfo info{                                         \
            std::string(::trading::StudyDescriptorOf<Class>::id), ::trading::StudyDescriptorOf<Class>::version, \
            [] { return std::unique_ptr<::trading::IStudy>(new Class()); }, NTF_DETAIL_PROFILE_FLAG};    \
        return info;                                                                                     \
    }                                                                                                    \
    }                                                                                                    \
    NTF_EXTERN_C NTF_API int32_t NTF_CALL ntf_get_plugin_api_v1(uint32_t requested_abi_version,          \
                                                                const ntf_plugin_api_v1** out_api,       \
                                                                ntf_error_v1* error) {                   \
        return ::trading::plugin::detail::get_plugin_api(requested_abi_version, out_api, error,          \
                                                         &ntf_export_info_());                           \
    }
