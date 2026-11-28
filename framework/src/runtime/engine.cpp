// SPDX-License-Identifier: Apache-2.0
// Engine: worker pool, per-study strands, provider wiring and observer delivery.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <thread>

#include "trading/runtime/engine.hpp"

namespace trading {

Result<HistoryPolicy> HistoryPolicy::bounded(std::uint64_t max_bars) {
    if (max_bars == 0) return Error(ErrorCode::InvalidArgument, "BoundedHistory needs max_bars > 0", "engine");
    return HistoryPolicy{Kind::BoundedHistory, max_bars};
}
Result<HistoryPolicy> HistoryPolicy::automatic(std::uint64_t max_bars) {
    if (max_bars == 0) return Error(ErrorCode::InvalidArgument, "AutoHistory needs max_bars > 0", "engine");
    return HistoryPolicy{Kind::AutoHistory, max_bars};
}
Result<void> HistoryPolicy::validate() const {
    if (kind == Kind::FullHistory && max_bars != 0)
        return Error(ErrorCode::InvalidConfiguration, "FullHistory must have max_bars == 0", "engine");
    if (kind != Kind::FullHistory && max_bars == 0)
        return Error(ErrorCode::InvalidConfiguration, "max_bars must be > 0", "engine");
    return {};
}

// ---------------------------------------------------------------- InProcessStudy
namespace {
class EventCollector final : public chart::OutputSink {
public:
    explicit EventCollector(std::vector<chart::OutputEvent>& out) : out_(out) {}
    Result<void> emit(const chart::OutputEvent& e) override {
        out_.push_back(e);
        return {};
    }

private:
    std::vector<chart::OutputEvent>& out_;
};
}  // namespace

InProcessStudy::InProcessStudy(runtime::StudyFactory factory, std::string id, std::uint32_t version)
    : runner_(std::move(factory), std::move(id), version) {}

Result<std::string> InProcessStudy::describe() {
    TRADING_TRY_ASSIGN(j, runner_.describe());
    return j.dump();
}
Result<void> InProcessStudy::configure(std::string_view config_json) {
    TRADING_TRY_ASSIGN(j, parse_json(config_json));
    return runner_.configure(j);
}
Result<void> InProcessStudy::on_event(const runtime::InputEvent& event, std::vector<chart::OutputEvent>& out) {
    EventCollector sink(out);
    return runner_.on_event(event, sink);
}
Result<void> InProcessStudy::reset(ResetReason reason) { return runner_.reset(reason); }

// ---------------------------------------------------------------- Engine
namespace {
std::atomic<std::uint64_t> g_engine_ids{1};

struct StudyRec {
    StudyHandle handle;
    StudyConfig config;
    std::unique_ptr<IExternalStudy> ext;
    std::mutex qm;
    std::deque<std::function<void()>> tasks;
    bool scheduled{false};
    std::deque<data::DataEvent> live;
    bool live_scheduled{false};
    std::atomic<bool> stopped{false};
    std::atomic<std::uint64_t> epoch{0};
    std::shared_ptr<data::IMarketDataProvider> provider;
    SubscriptionId sub;
    std::uint64_t seq{0};
    std::uint64_t out_seq{0};
    bool configured{false};
    bool slow_reported{false};
    RunState state{RunState::Ready};
};
}  // namespace

struct Engine::Impl : std::enable_shared_from_this<Engine::Impl> {
    EngineConfig cfg;
    EngineId id;
    std::vector<std::thread> workers;
    std::mutex pm;
    std::condition_variable pcv;
    std::deque<std::function<void()>> pool;
    bool stopping{false};
    std::mutex sm;
    std::map<std::string, std::shared_ptr<data::IMarketDataProvider>> providers;
    std::shared_ptr<IEngineObserver> observer;
    std::shared_ptr<data::Executor> executor;
    std::map<std::uint64_t, std::shared_ptr<StudyRec>> studies;
    std::uint64_t next_study{1};

    void start_workers(unsigned n) {
        for (unsigned i = 0; i < n; ++i)
            workers.emplace_back([this] {
                for (;;) {
                    std::function<void()> job;
                    {
                        std::unique_lock<std::mutex> lock(pm);
                        pcv.wait(lock, [this] { return stopping || !pool.empty(); });
                        if (stopping && pool.empty()) return;
                        job = std::move(pool.front());
                        pool.pop_front();
                    }
                    job();
                }
            });
    }
    void pool_post(std::function<void()> job) {
        {
            std::lock_guard<std::mutex> lock(pm);
            if (stopping) return;
            pool.push_back(std::move(job));
        }
        pcv.notify_one();
    }
    void post(const std::shared_ptr<StudyRec>& s, std::function<void()> task) {
        {
            std::lock_guard<std::mutex> lock(s->qm);
            s->tasks.push_back(std::move(task));
            if (s->scheduled) return;
            s->scheduled = true;
        }
        std::weak_ptr<Impl> self = weak_from_this();
        pool_post([self, s] {
            for (;;) {
                std::function<void()> t;
                {
                    std::lock_guard<std::mutex> lock(s->qm);
                    if (s->tasks.empty()) {
                        s->scheduled = false;
                        return;
                    }
                    t = std::move(s->tasks.front());
                    s->tasks.pop_front();
                }
                t();
            }
        });
    }

    void deliver(const std::shared_ptr<StudyRec>& s, std::vector<chart::OutputEvent>& out, bool replace_all) {
        if (out.empty() && !replace_all) return;
        auto obs = observer;
        auto ex = executor;
        if (!obs || !ex) {
            out.clear();
            return;
        }
        auto payload = std::make_shared<std::vector<chart::OutputEvent>>(std::move(out));
        out.clear();
        const StudyHandle h = s->handle;
        const std::uint64_t seq = ++s->out_seq;
        ex->post([obs, h, seq, payload, replace_all] { obs->on_output(h, seq, std::move(*payload), replace_all); });
    }
    void status(const std::shared_ptr<StudyRec>& s, RunState st, std::optional<Error> err = std::nullopt) {
        s->state = st;
        auto obs = observer;
        auto ex = executor;
        if (!obs || !ex) return;
        const StudyHandle h = s->handle;
        ex->post([obs, h, st, err] { obs->on_run_status(h, st, err ? &*err : nullptr); });
    }
    void diagnostic(const std::shared_ptr<StudyRec>& s, std::uint32_t severity, std::string msg) {
        auto obs = observer;
        auto ex = executor;
        if (!obs || !ex) return;
        chart::DiagnosticEvent d;
        d.severity = severity;
        d.component = "engine";
        d.message = std::move(msg);
        const StudyHandle h = s->handle;
        ex->post([obs, h, d] { obs->on_diagnostic(h, d); });
    }

    Result<std::string> configure_json(const std::shared_ptr<StudyRec>& s, const data::SymbolInfo& si) {
        TRADING_TRY_ASSIGN(inputs, parse_json(s->config.input_overrides_json));
        Json cfgj;
        cfgj["inputs"] = inputs;
        cfgj["context"] = s->config.data_context.to_json();
        cfgj["symbol_info"] = si.to_json();
        cfgj["engine"] = {{"tzdata_path", cfg.tzdata_path},
                          {"correction_policy", cfg.correction_policy == CorrectionPolicy::RecordOnly ? "record_only"
                                                                                                       : "replay_from_affected_bar"}};
        return cfgj.dump();
    }

    // Runs configuration + history. Returns the outputs in `out` (sync mode) or delivers them.
    Result<void> run_history(const std::shared_ptr<StudyRec>& s, std::vector<chart::OutputEvent>* sync_out) {
        const auto epoch = s->epoch.load();
        auto pit = providers.find(s->config.data_context.provider_id);
        if (pit == providers.end())
            return Error(ErrorCode::InvalidConfiguration,
                         "no market-data provider '" + s->config.data_context.provider_id + "'", "engine");
        s->provider = pit->second;
        TRADING_TRY_ASSIGN(si, s->provider->symbol_info(s->config.data_context));
        TRADING_TRY_ASSIGN(cj, configure_json(s, si));
        TRADING_TRY(s->ext->configure(cj));
        s->configured = true;
        TRADING_TRY_ASSIGN(desc, s->ext->describe());
        if (!sync_out && observer && executor) {
            auto obs = observer;
            const StudyHandle h = s->handle;
            executor->post([obs, h, desc] { obs->on_descriptor(h, desc); });
        }
        TRADING_TRY_ASSIGN(bars, s->provider->load_bars(s->config.data_context, s->config.range));
        std::vector<chart::OutputEvent> out;
        bool first_delivery = true;
        const auto t0 = std::chrono::steady_clock::now();
        for (std::size_t i = 0; i < bars.size(); ++i) {
            if (s->stopped.load() || s->epoch.load() != epoch) return {};
            runtime::InputEvent ev;
            ev.type = runtime::InputEventType::BarClose;
            ev.bar = bars[i];
            ev.bar.confirmed = true;
            ev.timestamp = ev.bar.time_open;
            ev.sequence = ++s->seq;
            if (i + 1 == bars.size()) {
                ev.flags |= runtime::kEventLastHistoryBar;
                if (!s->config.live) ev.flags |= runtime::kEventLastDatasetBar;
            }
            auto r = s->ext->on_event(ev, sync_out ? *sync_out : out);
            if (!r) return r;
            if (!sync_out && out.size() >= 512) {
                deliver(s, out, first_delivery);
                first_delivery = false;
            }
        }
        if (!sync_out) deliver(s, out, first_delivery);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        if (!sync_out && ms > cfg.slow_replay_ms)
            diagnostic(s, 3, "history replay took " + std::to_string(ms) + " ms (layer marked slow)");
        return {};
    }

    void process_live(const std::shared_ptr<StudyRec>& s) {
        std::vector<chart::OutputEvent> out;
        for (;;) {
            data::DataEvent ev;
            {
                std::lock_guard<std::mutex> lock(s->qm);
                if (s->live.empty()) {
                    s->live_scheduled = false;
                    break;
                }
                ev = s->live.front();
                s->live.pop_front();
                // Coalesce: skip an update superseded by a newer event for the same bar.
                if (ev.type == data::DataEventType::BarUpdate && !s->live.empty()) {
                    const auto& nx = s->live.front();
                    if ((nx.type == data::DataEventType::BarUpdate || nx.type == data::DataEventType::BarClose) &&
                        nx.bar.time_open == ev.bar.time_open)
                        continue;
                }
            }
            if (s->stopped.load() || !s->configured) continue;
            if (ev.type == data::DataEventType::BarCorrection || ev.type == data::DataEventType::Reset) {
                if (cfg.correction_policy == CorrectionPolicy::ReplayFromAffectedBar || ev.type == data::DataEventType::Reset) {
                    deliver(s, out, false);
                    replay_now(s);
                } else {
                    diagnostic(s, 3, "bar correction recorded (RecordOnly policy)");
                }
                continue;
            }
            if (ev.type == data::DataEventType::EndOfStream) {
                status(s, RunState::Completed);
                continue;
            }
            runtime::InputEvent ie;
            ie.type = ev.type == data::DataEventType::BarOpen    ? runtime::InputEventType::BarOpen
                      : ev.type == data::DataEventType::BarClose ? runtime::InputEventType::BarClose
                                                                 : runtime::InputEventType::BarUpdate;
            ie.flags = runtime::kEventRealtime;
            ie.bar = ev.bar;
            ie.bar.confirmed = ie.type == runtime::InputEventType::BarClose;
            ie.timestamp = ev.bar.time_open;
            ie.sequence = ++s->seq;
            const auto t0 = std::chrono::steady_clock::now();
            auto r = s->ext->on_event(ie, out);
            const auto ms =
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
            if (ms > cfg.slow_event_ms && !s->slow_reported) {
                s->slow_reported = true;
                diagnostic(s, 3, "a realtime event took " + std::to_string(ms) + " ms (layer marked slow)");
            }
            if (!r) {
                deliver(s, out, false);
                status(s, RunState::Failed, r.error());
                s->stopped = true;
                return;
            }
        }
        deliver(s, out, false);
    }

    void replay_now(const std::shared_ptr<StudyRec>& s) {
        auto r = run_history(s, nullptr);
        if (!r) {
            status(s, RunState::Failed, r.error());
            return;
        }
        status(s, s->config.live ? RunState::Running : RunState::Completed);
    }

    void start_now(const std::shared_ptr<StudyRec>& s) {
        status(s, RunState::Running);
        auto r = run_history(s, nullptr);
        if (!r) {
            status(s, RunState::Failed, r.error());
            return;
        }
        if (s->stopped.load()) return;
        if (!s->config.live) {
            status(s, RunState::Completed);
            return;
        }
        std::weak_ptr<Impl> self = weak_from_this();
        std::weak_ptr<StudyRec> ws = s;
        auto sub = s->provider->subscribe(s->config.data_context, [self, ws](const data::DataEvent& ev) {
            auto im = self.lock();
            auto st = ws.lock();
            if (!im || !st || st->stopped.load()) return;
            bool schedule = false;
            {
                std::lock_guard<std::mutex> lock(st->qm);
                st->live.push_back(ev);
                if (st->live.size() > 100000) st->live.pop_front();
                if (!st->live_scheduled) {
                    st->live_scheduled = true;
                    schedule = true;
                }
            }
            if (schedule) im->post(st, [im, st] { im->process_live(st); });
        });
        if (sub) s->sub = sub.value();
        else diagnostic(s, 3, "live subscription failed: " + sub.error().message);
    }
};

Result<Engine> Engine::create(EngineConfig config) {
    TRADING_TRY(config.history_policy.validate());
    if (config.max_output_bytes == 0) return Error(ErrorCode::InvalidConfiguration, "max_output_bytes must be > 0", "engine");
    if (!config.tzdata_path.empty()) {
        time::TzDatabase db(config.tzdata_path);
        if (!db.available())
            return Error(ErrorCode::InvalidConfiguration, "tzdata not found at " + config.tzdata_path, "engine");
    }
    Engine e;
    e.impl_ = std::make_shared<Impl>();
    e.impl_->cfg = config;
    e.impl_->id = EngineId(g_engine_ids++);
    unsigned n = config.worker_threads ? config.worker_threads : std::max(1u, std::thread::hardware_concurrency());
    e.impl_->start_workers(n);
    return e;
}

Engine::Engine(Engine&&) noexcept = default;
Engine& Engine::operator=(Engine&&) noexcept = default;
Engine::~Engine() {
    if (impl_) (void)shutdown();
}

const EngineConfig& Engine::config() const { return impl_->cfg; }

std::size_t Engine::study_count() const {
    std::lock_guard<std::mutex> lock(impl_->sm);
    return impl_->studies.size();
}

Result<void> Engine::add_market_data_provider(std::shared_ptr<data::IMarketDataProvider> provider) {
    if (!provider) return Error(ErrorCode::InvalidArgument, "null provider", "engine");
    std::lock_guard<std::mutex> lock(impl_->sm);
    const std::string id(provider->provider_id());
    if (impl_->providers.count(id)) return Error(ErrorCode::InvalidConfiguration, "duplicate provider '" + id + "'", "engine");
    impl_->providers[id] = std::move(provider);
    return {};
}

Result<void> Engine::set_observer(std::shared_ptr<IEngineObserver> observer, std::shared_ptr<data::Executor> executor) {
    std::lock_guard<std::mutex> lock(impl_->sm);
    impl_->observer = std::move(observer);
    impl_->executor = std::move(executor);
    return {};
}

Result<StudyHandle> Engine::create_external_study(std::unique_ptr<IExternalStudy> study, const StudyConfig& config) {
    if (!study) return Error(ErrorCode::InvalidArgument, "null study", "engine");
    auto rec = std::make_shared<StudyRec>();
    rec->config = config;
    rec->ext = std::move(study);
    std::lock_guard<std::mutex> lock(impl_->sm);
    rec->handle = StudyHandle{impl_->id, StudyId(impl_->next_study++), 1};
    impl_->studies[rec->handle.id.value()] = rec;
    return rec->handle;
}

namespace {
std::shared_ptr<StudyRec> find(Engine::Impl* im, StudyHandle h) {
    std::lock_guard<std::mutex> lock(im->sm);
    if (h.engine_id != im->id) return nullptr;
    auto it = im->studies.find(h.id.value());
    return it == im->studies.end() ? nullptr : it->second;
}
}  // namespace

Result<void> Engine::start(StudyHandle handle) {
    auto s = find(impl_.get(), handle);
    if (!s) return Error(ErrorCode::InvalidArgument, "unknown study handle", "engine");
    auto im = impl_;
    impl_->post(s, [im, s] { im->start_now(s); });
    return {};
}

Result<void> Engine::replay(StudyHandle handle) {
    auto s = find(impl_.get(), handle);
    if (!s) return Error(ErrorCode::InvalidArgument, "unknown study handle", "engine");
    ++s->epoch;
    auto im = impl_;
    impl_->post(s, [im, s] { im->replay_now(s); });
    return {};
}

Result<void> Engine::stop(StudyHandle handle) {
    auto s = find(impl_.get(), handle);
    if (!s) return Error(ErrorCode::InvalidArgument, "unknown study handle", "engine");
    s->stopped = true;
    ++s->epoch;
    if (s->provider && s->sub.valid()) s->provider->unsubscribe(s->sub);
    return {};
}

Result<void> Engine::destroy_study(StudyHandle handle) {
    auto s = find(impl_.get(), handle);
    if (!s) return Error(ErrorCode::InvalidArgument, "unknown study handle", "engine");
    (void)stop(handle);
    {
        std::lock_guard<std::mutex> lock(impl_->sm);
        impl_->studies.erase(handle.id.value());
    }
    // Release the study on its strand so no call is in flight when the module may unload.
    auto im = impl_;
    impl_->post(s, [s] { s->ext.reset(); });
    return {};
}

Result<chart::OutputModel> Engine::run_to_completion(StudyHandle handle) {
    auto s = find(impl_.get(), handle);
    if (!s) return Error(ErrorCode::InvalidArgument, "unknown study handle", "engine");
    std::vector<chart::OutputEvent> out;
    const bool live = s->config.live;
    s->config.live = false;
    auto r = impl_->run_history(s, &out);
    s->config.live = live;
    if (!r) return std::move(r).error();
    chart::OutputModel model;
    for (const auto& e : out) model.apply(e);
    return model;
}

Result<void> Engine::shutdown() {
    if (!impl_) return {};
    std::vector<std::shared_ptr<StudyRec>> all;
    {
        std::lock_guard<std::mutex> lock(impl_->sm);
        for (auto& [id, s] : impl_->studies) all.push_back(s);
    }
    for (auto& s : all) {
        s->stopped = true;
        if (s->provider && s->sub.valid()) s->provider->unsubscribe(s->sub);
    }
    {
        std::lock_guard<std::mutex> lock(impl_->pm);
        impl_->stopping = true;
    }
    impl_->pcv.notify_all();
    for (auto& t : impl_->workers)
        if (t.joinable()) t.join();
    impl_->workers.clear();
    {
        std::lock_guard<std::mutex> lock(impl_->sm);
        impl_->studies.clear();
    }
    for (auto& s : all) s->ext.reset();
    return {};
}

}  // namespace trading
