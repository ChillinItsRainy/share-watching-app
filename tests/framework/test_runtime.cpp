// SPDX-License-Identifier: Apache-2.0
// NTF §18.1 series and runtime acceptance (realtime rollback, computed series, inputs).
#include <catch_amalgamated.hpp>

#include "test_support.hpp"

using namespace trading;

class CounterStudy final : public IStudy {
public:
    Result<void> define(StudyBuilder& b) override {
        TRADING_TRY_ASSIGN(p, b.state().persistent<int>("persistent", 0));
        TRADING_TRY_ASSIGN(ib, b.state().intrabar<int>("intrabar", 0, IntrabarResetPolicy::CarryForward));
        TRADING_TRY_ASSIGN(cs, b.series().computed<double>("count"));
        TRADING_TRY_ASSIGN(cs2, b.series().computed<double>("ticks"));
        p_ = p;
        ib_ = ib;
        out_ = cs;
        ticks_ = cs2;
        TRADING_TRY(b.chart().plot("persistent", out_, PlotStyle::Line, colors::blue));
        TRADING_TRY(b.chart().plot("intrabar", ticks_, PlotStyle::Line, colors::red));
        return {};
    }
    Result<void> on_bar(BarContext& ctx) override {
        ctx.state().set(p_, ctx.state().get(p_) + 1);
        ctx.state().set(ib_, ctx.state().get(ib_) + 1);
        // Offset 0 of a computed series is unavailable inside on_bar(); offset 1 is the previous bar.
        auto cur = ctx.value(out_, 0);
        if (cur) return Error(ErrorCode::InternalError, "offset 0 of a computed series must be rejected");
        TRADING_TRY(ctx.series().set(out_, Value<double>::of(ctx.state().get(p_))));
        TRADING_TRY(ctx.series().set(ticks_, Value<double>::of(ctx.state().get(ib_))));
        return {};
    }

private:
    StateCell<int> p_, ib_;
    ComputedSeries<double> out_, ticks_;
};
TRADING_REGISTER_STUDY(CounterStudy, "test.counter", 1)

TEST_CASE("persistent state rolls back between open-bar updates; intrabar state does not", "[runtime]") {
    runtime::StudyRunner r([] { return std::unique_ptr<IStudy>(new CounterStudy()); }, "test.counter", 1);
    Json cfg;
    cfg["inputs"] = Json::object();
    REQUIRE(r.configure(cfg));
    chart::VectorSink sink;
    auto send = [&](runtime::InputEventType t, std::int64_t time, double c, std::uint32_t flags) {
        runtime::InputEvent ev;
        ev.type = t;
        ev.flags = flags;
        ev.bar = ntf_test::bar(time, c, c, c, c);
        REQUIRE(r.on_event(ev, sink));
    };
    send(runtime::InputEventType::BarClose, 0, 1, runtime::kEventLastHistoryBar);       // history bar 0
    send(runtime::InputEventType::BarOpen, 60000, 2, runtime::kEventRealtime);          // realtime bar 1
    send(runtime::InputEventType::BarUpdate, 60000, 2.5, runtime::kEventRealtime);
    send(runtime::InputEventType::BarUpdate, 60000, 2.7, runtime::kEventRealtime);
    send(runtime::InputEventType::BarClose, 60000, 3, runtime::kEventRealtime);
    chart::OutputModel m;
    for (const auto& e : sink.events) m.apply(e);
    const auto& persistent = ntf_test::plot_values(m, 1);
    const auto& intrabar = ntf_test::plot_values(m, 2);
    REQUIRE(persistent.size() == 2);  // updates replace the current bar, never append
    CHECK(persistent[0] == 1);
    CHECK(persistent[1] == 2);  // rolled back before every update: committed once
    CHECK(intrabar[1] == 5);    // 1 (history) + 4 executions of bar 1
}

class InputStudy final : public IStudy {
public:
    Result<void> define(StudyBuilder& b) override {
        TRADING_TRY_ASSIGN(len, b.inputs().integer("length", "Length", 3, 1, 10));
        TRADING_TRY_ASSIGN(ma, b.ta().sma(b.market().close(), len));
        TRADING_TRY(b.chart().plot("MA", ma, PlotStyle::Line, colors::blue));
        return {};
    }
    Result<void> on_bar(BarContext&) override { return {}; }
};
TRADING_REGISTER_STUDY(InputStudy, "test.inputs", 1)

TEST_CASE("input overrides are validated and applied", "[inputs]") {
    auto m = ntf_test::run_static<InputStudy>(ntf_test::closes({1, 2, 3, 4}), R"({"length": 2})");
    const auto& v = ntf_test::plot_values(m, 1);
    CHECK(std::isnan(v[0]));
    CHECK(v[1] == 1.5);
    CHECK_THROWS(ntf_test::run_static<InputStudy>(ntf_test::closes({1}), R"({"length": 99})"));
    CHECK_THROWS(ntf_test::run_static<InputStudy>(ntf_test::closes({1}), R"({"unknown": 1})"));
    CHECK_THROWS(ntf_test::run_static<InputStudy>(ntf_test::closes({1}), R"({"length": "x"})"));
}

class ThrowingStudy final : public IStudy {
public:
    Result<void> define(StudyBuilder& b) override {
        TRADING_TRY(b.chart().plot("c", b.market().close(), PlotStyle::Line, colors::blue));
        return {};
    }
    Result<void> on_bar(BarContext& ctx) override {
        if (ctx.bar_index() == 1) throw std::runtime_error("boom");
        return {};
    }
};
TRADING_REGISTER_STUDY(ThrowingStudy, "test.throw", 1)

TEST_CASE("an exception in on_bar fails the study with RuntimeFailure", "[runtime]") {
    runtime::StudyRunner r([] { return std::unique_ptr<IStudy>(new ThrowingStudy()); }, "test.throw", 1);
    REQUIRE(r.configure(Json::object()));
    chart::VectorSink sink;
    runtime::InputEvent ev;
    ev.bar = ntf_test::bar(0, 1, 1, 1, 1);
    REQUIRE(r.on_event(ev, sink));
    ev.bar = ntf_test::bar(60000, 1, 1, 1, 1);
    auto res = r.on_event(ev, sink);
    REQUIRE_FALSE(res);
    CHECK(res.error().code == ErrorCode::RuntimeFailure);
}

TEST_CASE("descriptor lists plots, inputs and hints", "[runtime]") {
    std::string desc;
    (void)ntf_test::run_static<InputStudy>(ntf_test::closes({1, 2}), "{}", {}, "1m", &desc);
    auto j = Json::parse(desc);
    CHECK(j["id"] == "test.inputs");
    CHECK(j["plots"].size() == 1);
    CHECK(j["inputs"][0]["key"] == "length");
    auto d = chart::StudyDescriptor::from_json(j);
    REQUIRE(d);
    CHECK(d.value().inputs[0].max.value() == 10);
}

class MaTypeStudy final : public IStudy {
public:
    Result<void> define(StudyBuilder& b) override {
        TRADING_TRY_ASSIGN(type, b.inputs().options("type", "Type", "vwma", {{"sma", "SMA"}, {"vwma", "VWMA"}, {"rma", "RMA"}}));
        TRADING_TRY_ASSIGN(ma, b.ta().ma(type.value(), b.market().close(), 2));
        chart::PlotOptions o;
        o.offset = -3;
        TRADING_TRY(b.chart().plot("MA", ma, PlotStyle::Line, colors::blue, o));
        return {};
    }
    Result<void> on_bar(BarContext&) override { return {}; }
};
TRADING_REGISTER_STUDY(MaTypeStudy, "test.ma_type", 1)

TEST_CASE("ta.ma picks the average by key; vwma weights by volume; plot offset reaches the descriptor", "[ta][runtime]") {
    std::vector<data::Bar> bars = {ntf_test::bar(0, 10, 10, 10, 10, 1), ntf_test::bar(60000, 20, 20, 20, 20, 3),
                                   ntf_test::bar(120000, 30, 30, 30, 30, 1)};
    std::string desc;
    auto m = ntf_test::run_static<MaTypeStudy>(bars, "{}", {}, "1m", &desc);
    const auto& v = ntf_test::plot_values(m, 1);
    CHECK(std::isnan(v[0]));
    CHECK(v[1] == Catch::Approx((10.0 * 1 + 20.0 * 3) / 4));  // 17.5
    CHECK(v[2] == Catch::Approx((20.0 * 3 + 30.0 * 1) / 4));  // 22.5
    auto s = ntf_test::run_static<MaTypeStudy>(bars, R"({"type":"sma"})");
    CHECK(ntf_test::plot_values(s, 1)[2] == Catch::Approx(25));
    auto d = chart::StudyDescriptor::from_json(Json::parse(desc));
    REQUIRE(d);
    CHECK(d.value().plots[0].offset == -3);
}

TEST_CASE("int64 overflow yields missing", "[series]") {
    std::int64_t out = 0;
    CHECK_FALSE(trading::detail::checked_mul(INT64_MAX, 2, out));
    CHECK_FALSE(trading::detail::checked_add(INT64_MAX, 1, out));
    CHECK(trading::detail::checked_mul(-3, 4, out));
    CHECK(out == -12);
}
