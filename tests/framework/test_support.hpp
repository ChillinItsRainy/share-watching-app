// SPDX-License-Identifier: Apache-2.0
// Test helpers for the NTF framework tests.
#pragma once

#include <cmath>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <trading/runtime/engine.hpp>
#include <trading/runtime/runner.hpp>
#include <trading/trading.hpp>

namespace ntf_test {

inline trading::data::Bar bar(std::int64_t t, double o, double h, double l, double c, double v = 100.0,
                              std::int64_t dur = 60000) {
    trading::data::Bar b;
    b.time_open = t;
    b.time_close = t + dur;
    b.open = o;
    b.high = h;
    b.low = l;
    b.close = c;
    if (!std::isnan(v)) b.volume = trading::Value<double>::of(v);
    return b;
}

inline std::vector<trading::data::Bar> closes(const std::vector<double>& cs, std::int64_t t0 = 1700000000000LL,
                                              std::int64_t dur = 60000) {
    std::vector<trading::data::Bar> out;
    for (std::size_t i = 0; i < cs.size(); ++i) {
        const double c = cs[i];
        out.push_back(bar(t0 + static_cast<std::int64_t>(i) * dur, c, c, c, c, 100.0, dur));
    }
    return out;
}

class VectorProvider final : public trading::data::IMarketDataProvider {
public:
    std::vector<trading::data::Bar> bars;
    trading::data::SymbolInfo info;
    std::function<void(const trading::data::DataEvent&)> sink;
    std::string_view provider_id() const override { return "test"; }
    trading::Result<trading::data::SymbolInfo> symbol_info(const trading::data::DataContext& c) override {
        auto i = info;
        i.provider_id = "test";
        i.canonical_symbol = c.symbol;
        return i;
    }
    trading::Result<std::vector<trading::data::Bar>> load_bars(const trading::data::DataContext&,
                                                               const trading::data::DataRange&) override {
        return bars;
    }
    trading::Result<trading::SubscriptionId> subscribe(const trading::data::DataContext&,
                                                       std::function<void(const trading::data::DataEvent&)> s) override {
        sink = std::move(s);
        return trading::SubscriptionId(1);
    }
    void unsubscribe(trading::SubscriptionId) override { sink = nullptr; }
};

// Runs a study class in-process over bars (confirmed history) and returns the output model.
template <class Study>
trading::chart::OutputModel run_static(const std::vector<trading::data::Bar>& bars, const std::string& inputs = "{}",
                                       const trading::data::SymbolInfo& si = {}, const std::string& tf = "1m",
                                       std::string* descriptor = nullptr) {
    using namespace trading;
    runtime::StudyRunner runner([] { return std::unique_ptr<IStudy>(new Study()); },
                                std::string(StudyDescriptorOf<Study>::id), StudyDescriptorOf<Study>::version);
    Json cfg;
    cfg["inputs"] = Json::parse(inputs);
    data::DataContext ctx;
    ctx.provider_id = "test";
    ctx.symbol = "TEST";
    ctx.timeframe = Timeframe::parse(tf).value();
    cfg["context"] = ctx.to_json();
    cfg["symbol_info"] = si.to_json();
    cfg["engine"] = {{"tzdata_path", NTF_TEST_TZDATA}};
    auto r = runner.configure(cfg);
    if (!r) throw std::runtime_error(r.error().describe());
    if (descriptor) *descriptor = runner.describe().value().dump();
    chart::VectorSink sink;
    for (std::size_t i = 0; i < bars.size(); ++i) {
        runtime::InputEvent ev;
        ev.type = runtime::InputEventType::BarClose;
        ev.bar = bars[i];
        ev.timestamp = bars[i].time_open;
        if (i + 1 == bars.size()) ev.flags = runtime::kEventLastHistoryBar | runtime::kEventLastDatasetBar;
        auto er = runner.on_event(ev, sink);
        if (!er) throw std::runtime_error(er.error().describe());
    }
    chart::OutputModel m;
    for (const auto& e : sink.events) m.apply(e);
    return m;
}

inline const std::vector<double>& plot_values(const trading::chart::OutputModel& m, std::uint64_t plot_id) {
    static const std::vector<double> empty;
    auto it = m.plots.find(plot_id);
    return it == m.plots.end() ? empty : it->second.values;
}

inline trading::data::SymbolInfo us_equity() {
    trading::data::SymbolInfo s;
    s.ticker = "DEMO";
    s.exchange = "US";
    s.currency = "USD";
    s.timezone = "America/New_York";
    s.session_regular = trading::time::SessionSpec::from_json(trading::Json::parse(
                                                                 R"({"zone":"America/New_York","segments":[["0930","1600"]],"days":["Mon","Tue","Wed","Thu","Fri"]})"))
                            .value();
    s.session_extended = trading::time::SessionSpec::from_json(trading::Json::parse(
                                                                  R"({"zone":"America/New_York","segments":[["0400","2000"]],"days":["Mon","Tue","Wed","Thu","Fri"]})"))
                             .value();
    return s;
}

class InlineExecutor final : public trading::data::Executor {
public:
    void post(std::function<void()> f) override {
        std::lock_guard<std::mutex> l(m);
        tasks.push_back(std::move(f));
    }
    void drain() {
        std::vector<std::function<void()>> t;
        {
            std::lock_guard<std::mutex> l(m);
            t.swap(tasks);
        }
        for (auto& f : t) f();
    }
    std::mutex m;
    std::vector<std::function<void()>> tasks;
};

}  // namespace ntf_test
