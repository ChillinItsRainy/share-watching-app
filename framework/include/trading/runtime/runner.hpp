// SPDX-License-Identifier: Apache-2.0
// NTF runtime: StudyRunner executes one IStudy over bar events, with realtime rollback, output
// batching and alert evaluation (NTF spec §7.3–7.8). It is the core shared by in-process studies
// and by the plugin export adapter.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "trading/chart/chart.hpp"
#include "trading/core/json.hpp"
#include "trading/core/result.hpp"
#include "trading/data/market_data.hpp"
#include "trading/runtime/study.hpp"

namespace trading::runtime {

enum class InputEventType : std::uint32_t { BarOpen = 1, BarUpdate = 2, BarClose = 3, Tick = 4 };

inline constexpr std::uint32_t kEventRealtime = 1u << 0;
inline constexpr std::uint32_t kEventLastHistoryBar = 1u << 1;
inline constexpr std::uint32_t kEventLastDatasetBar = 1u << 2;

struct InputEvent {
    InputEventType type{InputEventType::BarClose};
    std::uint32_t flags{0};
    Timestamp timestamp{0};
    std::uint64_t sequence{0};
    data::Bar bar;
};

using StudyFactory = std::function<std::unique_ptr<IStudy>()>;

struct RunnerLimits {
    std::size_t history_batch_points{4096};  // design §13.4 item 3
    std::size_t max_diagnostics{500};
};

class StudyRunner {
public:
    StudyRunner(StudyFactory factory, std::string study_id, std::uint32_t version);
    ~StudyRunner();
    StudyRunner(const StudyRunner&) = delete;
    StudyRunner& operator=(const StudyRunner&) = delete;

    // Plugin configure JSON: {inputs, context, symbol_info, engine:{tzdata_path,...}}.
    Result<void> configure(const Json& config);
    // Descriptor of the configured study; before configure, of a probe with default inputs.
    Result<Json> describe();
    Result<void> on_event(const InputEvent& event, chart::OutputSink& sink);
    Result<void> reset(ResetReason reason);

    bool configured() const noexcept { return configured_; }
    std::int64_t bar_count() const noexcept;
    const std::string& study_id() const noexcept { return study_id_; }
    void set_indicator_profile(bool on) noexcept { indicator_profile_ = on; }
    void set_limits(RunnerLimits l) noexcept { limits_ = l; }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    StudyFactory factory_;
    std::string study_id_;
    std::uint32_t version_;
    bool configured_{false};
    bool indicator_profile_{false};
    RunnerLimits limits_;
};

// Builds the descriptor JSON (schema docs/api/schemas/plugin_descriptor_v1.json).
Json descriptor_json(const detail::StudyCore& core, std::string_view id, std::uint32_t version);

// Shared tz database cache (one per tzdata directory per module).
const time::TzDatabase* shared_tz_database(const std::string& directory);

}  // namespace trading::runtime
