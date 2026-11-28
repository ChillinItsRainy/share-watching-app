// SPDX-License-Identifier: Apache-2.0
// NTF runtime: host-facing Engine (NTF spec §7.9). Studies run on a worker pool; each study's
// events are serialised. Outputs reach the host as ordered output-event batches through the
// observer executor (implementation decision recorded in docs/decisions/0004-output-deltas.md).
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "trading/chart/chart.hpp"
#include "trading/core/json.hpp"
#include "trading/core/result.hpp"
#include "trading/data/market_data.hpp"
#include "trading/runtime/runner.hpp"
#include "trading/runtime/study.hpp"

namespace trading {

enum class CorrectionPolicy : std::uint8_t { RecordOnly, ReplayFromAffectedBar };

struct HistoryPolicy {
    enum class Kind : std::uint8_t { FullHistory, BoundedHistory, AutoHistory };
    Kind kind{Kind::FullHistory};
    std::uint64_t max_bars{0};
    static HistoryPolicy full_history() noexcept { return {}; }
    static Result<HistoryPolicy> bounded(std::uint64_t max_bars);
    static Result<HistoryPolicy> automatic(std::uint64_t max_bars);
    Result<void> validate() const;
};

struct EngineConfig {
    ExecutionMode execution_mode{ExecutionMode::HistoricalBatch};
    HistoryPolicy history_policy{HistoryPolicy::full_history()};
    std::uint64_t max_output_bytes{64ull * 1024ull * 1024ull};
    std::uint32_t worker_threads{0};
    std::string tzdata_path;
    CorrectionPolicy correction_policy{CorrectionPolicy::RecordOnly};
    std::int64_t late_event_tolerance_ms{0};
    std::uint32_t slow_event_ms{250};
    std::uint32_t slow_replay_ms{5000};
};

struct StudyConfig {
    data::DataContext data_context;
    data::DataRange range{};
    std::string input_overrides_json{"{}"};
    bool live{true};  // subscribe for realtime events after history
};

struct StudyHandle {
    EngineId engine_id;
    StudyId id;
    std::uint64_t generation{0};
    explicit operator bool() const noexcept { return id.valid(); }
    friend bool operator==(const StudyHandle&, const StudyHandle&) = default;
};

enum class RunState : std::uint8_t { Ready = 1, Running = 2, Paused = 3, Completed = 4, Failed = 5 };

// Runtime interface implemented by the plugin layer (and by the in-process adapter).
class IExternalStudy {
public:
    virtual ~IExternalStudy() = default;
    virtual Result<std::string> describe() = 0;
    virtual Result<void> configure(std::string_view config_json) = 0;
    virtual Result<void> on_event(const runtime::InputEvent& event, std::vector<chart::OutputEvent>& out) = 0;
    virtual Result<void> reset(ResetReason reason) = 0;
};

class InProcessStudy final : public IExternalStudy {
public:
    InProcessStudy(runtime::StudyFactory factory, std::string id, std::uint32_t version);
    Result<std::string> describe() override;
    Result<void> configure(std::string_view config_json) override;
    Result<void> on_event(const runtime::InputEvent& event, std::vector<chart::OutputEvent>& out) override;
    Result<void> reset(ResetReason reason) override;

private:
    runtime::StudyRunner runner_;
};

class IEngineObserver {
public:
    virtual ~IEngineObserver() = default;
    // Descriptor JSON of the configured study (sent once per (re)configuration, before outputs).
    virtual void on_descriptor(StudyHandle, const std::string& descriptor_json) = 0;
    // Ordered output events; `replace_all` means the host must clear the study's outputs first.
    virtual void on_output(StudyHandle, std::uint64_t output_sequence, std::vector<chart::OutputEvent> events,
                           bool replace_all) = 0;
    virtual void on_run_status(StudyHandle, RunState, const Error* error) = 0;
    virtual void on_diagnostic(StudyHandle, const chart::DiagnosticEvent&) = 0;
};

class Engine {
public:
    static Result<Engine> create(EngineConfig config);
    Engine(Engine&&) noexcept;
    Engine& operator=(Engine&&) noexcept;
    Engine(const Engine&) = delete;
    ~Engine();

    Result<void> add_market_data_provider(std::shared_ptr<data::IMarketDataProvider> provider);
    Result<void> set_observer(std::shared_ptr<IEngineObserver> observer,
                              std::shared_ptr<data::Executor> observer_executor);

    template <class T>
    Result<StudyHandle> create_study(const StudyConfig& config) {
        auto factory = [] { return std::unique_ptr<IStudy>(new T()); };
        return create_external_study(std::make_unique<InProcessStudy>(
                                         factory, std::string(StudyDescriptorOf<T>::id), StudyDescriptorOf<T>::version),
                                     config);
    }
    Result<StudyHandle> create_external_study(std::unique_ptr<IExternalStudy> study, const StudyConfig& config);

    Result<void> start(StudyHandle handle);
    Result<void> stop(StudyHandle handle);
    Result<void> destroy_study(StudyHandle handle);
    // Re-runs the study from the first bar (used after data revisions).
    Result<void> replay(StudyHandle handle);
    // Synchronous historical run (tests and tools): returns the final output model.
    Result<chart::OutputModel> run_to_completion(StudyHandle handle);
    Result<void> shutdown();
    const EngineConfig& config() const;
    std::size_t study_count() const;

    struct Impl;  // implementation detail

private:
    Engine() = default;
    std::shared_ptr<Impl> impl_;
};

}  // namespace trading
