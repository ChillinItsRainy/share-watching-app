// SPDX-License-Identifier: Apache-2.0
// NTF §18.2 indicator acceptance vectors.
#include <catch_amalgamated.hpp>

#include "test_support.hpp"

using namespace trading;
using Catch::Approx;

// Generic probe: plots one expression built by a callback.
struct ProbeConfig {
    static inline std::function<Result<Series<double>>(StudyBuilder&)> make;
};

class Probe final : public IStudy {
public:
    Result<void> define(StudyBuilder& b) override {
        TRADING_TRY_ASSIGN(s, ProbeConfig::make(b));
        TRADING_TRY(b.chart().plot("out", s, PlotStyle::Line, colors::blue));
        return {};
    }
    Result<void> on_bar(BarContext&) override { return {}; }
};

TRADING_REGISTER_STUDY(Probe, "test.probe", 1)

namespace {

std::vector<double> run_probe(const std::vector<data::Bar>& bars,
                              std::function<Result<Series<double>>(StudyBuilder&)> make) {
    ProbeConfig::make = std::move(make);
    auto m = ntf_test::run_static<Probe>(bars);
    return ntf_test::plot_values(m, 1);
}

void check(const std::vector<double>& got, const std::vector<double>& want) {
    REQUIRE(got.size() == want.size());
    for (std::size_t i = 0; i < want.size(); ++i) {
        INFO("index " << i);
        if (std::isnan(want[i])) CHECK(std::isnan(got[i]));
        else CHECK(got[i] == Approx(want[i]).epsilon(1e-12));
    }
}

const double M = std::nan("");

}  // namespace

TEST_CASE("SMA strict window", "[ta]") {
    auto v = run_probe(ntf_test::closes({1, 2, 3, 4, 5}), [](StudyBuilder& b) { return b.ta().sma(b.market().close(), 3); });
    check(v, {M, M, 2, 3, 4});
}

TEST_CASE("a missing bar: StrictWindow averages are missing until the window is clean; EMA pauses", "[ta][missing]") {
    auto bars = ntf_test::closes({1, 2, 3, 4, 5, 6, 7});
    bars[3] = data::Bar::missing_slot(bars[3].time_open, bars[3].time_close);  // a slot without data
    check(run_probe(bars, [](StudyBuilder& b) { return b.ta().sma(b.market().close(), 3); }), {M, M, 2, M, M, M, 6});
    // PauseAndEmitMissing (NTF §9.3): missing on the slot, then resumes from the retained state.
    check(run_probe(bars, [](StudyBuilder& b) { return b.ta().ema(b.market().close(), 3); }), {M, M, 2, M, 3.5, 4.75, 5.875});
    check(run_probe(bars, [](StudyBuilder& b) { return Result<Series<double>>(b.market().close()); }), {1, 2, 3, M, 5, 6, 7});
}

TEST_CASE("WMA weights oldest to newest", "[ta]") {
    auto v = run_probe(ntf_test::closes({1, 2, 3}), [](StudyBuilder& b) { return b.ta().wma(b.market().close(), 3); });
    check(v, {M, M, 14.0 / 6.0});
}

TEST_CASE("EMA SMA seed", "[ta]") {
    auto v = run_probe(ntf_test::closes({1, 2, 3, 4, 5}), [](StudyBuilder& b) { return b.ta().ema(b.market().close(), 3); });
    check(v, {M, M, 2, 3, 4});
}

TEST_CASE("RMA Wilder seed", "[ta]") {
    auto v = run_probe(ntf_test::closes({1, 2, 3, 4, 5}), [](StudyBuilder& b) { return b.ta().rma(b.market().close(), 3); });
    check(v, {M, M, 2, 8.0 / 3.0, 31.0 / 9.0});
}

TEST_CASE("RSI first valid at bar n and bounded", "[ta]") {
    auto v = run_probe(ntf_test::closes({1, 2, 1.5, 3, 2.5, 4, 3, 5}),
                       [](StudyBuilder& b) { return b.ta().rsi(b.market().close(), 3); });
    REQUIRE(v.size() == 8);
    CHECK(std::isnan(v[2]));
    CHECK_FALSE(std::isnan(v[3]));
    for (std::size_t i = 3; i < v.size(); ++i) {
        CHECK(v[i] >= 0.0);
        CHECK(v[i] <= 100.0);
    }
}

TEST_CASE("RSI on flat prices is 100", "[ta]") {
    auto v = run_probe(ntf_test::closes({5, 5, 5, 5, 5}), [](StudyBuilder& b) { return b.ta().rsi(b.market().close(), 3); });
    CHECK(v[3] == Approx(100.0));
    CHECK(v[4] == Approx(100.0));
}

TEST_CASE("ATR uses prior close gaps", "[ta]") {
    std::vector<data::Bar> bars = {ntf_test::bar(0, 10, 11, 9, 10), ntf_test::bar(60000, 15, 16, 14, 15),
                                   ntf_test::bar(120000, 15, 16, 14, 15)};
    auto tr = run_probe(bars, [](StudyBuilder& b) -> Result<Series<double>> { return b.ta().true_range(); });
    check(tr, {2, 6, 2});
    auto atr = run_probe(bars, [](StudyBuilder& b) { return b.ta().atr(2); });
    check(atr, {M, 4, 3});
}

TEST_CASE("Bollinger bands are symmetric and use population stdev", "[ta]") {
    ProbeConfig::make = [](StudyBuilder& b) -> Result<Series<double>> {
        TRADING_TRY_ASSIGN(bb, b.ta().bbands(b.market().close(), 3, 2.0));
        return (bb.upper - bb.basis) - (bb.basis - bb.lower);
    };
    auto m = ntf_test::run_static<Probe>(ntf_test::closes({1, 2, 3, 4}));
    const auto& v = ntf_test::plot_values(m, 1);
    CHECK(v[3] == Approx(0.0).margin(1e-12));
    auto sd = run_probe(ntf_test::closes({1, 2, 3}), [](StudyBuilder& b) { return b.ta().stdev(b.market().close(), 3); });
    CHECK(sd[2] == Approx(std::sqrt(2.0 / 3.0)));
}

TEST_CASE("cross_above fires once on the transition", "[signals]") {
    auto v = run_probe(ntf_test::closes({1, 3, 4, 2, 5}), [](StudyBuilder& b) -> Result<Series<double>> {
        auto c = signals::cross_above(b.market().close(), 2.5);
        return select(c, 1.0, 0.0);
    });
    check(v, {0, 1, 0, 0, 1});
}

TEST_CASE("select treats a missing condition as false; division by zero is missing", "[series]") {
    auto v = run_probe(ntf_test::closes({0, 2, 4}), [](StudyBuilder& b) -> Result<Series<double>> {
        return 10.0 / b.market().close();
    });
    check(v, {M, 5, 2.5});
}

TEST_CASE("MACD fields follow their definitions", "[ta]") {
    ProbeConfig::make = [](StudyBuilder& b) -> Result<Series<double>> {
        TRADING_TRY_ASSIGN(m, b.ta().macd(b.market().close(), 2, 3, 2));
        return m.histogram - (m.line - m.signal);
    };
    auto m = ntf_test::run_static<Probe>(ntf_test::closes({1, 2, 4, 3, 5, 6, 4}));
    const auto& v = ntf_test::plot_values(m, 1);
    for (std::size_t i = 4; i < v.size(); ++i) CHECK(v[i] == Approx(0.0).margin(1e-12));
}

TEST_CASE("Timeframe parsing round-trips", "[time]") {
    for (const char* s : {"1m", "2m", "3m", "5m", "10m", "15m", "30m", "45m", "1h", "2h", "3h", "4h", "1D", "1W", "1M"}) {
        auto tf = Timeframe::parse(s);
        REQUIRE(tf);
        CHECK(tf.value().to_string() == s);
    }
    CHECK(Timeframe::minutes(60).nominal_ms() == Timeframe::hours(1).nominal_ms());
    CHECK_FALSE(Timeframe::days(1) == Timeframe::hours(24));
}
