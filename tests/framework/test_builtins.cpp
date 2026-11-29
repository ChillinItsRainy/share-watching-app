// SPDX-License-Identifier: Apache-2.0
// Built-in indicator fixtures (design §20.4): hand-computed VWAP, volume profile and session-open
// vectors, run in-process and through the plugin ABI.
#include <catch_amalgamated.hpp>

#include <filesystem>

#include <trading/plugin/host.hpp>

#include "swa_rsi/study.hpp"
#include "swa_session_open/study.hpp"
#include "swa_ma/study.hpp"
#include "swa_volume_profile/study.hpp"
#include "swa_vwap/study.hpp"
#include "test_support.hpp"

using namespace trading;
using Catch::Approx;

namespace {
Timestamp et(int h, int m) {  // 2026-07-01 (EDT, UTC-4)
    return (time::days_from_civil(2026, 7, 1) * 86400 + (h + 4) * 3600 + m * 60) * 1000LL;
}
data::Bar hlc3_bar(Timestamp t, double hlc3, double vol) { return ntf_test::bar(t, hlc3, hlc3, hlc3, hlc3, vol); }
}  // namespace

TEST_CASE("VWAP regular anchor resets at 09:30 ET; extended includes premarket", "[builtin][vwap]") {
    std::vector<data::Bar> bars = {hlc3_bar(et(9, 29), 10, 1), hlc3_bar(et(9, 30), 20, 1), hlc3_bar(et(9, 31), 30, 2)};
    auto si = ntf_test::us_equity();
    auto reg = ntf_test::run_static<VwapStudy>(bars, R"({"anchor":"regular"})", si);
    const auto& r = ntf_test::plot_values(reg, 1);
    REQUIRE(r.size() == 3);
    CHECK(std::isnan(r[0]));
    CHECK(r[1] == Approx(20));
    CHECK(r[2] == Approx(80.0 / 3.0));
    auto ext = ntf_test::run_static<VwapStudy>(bars, R"({"anchor":"extended"})", si);
    const auto& x = ntf_test::plot_values(ext, 1);
    CHECK(x[0] == Approx(10));
    CHECK(x[1] == Approx(15));
    CHECK(x[2] == Approx(22.5));
}

TEST_CASE("VWAP resets on the next trading day", "[builtin][vwap]") {
    const Timestamp day = 86400000LL;
    std::vector<data::Bar> bars = {hlc3_bar(et(9, 30), 10, 1), hlc3_bar(et(9, 31), 20, 1),
                                   hlc3_bar(et(9, 30) + day, 50, 1)};
    auto m = ntf_test::run_static<VwapStudy>(bars, "{}", ntf_test::us_equity());
    const auto& v = ntf_test::plot_values(m, 1);
    CHECK(v[1] == Approx(15));
    CHECK(v[2] == Approx(50));
}

TEST_CASE("VWAP bands use the volume-weighted standard deviation", "[builtin][vwap]") {
    std::vector<data::Bar> bars = {hlc3_bar(et(9, 30), 10, 1), hlc3_bar(et(9, 31), 20, 1)};
    std::string desc;
    auto m = ntf_test::run_static<VwapStudy>(bars, "{}", ntf_test::us_equity(), "1m", &desc);  // band #1 on by default
    // vwap = 15, stdev = 5 -> upper 20, lower 10
    CHECK(ntf_test::plot_values(m, 2)[1] == Approx(20));
    CHECK(ntf_test::plot_values(m, 3)[1] == Approx(10));
    const auto d = Json::parse(desc);
    CHECK(d["fills"].size() == 1);
    CHECK(d["plots"].size() == 7);  // VWAP + three bands, always declared (stable ids)
    // Percentage mode: VWAP +/- multiplier % of VWAP; band #2 switched on with its own multiplier.
    auto p = ntf_test::run_static<VwapStudy>(bars, R"({"bands_mode":"percent","band2":true,"band2_mult":10})", ntf_test::us_equity());
    CHECK(ntf_test::plot_values(p, 2)[1] == Approx(15 * 1.01));
    CHECK(ntf_test::plot_values(p, 4)[1] == Approx(15 * 1.10));
    CHECK(ntf_test::plot_values(p, 5)[1] == Approx(15 * 0.90));
}

TEST_CASE("VWAP week anchor includes every bar of the week and resets on Monday", "[builtin][vwap]") {
    const Timestamp day = 86400000LL;
    // Wed 1 July 08:00 (pre-market) and 09:30, Thu 2 July, then Mon 6 July.
    std::vector<data::Bar> bars = {hlc3_bar(et(8, 0), 10, 1), hlc3_bar(et(9, 30), 20, 1), hlc3_bar(et(9, 30) + day, 30, 2),
                                   hlc3_bar(et(9, 30) + 5 * day, 50, 1)};
    auto m = ntf_test::run_static<VwapStudy>(bars, R"({"anchor":"week"})", ntf_test::us_equity());
    const auto& v = ntf_test::plot_values(m, 1);
    CHECK(v[0] == Approx(10));
    CHECK(v[1] == Approx(15));
    CHECK(v[2] == Approx(22.5));
    CHECK(v[3] == Approx(50));
    auto mo = ntf_test::run_static<VwapStudy>(bars, R"({"anchor":"month"})", ntf_test::us_equity());
    CHECK(ntf_test::plot_values(mo, 1)[3] == Approx((10 + 20 + 60 + 50) / 5.0));  // July throughout
}

TEST_CASE("MA: one line; the type chooses the average; offset", "[builtin][ma]") {
    std::string desc;
    auto plain = ntf_test::run_static<MaStudy>(ntf_test::closes({1, 2, 3, 4, 5}), R"({"length":2})", {}, "1m", &desc);
    CHECK(ntf_test::plot_values(plain, 1)[4] == Approx(4.5));  // SMA by default
    auto ema = ntf_test::run_static<MaStudy>(ntf_test::closes({1, 2, 3, 4, 5}), R"({"ma_type":"ema","length":2})");
    CHECK(ntf_test::plot_values(ema, 1)[2] == Approx(1.5 + (3 - 1.5) * 2.0 / 3.0));  // seeded with sma(1, 2)
    (void)ntf_test::run_static<MaStudy>(ntf_test::closes({1, 2, 3}), R"({"length":2,"offset":3})", {}, "1m", &desc);
    const auto d = Json::parse(desc);
    CHECK(d["plots"].size() == 1);
    CHECK(d["plots"][0]["offset"] == 3);
    CHECK(d["fills"].empty());
    CHECK(d["inputs"].size() == 4);  // Type, Length, Source, Offset: no smoothing
}

TEST_CASE("RSI marks a regular bullish divergence", "[builtin][rsi]") {
    // Warm-up, a steep fall to 85, a rise, then a choppy fall to a lower low (83) with a higher
    // RSI low, and a rise that confirms the pivot.
    std::vector<double> c;
    double x = 100;
    for (int i = 0; i < 20; ++i) c.push_back(x += 0.5);
    for (int i = 0; i < 15; ++i) c.push_back(x -= 2);
    const double first_low = x;
    for (int i = 0; i < 15; ++i) c.push_back(x += 1);
    for (int i = 0; i < 15; ++i) c.push_back(x += i % 2 == 0 ? -3 : 1);
    REQUIRE(x < first_low);
    for (int i = 0; i < 12; ++i) c.push_back(x += 1);
    auto m = ntf_test::run_static<RsiStudy>(ntf_test::closes(c), R"({"divergence":true})");
    int bull = 0, bear = 0;
    for (const auto& [id, o] : m.drawings)
        if (o.type == chart::ObjectType::Label) (o.text == "Bull" ? bull : bear)++;
    CHECK(bull >= 1);
    CHECK(bear == 0);
    auto off = ntf_test::run_static<RsiStudy>(ntf_test::closes(c), "{}");
    CHECK(off.drawings.empty());
    // One line: smoothing replaces the RSI rather than adding a second line.
    std::string desc;
    auto sm = ntf_test::run_static<RsiStudy>(ntf_test::closes(c), R"({"smooth_type":"sma","smooth_length":3})", {}, "1m", &desc);
    int lines = 0;
    const Json parsed = Json::parse(desc);
    for (const auto& p : parsed["plots"])
        if (p["visible"] == true) ++lines;
    CHECK(lines == 1);
    const auto& raw = ntf_test::plot_values(off, 1);
    const auto& smoothed = ntf_test::plot_values(sm, 1);
    const std::size_t i = raw.size() - 1;
    CHECK(smoothed[i] == Approx((raw[i] + raw[i - 1] + raw[i - 2]) / 3));
}

TEST_CASE("Volume profile POC and value area", "[builtin][profile]") {
    std::vector<data::Bar> bars = {ntf_test::bar(et(9, 30), 1, 10, 0, 9, 10), ntf_test::bar(et(9, 31), 6, 6, 4, 4, 10)};
    auto m = ntf_test::run_static<VolumeProfileStudy>(bars, R"({"rows":5,"value_area":70})", ntf_test::us_equity());
    REQUIRE(m.histograms.size() == 1);
    const auto& s = m.histograms.begin()->second.spec;
    REQUIRE(s.rows.size() == 5);
    CHECK(s.rows[0].value_a == Approx(2));
    CHECK(s.rows[2].value_a == Approx(2));
    CHECK(s.rows[2].value_b == Approx(10));
    REQUIRE(s.poc_price.has_value());
    CHECK(s.poc_price.value() == Approx(5));
    CHECK(s.value_area_low.value() == Approx(4));
    CHECK(s.value_area_high.value() == Approx(8));
    CHECK(s.time_start == et(9, 30));
    CHECK(s.time_end == et(16, 0));
    // Delta: up minus down per row; the POC still comes from total volume.
    auto d = ntf_test::run_static<VolumeProfileStudy>(bars, R"({"rows":5,"volume":"delta"})", ntf_test::us_equity());
    const auto& ds = d.histograms.begin()->second.spec;
    CHECK(ds.rows[2].value_a == Approx(0));
    CHECK(ds.rows[2].value_b == Approx(8));
    CHECK(ds.poc_price.value() == Approx(5));
    // Ticks Per Row: 100 ticks of 0.01 = 1.0 per row over the 0-10 range.
    auto t = ntf_test::run_static<VolumeProfileStudy>(bars, R"({"rows_layout":"ticks","rows":100})", ntf_test::us_equity());
    CHECK(t.histograms.begin()->second.spec.rows.size() == 10);
}

TEST_CASE("Session open levels draw a line and label per session", "[builtin][session_open]") {
    const Timestamp day = 86400000LL;
    std::vector<data::Bar> bars;
    for (int d = 0; d < 6; ++d)
        for (int k = 0; k < 3; ++k) bars.push_back(ntf_test::bar(et(9, 30 + k) + d * day, 100 + d, 101 + d, 99 + d, 100 + d));
    // 2026-07-01 is a Wednesday: days 3 and 4 are the weekend (no session), so 4 sessions exist.
    auto m = ntf_test::run_static<SessionOpenStudy>(bars, R"({"previous":1})", ntf_test::us_equity());
    // previous = 1 keeps the current and one earlier session: 2 lines + 2 labels.
    CHECK(m.drawings.size() == 4);
    bool found = false;
    for (const auto& [id, o] : m.drawings)
        if (o.type == chart::ObjectType::Line && o.points[0].price == 105) found = true;
    CHECK(found);
    // Extend latest: only the newest level reaches to the right edge.
    auto x = ntf_test::run_static<SessionOpenStudy>(bars, R"({"previous":1,"extend_latest":true,"label":false})", ntf_test::us_equity());
    REQUIRE(x.drawings.size() == 2);
    int extended = 0;
    for (const auto& [id, o] : x.drawings)
        if (o.extension == 2) {
            ++extended;
            CHECK(o.points[0].price == 105);
        }
    CHECK(extended == 1);
}

TEST_CASE("plugin ABI round trip matches the in-process study", "[plugin]") {
    const std::string path = std::string(NTF_TEST_PLUGIN_DIR) + "/test_swa_ma.ntfplugin.dll";
    REQUIRE(std::filesystem::exists(path));
    auto mod = plugin::PluginModule::load(path, plugin::TrustDecision{true, "test"});
    REQUIRE(mod);
    CHECK(mod.value().name() == "swa.ma");
    auto desc = Json::parse(mod.value().descriptor_json());
    CHECK(desc["profile"] == "indicator");

    auto bars = ntf_test::closes({1, 2, 3, 4, 5, 6, 7, 8, 9, 10});
    auto engine = Engine::create(EngineConfig{}).value();
    auto prov = std::make_shared<ntf_test::VectorProvider>();
    prov->bars = bars;
    REQUIRE(engine.add_market_data_provider(prov));
    StudyConfig cfg;
    cfg.data_context.provider_id = "test";
    cfg.data_context.symbol = "TEST";
    cfg.data_context.timeframe = Timeframe::minutes(1);
    cfg.input_overrides_json = R"({"length": 3})";
    auto h = plugin::create_plugin_study(engine, mod.value(), cfg);
    REQUIRE(h);
    auto model = engine.run_to_completion(h.value());
    REQUIRE(model);
    const auto& v = ntf_test::plot_values(model.value(), 1);
    auto ref = ntf_test::run_static<MaStudy>(bars, R"({"length": 3})");
    const auto& rv = ntf_test::plot_values(ref, 1);
    REQUIRE(v.size() == rv.size());
    for (std::size_t i = 0; i < v.size(); ++i) {
        if (std::isnan(rv[i])) CHECK(std::isnan(v[i]));
        else CHECK(v[i] == Approx(rv[i]));
    }
    CHECK(mod.value().use_count() >= 1);
    REQUIRE(engine.destroy_study(h.value()));
    REQUIRE(engine.shutdown());
}

TEST_CASE("a missing bar crosses the plugin interface and gives the same values in-process", "[plugin][missing]") {
    const std::string path = std::string(NTF_TEST_PLUGIN_DIR) + "/test_swa_ma.ntfplugin.dll";
    auto mod = plugin::PluginModule::load(path, plugin::TrustDecision{true, "test"});
    REQUIRE(mod);
    auto bars = ntf_test::closes({1, 2, 3, 4, 5, 6, 7, 8, 9, 10});
    bars[4] = data::Bar::missing_slot(bars[4].time_open, bars[4].time_close);
    auto engine = Engine::create(EngineConfig{}).value();
    auto prov = std::make_shared<ntf_test::VectorProvider>();
    prov->bars = bars;
    REQUIRE(engine.add_market_data_provider(prov));
    StudyConfig cfg;
    cfg.data_context.provider_id = "test";
    cfg.data_context.symbol = "TEST";
    cfg.data_context.timeframe = Timeframe::minutes(1);
    cfg.input_overrides_json = R"({"length": 3})";
    auto h = plugin::create_plugin_study(engine, mod.value(), cfg);
    REQUIRE(h);
    auto model = engine.run_to_completion(h.value());
    REQUIRE(model);
    const auto& v = ntf_test::plot_values(model.value(), 1);
    REQUIRE(v.size() == 10);
    // SMA(3): no value while the window holds the missing slot (indices 4, 5, 6).
    CHECK(v[3] == Approx(3.0));
    CHECK(std::isnan(v[4]));
    CHECK(std::isnan(v[5]));
    CHECK(std::isnan(v[6]));
    CHECK(v[7] == Approx(7.0));
    auto ref = ntf_test::run_static<MaStudy>(bars, R"({"length": 3})");
    const auto& rv = ntf_test::plot_values(ref, 1);
    for (std::size_t i = 0; i < v.size(); ++i) {
        if (std::isnan(rv[i])) CHECK(std::isnan(v[i]));
        else CHECK(v[i] == Approx(rv[i]));
    }
    REQUIRE(engine.destroy_study(h.value()));
    REQUIRE(engine.shutdown());
}

TEST_CASE("plugin realtime updates replace the provisional bar", "[plugin]") {
    const std::string path = std::string(NTF_TEST_PLUGIN_DIR) + "/test_swa_ma.ntfplugin.dll";
    auto mod = plugin::PluginModule::load(path, plugin::TrustDecision{true, "test"});
    REQUIRE(mod);
    auto st = plugin::make_plugin_study(mod.value());
    REQUIRE(st);
    auto& s = *st.value();
    Json cfg;
    cfg["inputs"] = {{"length", 2}};
    cfg["context"] = data::DataContext{}.to_json();
    cfg["symbol_info"] = data::SymbolInfo{}.to_json();
    cfg["engine"] = {{"tzdata_path", NTF_TEST_TZDATA}};
    REQUIRE(s.configure(cfg.dump()));
    std::vector<chart::OutputEvent> out;
    runtime::InputEvent ev;
    ev.type = runtime::InputEventType::BarClose;
    ev.flags = runtime::kEventLastHistoryBar;
    ev.bar = ntf_test::bar(0, 1, 1, 1, 1);
    REQUIRE(s.on_event(ev, out));
    ev.type = runtime::InputEventType::BarOpen;
    ev.flags = runtime::kEventRealtime;
    ev.bar = ntf_test::bar(60000, 3, 3, 3, 3);
    REQUIRE(s.on_event(ev, out));
    ev.type = runtime::InputEventType::BarUpdate;
    ev.bar = ntf_test::bar(60000, 3, 5, 3, 5);
    REQUIRE(s.on_event(ev, out));
    ev.type = runtime::InputEventType::BarClose;
    REQUIRE(s.on_event(ev, out));
    chart::OutputModel m;
    for (const auto& e : out) m.apply(e);
    const auto& v = ntf_test::plot_values(m, 1);
    REQUIRE(v.size() == 2);
    CHECK(v[1] == Approx(3));  // sma(2) of 1 and 5
    CHECK_FALSE(m.provisional);
}
