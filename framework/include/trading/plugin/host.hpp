// SPDX-License-Identifier: Apache-2.0
// NTF plugin host side (layer 8): loading modules and wrapping them as IExternalStudy (NTF §14.4).
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "trading/core/result.hpp"
#include "trading/runtime/engine.hpp"

namespace trading::plugin {

// The host applies its trust gate (NTF §14.5) before calling load(); `trusted` records the result.
struct TrustDecision {
    bool trusted{false};
    std::string reason;
};

namespace detail {
struct ModuleHandle;
}

class PluginModule {
public:
    PluginModule() = default;
    static Result<PluginModule> load(std::string_view path_utf8, const TrustDecision& trust);

    bool valid() const noexcept { return m_ != nullptr; }
    std::string_view name() const noexcept;
    std::uint32_t version() const noexcept;
    const std::string& descriptor_json() const noexcept;  // from a probe handle
    const std::string& path() const noexcept;
    // Number of live studies created from this module (unload is refused while > 0).
    long use_count() const noexcept;
    std::shared_ptr<detail::ModuleHandle> handle() const noexcept { return m_; }

private:
    std::shared_ptr<detail::ModuleHandle> m_;
};

Result<std::unique_ptr<IExternalStudy>> make_plugin_study(const PluginModule& module);
Result<StudyHandle> create_plugin_study(Engine& engine, const PluginModule& module, const StudyConfig& config);

}  // namespace trading::plugin
