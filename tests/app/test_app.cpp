// SPDX-License-Identifier: Apache-2.0
// SWA unit and integration tests (design §20). Synthetic fixtures only (P21).
#include <catch_amalgamated.hpp>

#include <QApplication>
#include <QDir>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QHostAddress>
#include <QStandardItemModel>
#include <QWebSocket>
#include <QWebSocketServer>
#include <QEventLoop>
#include <QFileInfo>
#include <QPushButton>
#include <QSpinBox>
#include <QCheckBox>
#include <QColorDialog>
#include <QDateTimeEdit>
#include <QDoubleSpinBox>
#include <QTabWidget>
#include <QToolButton>
#include <QTemporaryDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMouseEvent>
#include <QTimer>
#include <QUrlQuery>

#include "app/live.hpp"
#include "base/base.hpp"
#include "chart/chart_types.hpp"
#include "chart/chart_view.hpp"
#include "demo/demo.hpp"
#include "eodhd/eodhd.hpp"
#include "fx/fx.hpp"
#include "history/history.hpp"
#include "history/transforms.hpp"
#include "hub/hub.hpp"
#include "market/market.hpp"
#include "portfolio/portfolio.hpp"
#include "scripting/scripting.hpp"
#include "store/stores.hpp"
#include "indicators/indicators.hpp"
#include "ui/chart_window.hpp"
#include "ui/dialogs.hpp"

using namespace swa;
using Catch::Approx;

namespace {
Millis utc(int y, int m, int d, int h = 0, int mi = 0) {
    return QDateTime(QDate(y, m, d), QTime(h, mi), QTimeZone::UTC).toMSecsSinceEpoch();
}
BarRec bar(Millis t, double o, double h, double l, double c, double v = 100, qint64 len = 60000) {
    BarRec b;
    b.t = t;
    b.t_end = t + len;
    b.o = o;
    b.h = h;
    b.l = l;
    b.c = c;
    b.v = v;
    return b;
}
struct TempStores {
    QTemporaryDir dir;
    std::unique_ptr<store::MarketStore> market = store::MarketStore::open(dir.path() + "/market.db");
    std::unique_ptr<store::UserStore> user = store::UserStore::open(dir.path() + "/user.db");
};
void spin(int ms) {
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}
}  // namespace

TEST_CASE("coverage subtraction and range splitting", "[history]") {
    using history::Range;
    auto m = history::subtract({0, 100}, {{10, 20}, {15, 40}, {60, 70}});
    REQUIRE(m.size() == 3);
    CHECK(m[0] == Range{0, 10});
    CHECK(m[1] == Range{40, 60});
    CHECK(m[2] == Range{70, 100});
    CHECK(history::subtract({0, 100}, {{0, 100}}).isEmpty());
    auto s = history::split_range({0, 250}, 100);
    REQUIRE(s.size() == 3);
    CHECK(s[2] == Range{200, 250});
}

TEST_CASE("source selection follows design 6.4", "[history]") {
    bool clock = false;
    QString notice;
    CHECK(history::choose_source(Interval::M2, 30, true, clock, notice) == SourceInterval::M1);
    CHECK(history::choose_source(Interval::M15, 60, true, clock, notice) == SourceInterval::M1);
    CHECK(history::choose_source(Interval::M15, 300, true, clock, notice) == SourceInterval::M5);
    CHECK(history::choose_source(Interval::H4, 365, true, clock, notice) == SourceInterval::M5);
    CHECK_FALSE(clock);
    CHECK(history::choose_source(Interval::H4, 2000, true, clock, notice) == SourceInterval::H1);
    CHECK(clock);
    CHECK(history::choose_source(Interval::W1, 9000, true, clock, notice) == SourceInterval::D1);
}

TEST_CASE("session-anchored aggregation splits at segment boundaries", "[history]") {
    trading::time::TzDatabase db(SWA_TEST_TZDATA);
    auto si = market::builtin_sessions("US");
    trading::time::SessionCalendar cal(db.get("America/New_York").value(), si.regular);
    // 2026-07-01 09:30..10:14 EDT = 13:30..14:14 UTC, 45 one-minute bars.
    QVector<BarRec> src;
    for (int k = 0; k < 45; ++k) src.push_back(bar(utc(2026, 7, 1, 13, 30) + k * 60000LL, 10 + k, 11 + k, 9 + k, 10.5 + k, 1));
    auto out = history::aggregate_intraday(src, 45, cal, false, nullptr);
    REQUIRE(out.size() == 1);
    CHECK(out[0].t == utc(2026, 7, 1, 13, 30));
    CHECK(out[0].o == 10);
    CHECK(out[0].c == Approx(54.5));
    CHECK(out[0].h == 55);
    CHECK(out[0].v == 45);
    // Premarket bars are dropped by the regular-session filter.
    QVector<BarRec> pre = {bar(utc(2026, 7, 1, 12, 0), 1, 1, 1, 1)};
    CHECK(history::filter_session(pre, cal).isEmpty());
}

TEST_CASE("weekly and monthly aggregation", "[history]") {
    QVector<BarRec> d;
    for (int k = 0; k < 10; ++k) d.push_back(bar(utc(2026, 6, 29) + k * 86400000LL, 100 + k, 101 + k, 99 + k, 100.5 + k, 10, 86400000));
    auto w = history::aggregate_calendar(d, true, nullptr);  // 2026-06-29 is a Monday
    REQUIRE(w.size() == 2);
    CHECK(w[0].o == 100);
    CHECK(w[0].c == Approx(106.5));
    auto m = history::aggregate_calendar(d, false, nullptr);
    REQUIRE(m.size() == 2);  // June and July
}

TEST_CASE("split adjustment divides prices and multiplies volume", "[history]") {
    QVector<BarRec> b = {bar(0, 100, 100, 100, 100, 10), bar(10, 50, 50, 50, 50, 20)};
    history::apply_splits(b, {{5, 2.0}});
    CHECK(b[0].c == 50);
    CHECK(b[0].v == 20);
    CHECK(b[1].c == 50);
}

TEST_CASE("Heikin Ashi, Renko and Kagi transforms", "[chart]") {
    QVector<BarRec> b = {bar(0, 10, 12, 9, 11), bar(60000, 11, 13, 10, 12)};
    auto ha = history::heikin_ashi(b);
    CHECK(ha[0].c == Approx((10 + 12 + 9 + 11) / 4.0));
    CHECK(ha[0].o == Approx((10 + 11) / 2.0));
    CHECK(ha[1].o == Approx((ha[0].o + ha[0].c) / 2.0));
    QVector<BarRec> rise;
    for (int k = 0; k < 10; ++k) rise.push_back(bar(k * 60000LL, 10 + k, 10 + k, 10 + k, 10 + k));
    history::RenkoOptions ro;
    ro.box = 2;
    auto bricks = history::renko(rise, ro);
    REQUIRE(bricks.size() == 4);
    CHECK(bricks[0].c - bricks[0].o == 2);
    history::KagiOptions ko;
    ko.reversal = 2;
    QVector<BarRec> zig = {bar(0, 10, 10, 10, 10), bar(1, 14, 14, 14, 14), bar(2, 11, 11, 11, 11), bar(3, 16, 16, 16, 16)};
    auto k = history::kagi(zig, ko);
    REQUIRE(k.size() >= 2);
    CHECK(k[0].c == 14);
}

TEST_CASE("minor units and USD triangulation helpers", "[fx]") {
    CHECK(fx::major_of("GBX") == "GBP");
    CHECK(fx::major_factor("GBX") == Approx(0.01));
    CHECK(fx::major_factor("GBp") == Approx(0.01));
    CHECK(fx::major_of("ZAc") == "ZAR");
    CHECK(fx::major_of("ILA") == "ILS");
    CHECK(fx::major_of("USX") == "USD");
    CHECK(fx::major_factor("EUR") == 1.0);
    CHECK(fx::usd_pair("GBP") == "GBPUSD");
    CHECK(fx::usd_pair("JPY") == "USDJPY");
}

TEST_CASE("FX service triangulates through USD and never assumes 1.0", "[fx]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    history::HistoryService hist(*s.market, cal, master, hub);
    fx::FxService fxs(hub, hist, master, *s.market);
    CHECK_FALSE(fxs.live("GBP", "EUR").valid());  // no rates yet: missing, not 1.0
    fxs.need("GBP");
    fxs.need("EUR");
    hub.publish(hub::FxTopic{"GBPUSD"}, hub::FxRate{"GBPUSD", 1.25, 1.25, 1.25, QDateTime::currentMSecsSinceEpoch(), "ws"});
    hub.publish(hub::FxTopic{"EURUSD"}, hub::FxRate{"EURUSD", 1.10, 1.10, 1.10, QDateTime::currentMSecsSinceEpoch(), "ws"});
    spin(400);
    auto r = fxs.live("GBX", "EUR");
    REQUIRE(r.valid());
    CHECK(r.value == Approx(0.01 * 1.25 / 1.10));
    CHECK(fxs.convert_live(100.0, "EUR", "EUR") == Approx(100.0));
}

TEST_CASE("portfolio FIFO and average cost", "[portfolio]") {
    auto txn = [](QString type, double units, double price, double fee, int day) {
        store::TxnRow t;
        t.type = type;
        t.symbol = "DEMO1.US";
        t.currency = "USD";
        t.units = units;
        t.price = price;
        t.fee = fee;
        t.fx_rate = 1.0;
        t.date = utc(2026, 1, day);
        return t;
    };
    QVector<store::TxnRow> tx = {txn("buy", 10, 100, 0, 2), txn("buy", 10, 200, 0, 3), txn("sell", 10, 300, 0, 4)};
    auto price = [](const portfolio::Position&, QString*) { return std::pair<double, double>{250.0, 240.0}; };
    auto fx_now = [](const QString&, const QString&) { return 1.0; };
    auto fx_at = [](const QString&, const QString&, Millis) { return 1.0; };
    portfolio::EngineOptions fifo{"USD", true, true, false};
    auto v = portfolio::compute(tx, fifo, price, fx_now, fx_at);
    REQUIRE(v.positions.size() == 1);
    CHECK(v.summary.realised == Approx(2000));  // sold the 100-cost lot at 300
    CHECK(v.positions[0].units == 10);
    CHECK(v.positions[0].cost_base == Approx(2000));
    CHECK(v.summary.unrealised == Approx(500));
    CHECK(v.summary.day_change == Approx(100));
    portfolio::EngineOptions avg{"USD", false, true, false};
    auto a = portfolio::compute(tx, avg, price, fx_now, fx_at);
    CHECK(a.summary.realised == Approx(1500));  // average cost 150
    CHECK(a.positions[0].cost_base == Approx(1500));
    // Cash ledger: -1000 -2000 +3000.
    CHECK(v.summary.cash_by_currency["USD"] == Approx(0));
    // Validation rejects selling more than held.
    CHECK_FALSE(portfolio::validate(tx, txn("sell", 50, 1, 0, 5), fifo).isEmpty());
    CHECK(portfolio::validate(tx, txn("sell", 5, 1, 0, 5), fifo).isEmpty());
}

TEST_CASE("portfolio converts GBX prices and splits lots", "[portfolio]") {
    store::TxnRow b;
    b.type = "buy";
    b.symbol = "DEMOUK.LSE";
    b.currency = "GBX";
    b.units = 100;
    b.price = 2000;  // pence
    b.fx_rate = 1.0;  // GBP -> GBP
    b.date = utc(2026, 1, 2);
    store::TxnRow sp = b;
    sp.type = "split";
    sp.split_ratio = 2;
    sp.date = utc(2026, 2, 1);
    auto price = [](const portfolio::Position&, QString*) { return std::pair<double, double>{1100.0, kNaN}; };
    auto fx_now = [](const QString& from, const QString&) { return fx::major_factor(from); };
    auto fx_at = [](const QString& from, const QString&, Millis) { return fx::major_factor(from); };
    auto v = portfolio::compute({b, sp}, portfolio::EngineOptions{"GBP", true, true, false}, price, fx_now, fx_at);
    REQUIRE(v.positions.size() == 1);
    CHECK(v.positions[0].units == 200);
    CHECK(v.positions[0].cost_base == Approx(2000));             // GBP
    CHECK(v.positions[0].market_value_base == Approx(2200));     // 200 x 11.00 GBP
    CHECK(v.summary.cash_by_currency["GBP"] == Approx(-2000));
}

TEST_CASE("ISIN, SEDOL and CUSIP check digits", "[market]") {
    CHECK(market::valid_isin("US0378331005"));
    CHECK(market::valid_isin("IE00B3RBWM25"));
    CHECK_FALSE(market::valid_isin("US0378331006"));
    CHECK(market::valid_sedol("0263494"));
    CHECK(market::valid_cusip("037833100"));
}

TEST_CASE("suffix aliases and wildcard search", "[market]") {
    TempStores s;
    QTemporaryDir d;
    QFile f(d.path() + "/aliases.json");
    REQUIRE(f.open(QIODevice::WriteOnly));
    f.write(R"({"aliases":{".L":"LSE",".DE":"XETRA"}})");
    f.close();
    market::InstrumentMaster master(*s.market, d.path() + "/aliases.json");
    Instrument a;
    a.code = "VWRL";
    a.exchange = "LSE";
    a.name = "Vanguard FTSE All-World UCITS ETF Distributing (synthetic test)";
    a.currency = "GBX";
    master.ensure(a);
    Instrument b;
    b.code = "VWRP";
    b.exchange = "LSE";
    b.name = "Vanguard FTSE All-World UCITS ETF Accumulating (synthetic test)";
    master.ensure(b);
    CHECK(master.normalise("vwrl.l") == "VWRL.LSE");
    auto r = master.resolve("VWRL.L");
    REQUIRE(r);
    CHECK(r->exchange == "LSE");
    CHECK(s.market->search("VWR?", 10).size() == 2);
    CHECK(s.market->search("Vanguard FTSE All-World*", 10).size() == 2);
    CHECK(s.market->search("*Distributing*", 10).size() == 1);
    CHECK(s.market->search("vanguard accum", 10).size() == 1);  // FTS5 prefix words
}

TEST_CASE("store replaces provisional bars with final ones and never the reverse", "[store]") {
    TempStores s;
    Instrument in;
    in.code = "T";
    in.exchange = "US";
    const auto id = s.market->upsert_instrument(in);
    BarRec p = bar(1000, 1, 2, 0.5, 1.5);
    p.status = 1;
    s.market->write_bars(id, SourceInterval::M1, {p});
    BarRec f = bar(1000, 1, 3, 0.5, 2.5);
    f.status = 0;
    s.market->write_bars(id, SourceInterval::M1, {f});
    BarRec p2 = bar(1000, 9, 9, 9, 9);
    p2.status = 1;
    s.market->write_bars(id, SourceInterval::M1, {p2});
    auto bars = s.market->read_bars(id, SourceInterval::M1, 0, 10000);
    REQUIRE(bars.size() == 1);
    CHECK(bars[0].c == 2.5);
    CHECK(bars[0].status == 0);
    s.market->add_coverage(id, SourceInterval::M1, 0, 100, 0);
    s.market->add_coverage(id, SourceInterval::M1, 100, 200, 0);
    auto cov = s.market->coverage(id, SourceInterval::M1);
    REQUIRE(cov.size() == 1);
    CHECK(cov[0].to == 200);
}

TEST_CASE("trigger rules use NTF cross semantics", "[chart]") {
    chart::TriggerRule r;
    r.op = chart::TriggerOp::CrossesAbove;
    auto m = chart::evaluate_rule(r, {1, 3, 4, 2, 5}, {2.5, 2.5, 2.5, 2.5, 2.5}, {});
    CHECK(m == QVector<char>({0, 1, 0, 0, 1}));
    r.op = chart::TriggerOp::InsideRange;
    auto in = chart::evaluate_rule(r, {1, 3, 5}, {2, 2, 2}, {4, 4, 4});
    CHECK(in == QVector<char>({0, 1, 0}));
    CHECK(chart::edges({0, 1, 1, 0, 1}) == QVector<char>({0, 1, 0, 0, 1}));
}

TEST_CASE("compiler output parsers (GCC/Clang and MSVC)", "[scripting]") {
    auto p = scripting::parse_compiler_output(
        "C:/x/study.hpp:12:5: error: 'foo' was not declared in this scope\n"
        "study.hpp(7,3): error C2065: 'bar': undeclared identifier\n"
        "/home/u/s/study.hpp:3:1: warning: unused variable 'x'\n");
    REQUIRE(p.size() == 3);
    CHECK(p[0].line == 12);
    CHECK(p[0].column == 5);
    CHECK(p[0].severity == "error");
    CHECK(p[1].line == 7);
    CHECK(p[1].message.contains("undeclared"));
    CHECK(p[2].severity == "warning");
}

TEST_CASE("without a toolchain, built-in indicators use the modules shipped with the app", "[scripting]") {
    QTemporaryDir tmp;
    REQUIRE(tmp.isValid());
    const QString shipped = tmp.path() + "/plugins";
    QDir().mkpath(shipped);
    QDir().mkpath(tmp.path() + "/src/swa_sma");
    QFile f(shipped + "/swa_sma.ntfplugin.dll");
    REQUIRE(f.open(QIODevice::WriteOnly));
    f.write("stand-in");
    f.close();
    scripting::BuildService builds(tmp.path() + "/sdk", tmp.path() + "/builds");
    builds.set_toolchain({});  // no compiler on this PC
    builds.set_prebuilt_dir(shipped);
    QVector<scripting::BuildResult> results;
    QObject::connect(&builds, &scripting::BuildService::finished, [&](const scripting::BuildResult& r) { results.push_back(r); });
    scripting::ScriptInfo builtin{"swa.sma", "SMA", 1, tmp.path() + "/src/swa_sma", "swa_sma", true};
    scripting::ScriptInfo user_script{"user.mine", "Mine", 1, tmp.path() + "/src/mine", "user_mine", false};
    builds.build(builtin);
    builds.build(user_script);
    REQUIRE(results.size() == 2);
    CHECK(results[0].ok);
    CHECK(results[0].module_path == shipped + "/swa_sma.ntfplugin.dll");
    CHECK(!results[1].ok);  // user scripts still need a compiler
    CHECK(results[1].log.contains("No C++ toolchain"));
}

TEST_CASE("demo generator is deterministic and session-aware", "[demo]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    demo::DemoMarket dm(hub, cal);
    const Millis now = QDateTime::currentMSecsSinceEpoch();
    auto a = dm.daily_bars("DEMO1.US", now - 40LL * 86400000, now, now);
    auto b = dm.daily_bars("DEMO1.US", now - 40LL * 86400000, now, now);
    REQUIRE(a.size() > 20);
    REQUIRE(a.size() == b.size());
    CHECK(a[5].c == b[5].c);
    for (const auto& x : a) {
        CHECK(x.l <= x.o);
        CHECK(x.h >= x.c);
    }
    auto mins = dm.minute_bars("DEMO1.US", now - 5LL * 86400000, now, now);
    REQUIRE(!mins.isEmpty());
    auto ext = market::builtin_sessions("US").extended;
    trading::time::SessionCalendar ecal(cal.zone("America/New_York"), ext);
    for (const auto& m : mins) REQUIRE(ecal.instance_at(m.t));  // never outside 04:00-20:00 ET
}

TEST_CASE("request planner counts calls and refuses background work below the reserve", "[eodhd]") {
    TempStores s;
    hub::DataHub hub;
    struct FakeTransport final : eodhd::HttpTransport {
        int calls = 0;
        void get(const QUrl& url, const QByteArray& bearer, std::function<void(eodhd::HttpResponse)> done) override {
            ++calls;
            CHECK_FALSE(url.toString().contains("api_token"));  // key travels in the Authorization header
            CHECK(bearer == "TESTKEY");
            eodhd::HttpResponse r;
            r.status = 200;
            r.body = R"([{"date":"2026-01-02","open":1,"high":2,"low":0.5,"close":1.5,"adjusted_close":1.5,"volume":10}])";
            QTimer::singleShot(1, [done, r] { done(r); });
        }
    };
    auto t = std::make_unique<FakeTransport>();
    auto* tp = t.get();
    eodhd::RequestPlanner planner(hub, *s.market, std::move(t), "https://fake.invalid/api/");
    planner.set_api_key("TESTKEY");
    eodhd::EodhdClient client(planner);
    int done = 0;
    for (int k = 0; k < 3; ++k)  // identical requests are de-duplicated
        client.eod("DEMO1.US", QDate(2026, 1, 1), QDate(2026, 1, 5), eodhd::Interactive, [](const QDate&) { return Millis(0); },
                   [&done](QVector<BarRec> b, QString, int st) {
                       CHECK(st == 200);
                       CHECK(b.size() == 1);
                       ++done;
                   });
    for (int i = 0; i < 100 && done < 3; ++i) spin(20);
    CHECK(done == 3);
    CHECK(tp->calls == 1);
    CHECK(s.market->counted_calls(QDateTime::currentDateTimeUtc().date().toString(Qt::ISODate)) == 1);
}

TEST_CASE("chart view renders chart, volume and drawings layers (render-command log)", "[ui]") {
    chart::ChartView v;
    v.resize(900, 500);
    v.set_render_log(true);
    auto s = std::make_shared<BarSeries>();
    for (int k = 0; k < 120; ++k) {
        BarRec b = bar(utc(2026, 7, 1, 13, 30) + k * 60000LL, 100 + k * 0.1, 101 + k * 0.1, 99 + k * 0.1, 100.5 + k * 0.1, 1000 + k);
        if (k == 119) b.status = 1;
        s->bars.push_back(b);
    }
    s->interval = Interval::M1;
    chart::LayerState c;
    c.id = "chart";
    c.kind = chart::LayerKind::Chart;
    chart::LayerState vol;
    vol.id = "volume";
    vol.kind = chart::LayerKind::Volume;
    vol.z = -10;
    chart::LayerState dr;
    dr.id = "drawings";
    dr.kind = chart::LayerKind::Drawings;
    chart::LayerState dr2;
    dr2.id = "support";
    dr2.kind = chart::LayerKind::Drawings;
    dr2.visible = false;
    v.layers() = {c, vol, dr, dr2};
    v.layers_changed();
    chart::Drawing d;
    d.uid = "d1";
    d.tool = chart::DrawTool::HorizontalLine;
    d.anchors = {chart::Anchor{utc(2026, 7, 1, 14, 0), 105.0}};
    d.layer = "drawings";
    chart::Drawing d2 = d;
    d2.uid = "d2";
    d2.layer = "support";
    v.drawings() = {d, d2};
    v.set_series(s, false);
    (void)v.grab();
    const QString log = v.render_log().join(QChar('\n'));
    CHECK(log.contains("chart candles"));
    CHECK(log.contains("volume"));
    CHECK(log.contains("drawings drawings count 1"));    // each drawing is drawn by its own layer only
    CHECK(!log.contains("drawings support"));            // a hidden layer hides its drawings
    // Y-axis zoom turns auto-scale off; the scale stays shared by the main pane's layers.
    CHECK(v.y_auto(0));
    // Renko replaces the time axis with bricks.
    auto cfg = v.config();
    cfg.type = chart::ChartType::Renko;
    cfg.renko_box = 1.0;
    v.set_config(cfg);
    (void)v.grab();
    CHECK(v.display_bars().size() > 5);
    CHECK(v.display_bars().size() < 120);
    // Drawings use the shared axes, so the time-anchored drawing is also shown on the bricks.
    CHECK(v.render_log().join(QChar(0x0A)).contains("drawings drawings count 1"));
}

TEST_CASE("hiding layers keeps the axes; the magnet snaps only to visible items", "[ui]") {
    chart::ChartView v;
    v.resize(600, 400);
    auto s = std::make_shared<BarSeries>();
    for (int k = 0; k < 40; ++k) s->bars.push_back(bar(utc(2026, 7, 1, 13, 30) + k * 60000LL, 100, 105, 95, 100));
    s->interval = Interval::M1;
    // An indicator line at 103 in the main pane.
    trading::chart::StudyDescriptor desc;
    trading::chart::PlotDecl pd;
    pd.id = trading::PlotId(1);
    pd.title = "line";
    desc.plots.push_back(pd);
    trading::chart::OutputModel model;
    model.plots[1].values.assign(40, 103.0);
    v.set_study_lookup([&](const QString& id) {
        chart::StudyView sv;
        if (id == "ind") {
            sv.desc = &desc;
            sv.model = &model;
        }
        return sv;
    });
    chart::LayerState c;
    c.id = "chart";
    c.kind = chart::LayerKind::Chart;
    chart::LayerState ind;
    ind.id = "ind";
    ind.kind = chart::LayerKind::Indicator;
    chart::LayerState dl;
    dl.id = "drawings";
    dl.kind = chart::LayerKind::Drawings;
    v.layers() = {c, ind, dl};
    v.layers_changed();
    v.set_series(s, false);
    (void)v.grab();
    auto range = [&] {
        const auto p = v.view_state()["panes"].toArray()[0].toObject();
        return std::pair{p["min"].toDouble(), p["max"].toDouble()};
    };
    const auto shown = range();
    // Hide the chart and the indicator: the price axis stays the chart's.
    v.layers()[0].visible = false;
    v.layers()[1].visible = false;
    v.layers_changed();
    (void)v.grab();
    CHECK(range().first == Approx(shown.first));
    CHECK(range().second == Approx(shown.second));

    // Magnet: click a horizontal line 6 px below the bar high (105) and see where it lands.
    QVector<chart::Drawing> made;
    QObject::connect(&v, &chart::ChartView::drawing_created, [&](const chart::Drawing& d) { made.push_back(d); });
    const auto [lo, hi] = shown;
    const int bottom = 400 - 24 - 1, height = 400 - 24;
    auto y_of = [&](double price) { return int(std::lround(bottom - (price - lo) / (hi - lo) * height)); };
    const int x = 600 - 72 - (5 + 10) * 8 - 4;  // bar 29
    auto click = [&](int y) {
        v.set_magnet(true);
        v.set_tool(chart::DrawTool::HorizontalLine);
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(x, y), QPointF(v.mapToGlobal(QPoint(x, y))), Qt::LeftButton,
                          Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(&v, &press);
        REQUIRE(!made.isEmpty());
        return made.back().anchors[0].price;
    };
    // Chart hidden: the hidden high is not a target.
    CHECK(click(y_of(105) + 6) != Approx(105));
    // Chart shown: it snaps to the high.
    v.layers()[0].visible = true;
    v.layers_changed();
    (void)v.grab();
    CHECK(click(y_of(105) + 6) == Approx(105));
    // A visible indicator line is a target; hidden, it is not.
    v.layers()[0].visible = false;
    v.layers()[1].visible = true;
    v.layers_changed();
    (void)v.grab();
    CHECK(click(y_of(103) + 6) == Approx(103));
    v.layers()[1].visible = false;
    v.layers_changed();
    (void)v.grab();
    CHECK(click(y_of(103) + 6) != Approx(103));
}

TEST_CASE("Fibonacci levels have their own colours and fill the bands between them", "[ui]") {
    chart::ChartView v;
    v.resize(600, 400);
    v.set_render_log(true);
    auto s = std::make_shared<BarSeries>();
    for (int k = 0; k < 40; ++k) s->bars.push_back(bar(utc(2026, 7, 1, 13, 30) + k * 60000LL, 100, 105, 95, 100));
    s->interval = Interval::M1;
    chart::LayerState c;
    c.id = "chart";
    c.kind = chart::LayerKind::Chart;
    chart::LayerState dl;
    dl.id = "drawings";
    dl.kind = chart::LayerKind::Drawings;
    v.layers() = {c, dl};
    v.layers_changed();
    chart::Drawing d;
    d.uid = "fib";
    d.layer = "drawings";
    d.tool = chart::DrawTool::Fibonacci;
    // Level 0 = the second point (96), 0.5 = 100, 1 = the first point (104).
    d.anchors = {chart::Anchor{utc(2026, 7, 1, 13, 35), 104}, chart::Anchor{utc(2026, 7, 1, 13, 40), 96}};
    d.fib_levels = {{0, QColor(255, 0, 0), true}, {0.5, QColor(0, 255, 0), true}, {1.0, QColor(0, 0, 255), true}};
    v.layers()[0].visible = false;  // the chart is hidden: the drawing still uses its axis
    d.fib_fill = true;
    d.fib_fill_opacity = 100;
    v.drawings() = {d};
    v.set_series(s, false);
    const QImage img = v.grab().toImage();
    if (qEnvironmentVariableIsSet("SWA_SHOT_DIR")) img.save(qEnvironmentVariable("SWA_SHOT_DIR") + "/fib_fill.png");
    CHECK(v.render_log().join(QChar(0x0A)).contains("fib levels 3 fill on"));
    // A column near the right edge: green band (100..104) above the red band (96..100).
    const int x = 600 - 72 - 20;
    int red_top = -1, green_bottom = -1, reds = 0, greens = 0;
    for (int y = 0; y < img.height(); ++y) {
        const QColor px = img.pixelColor(x, y);
        if (px.red() > 200 && px.green() < 60 && px.blue() < 60) {
            ++reds;
            if (red_top < 0) red_top = y;
        }
        if (px.green() > 200 && px.red() < 60 && px.blue() < 60) {
            ++greens;
            green_bottom = y;
        }
    }
    CHECK(reds > 10);
    CHECK(greens > 10);
    CHECK(green_bottom < red_top + 3);  // green sits above red
    // With fill off, only the level lines are drawn.
    v.drawings()[0].fib_fill = false;
    v.drawings_changed();
    const QImage plain = v.grab().toImage();
    int fill_px = 0;
    for (int y = 0; y < plain.height(); ++y)
        if (plain.pixelColor(x, y).red() > 200 && plain.pixelColor(x, y).green() < 60) ++fill_px;
    CHECK(fill_px < 5);  // at most the red level line itself
}

TEST_CASE("screenshot of the drawing settings dialog", "[.shot]") {
    // Hidden (run with "[.shot]"): saves the dialog to $SWA_SHOT_DIR for a visual check.
    chart::Drawing d;
    d.tool = chart::DrawTool::Fibonacci;
    d.anchors = {chart::Anchor{utc(2026, 7, 1, 14, 0), 101.25}, chart::Anchor{utc(2026, 7, 2, 15, 30), 98.5}};
    d.interval = "5m";
    ui::DrawingStyleDialog dlg(d);
    dlg.show();
    spin(100);
    const QString dir = qEnvironmentVariable("SWA_SHOT_DIR", QDir::tempPath());
    int k = 0;
    for (auto* tabs : dlg.findChildren<QTabWidget*>()) {
        for (int i = 0; i < tabs->count(); ++i) {
            tabs->setCurrentIndex(i);
            spin(50);
            dlg.grab().save(dir + QString("/drawing_dialog_%1.png").arg(k++));
        }
    }
    if (k == 0) dlg.grab().save(dir + "/drawing_dialog_0.png");
}

TEST_CASE("the colour picker takes the application's style, not the swatch colour", "[ui]") {
    chart::Drawing d;
    d.tool = chart::DrawTool::TrendLine;
    d.color = QColor(255, 0, 0);
    d.anchors = {chart::Anchor{utc(2026, 7, 1, 14, 0), 100}, chart::Anchor{utc(2026, 7, 1, 15, 0), 101}};
    ui::DrawingStyleDialog dlg(d);
    dlg.show();
    QPushButton* swatch = nullptr;
    for (auto* b : dlg.findChildren<QPushButton*>())
        if (b->objectName() == "colourSwatch") swatch = b;
    REQUIRE(swatch);
    bool seen = false;
    QColor background;
    QTimer::singleShot(200, [&] {
        auto* picker = qobject_cast<QColorDialog*>(QApplication::activeModalWidget());
        CHECK(picker);
        if (!picker) return;
        seen = true;
        CHECK(!swatch->isAncestorOf(picker));  // not inside the swatch, so its style cannot cascade
        const QImage img = picker->grab().toImage();
        background = img.pixelColor(2, img.height() - 2);
        picker->reject();
    });
    swatch->click();
    CHECK(seen);
    const QColor app = QApplication::palette().color(QPalette::Window);
    CHECK(std::abs(background.red() - app.red()) < 12);
    CHECK(std::abs(background.green() - app.green()) < 12);
    CHECK(std::abs(background.blue() - app.blue()) < 12);
    CHECK(background != QColor(255, 0, 0));
}

TEST_CASE("drawing settings: tabs with fields for style, levels and coordinates", "[ui]") {
    chart::Drawing d;
    d.tool = chart::DrawTool::Fibonacci;
    d.anchors = {chart::Anchor{utc(2026, 7, 1, 14, 0) + 1234, 101.25}, chart::Anchor{utc(2026, 7, 2, 15, 30), 98.123456}};
    ui::DrawingStyleDialog dlg(d);
    auto* tabs = dlg.findChild<QTabWidget*>();
    REQUIRE(tabs);
    QStringList titles;
    for (int i = 0; i < tabs->count(); ++i) titles << tabs->tabText(i);
    CHECK(titles == QStringList{"Style", "Levels", "Coordinates", "Visibility"});
    // Every visible field sits inside a tab or the button row: nothing floats over the tabs.
    dlg.show();
    for (auto* w : dlg.findChildren<QWidget*>(Qt::FindDirectChildrenOnly))
        if (w->isVisible()) CHECK((qobject_cast<QTabWidget*>(w) || qobject_cast<QDialogButtonBox*>(w)));
    // Levels: one spin box per level (7 by default); change one, remove one, add one.
    auto* levels_page = tabs->widget(1);
    auto spins = levels_page->findChildren<QDoubleSpinBox*>();
    REQUIRE(spins.size() == 7);
    spins[1]->setValue(0.25);
    levels_page->findChildren<QToolButton*>().last()->click();  // remove level 7 (1.0)
    spin(10);
    QPushButton* add = nullptr;
    for (auto* b : levels_page->findChildren<QPushButton*>())
        if (b->text() == "+ Add level") add = b;
    REQUIRE(add);
    add->click();
    // Each level has its own colour button and Fill switch; filling is off until switched on.
    QCheckBox* fill_all = nullptr;
    QVector<QCheckBox*> level_fills;
    for (auto* c : levels_page->findChildren<QCheckBox*>()) {
        if (c->text() == "Fill between levels") fill_all = c;
        else level_fills << c;
    }
    REQUIRE(fill_all);
    REQUIRE(level_fills.size() == 7);
    CHECK(!level_fills[0]->isEnabled());
    fill_all->setChecked(true);
    CHECK(level_fills[0]->isEnabled());
    level_fills[2]->setChecked(false);  // no band above 0.382
    QVector<QPushButton*> colours;
    for (auto* b : levels_page->findChildren<QPushButton*>())
        if (b != add) colours << b;
    REQUIRE(colours.size() == 7);
    colours[3]->setProperty("colour", QColor(1, 2, 3));  // as the colour picker does
    Q_EMIT colours[3]->toggled(true);
    // Coordinates: two points, each with a time and a price; move the second point's price.
    auto* coords = tabs->widget(2);
    REQUIRE(coords->findChildren<QDateTimeEdit*>().size() == 2);
    auto prices = coords->findChildren<QDoubleSpinBox*>();
    REQUIRE(prices.size() == 2);
    prices[1]->setValue(97.5);
    const auto out = dlg.drawing();
    QVector<double> values;
    for (const auto& lv : out.fib_levels) values << lv.value;
    CHECK(values.size() == 7);
    CHECK(values.contains(0.25));
    CHECK(!values.contains(0.236));
    CHECK(std::is_sorted(values.begin(), values.end()));
    CHECK(out.fib_fill);
    for (const auto& lv : out.fib_levels) {
        if (lv.value == 0.382) CHECK(!lv.fill);
        if (lv.value == 0.5) CHECK(lv.color == QColor(1, 2, 3));  // level 4 of the dialog
    }
    // Colours and fills survive saving; drawings saved before (values only) keep their one colour.
    const auto back = chart::Drawing::from_json(out.to_json());
    CHECK(back.fib_levels == out.fib_levels);
    CHECK(back.fib_fill);
    QJsonObject legacy = out.to_json();
    legacy["fib"] = QJsonArray{0.0, 0.5, 1.0};
    legacy.remove("fib_fill");
    const auto old = chart::Drawing::from_json(legacy);
    REQUIRE(old.fib_levels.size() == 3);
    CHECK(old.fib_levels[1].color == out.color);
    CHECK(!old.fib_fill);
    CHECK(out.anchors[1].price == Approx(97.5));
    CHECK(out.anchors[0].t == d.anchors[0].t);          // untouched: full precision kept
    CHECK(out.anchors[0].price == d.anchors[0].price);
    // Text tool: a Text tab and no line or levels fields.
    chart::Drawing t;
    t.tool = chart::DrawTool::Text;
    t.anchors = {chart::Anchor{utc(2026, 7, 1, 14, 0), 100}};
    ui::DrawingStyleDialog tdlg(t);
    auto* tt = tdlg.findChild<QTabWidget*>();
    QStringList ttitles;
    for (int i = 0; i < tt->count(); ++i) ttitles << tt->tabText(i);
    CHECK(ttitles == QStringList{"Style", "Text", "Coordinates", "Visibility"});
}

TEST_CASE("a fill item shades between a centre and an outlier line, under the lines", "[ui]") {
    chart::ChartView v;
    v.resize(600, 400);
    v.set_render_log(true);
    auto s = std::make_shared<BarSeries>();
    for (int k = 0; k < 40; ++k) s->bars.push_back(bar(utc(2026, 7, 1, 13, 30) + k * 60000LL, 100, 101, 99, 100));
    s->interval = Interval::M1;
    // One indicator with two lines: "centre" flat at 100, "outlier" above it, then below it.
    trading::chart::StudyDescriptor desc;
    for (int id : {1, 2}) {
        trading::chart::PlotDecl pd;
        pd.id = trading::PlotId(id);
        pd.title = id == 1 ? "centre" : "outlier";
        pd.color = trading::Color::rgb(255, 255, 255);
        desc.plots.push_back(pd);
    }
    trading::chart::OutputModel model;
    model.plots[1].values.assign(40, 100.0);
    for (int k = 0; k < 40; ++k) model.plots[2].values.push_back(k < 20 ? 100.5 : 99.5);
    v.set_study_lookup([&](const QString& id) {
        chart::StudyView sv;
        if (id == "ind") {
            sv.desc = &desc;
            sv.model = &model;
        }
        return sv;
    });
    chart::LayerState c;
    c.id = "chart";
    c.kind = chart::LayerKind::Chart;
    chart::LayerState ind;
    ind.id = "ind";
    ind.kind = chart::LayerKind::Indicator;
    ind.z = 10;
    chart::LayerState f;
    f.id = "fill-1";
    f.kind = chart::LayerKind::Indicator;
    f.z = 20;  // above the indicator in the layer order, still drawn under its lines
    f.config = QJsonObject{{"fill", QJsonObject{{"centre", QJsonObject{{"item", "ind"}, {"plot", 1}}},
                                                {"outlier", QJsonObject{{"item", "ind"}, {"plot", 2}}},
                                                {"above", "#ff00ff00"},
                                                {"below", "#ffff0000"}}}};
    v.layers() = {c, ind, f};
    v.layers_changed();
    v.set_series(s, false);
    const QImage img = v.grab().toImage();
    const QString log = v.render_log().join(QChar(0x0A));
    const int fill_at = log.indexOf("fill fill-1"), line_at = log.indexOf("layer ind plot 1");
    REQUIRE(fill_at >= 0);
    REQUIRE(line_at >= 0);
    CHECK(fill_at < line_at);  // drawn before (under) the source lines
    // Green between the lines where the outlier is above the centre, red where it is below.
    // Bar i is centred at x = plot right - (5 + 39 - i) * 8 - 4 (8 px spacing, 5 bars of margin);
    // the columns are half a bar off-centre, clear of the candle wicks.
    const int right = 600 - 72;
    auto column = [&](int bar_index) {
        const int x = right - (5 + 39 - bar_index) * 8 - 4 + 3;
        int green = 0, red = 0;
        for (int y = 0; y < img.height(); ++y) {
            const QColor px = img.pixelColor(x, y);
            if (px.green() > 200 && px.red() < 60 && px.blue() < 60) ++green;
            if (px.red() > 200 && px.green() < 60 && px.blue() < 60) ++red;
        }
        return std::pair{green, red};
    };
    const auto [g1, r1] = column(10);
    const auto [g2, r2] = column(30);
    CHECK(g1 > 5);
    CHECK(r1 == 0);
    CHECK(r2 > 5);
    CHECK(g2 == 0);
}

TEST_CASE("an empty chart says why it is empty", "[ui]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    history::HistoryService hist(*s.market, cal, master, hub);
    fx::FxService fx(hub, hist, master, *s.market);
    indicators::IndicatorHost host(hist, master, cal, SWA_TEST_TZDATA);
    struct NoRest final : eodhd::HttpTransport {
        void get(const QUrl&, const QByteArray&, std::function<void(eodhd::HttpResponse)>) override {}
    };
    eodhd::RequestPlanner planner(hub, *s.market, std::make_unique<NoRest>(), "https://fake.invalid/api/");  // no key set
    ui::AppContext ctx;
    ctx.hub = &hub;
    ctx.market = s.market.get();
    ctx.user = s.user.get();
    ctx.calendar = &cal;
    ctx.master = &master;
    ctx.history = &hist;
    ctx.fx = &fx;
    ctx.indicators = &host;
    Instrument real;
    real.code = "ORY";
    real.exchange = "MC";
    real.currency = "EUR";
    real.id = master.ensure(real);
    // Demo mode with a real symbol: only the demo symbols have data.
    ctx.demo = true;
    {
        ui::ChartWindow w(ctx, "chart-demo");
        w.set_instrument(real);
        auto* v = w.findChild<chart::ChartView*>();
        REQUIRE(v);
        CHECK(v->empty_hint().startsWith("Demo mode"));
    }
    // Live mode on a PC without the key.
    ctx.demo = false;
    ctx.planner = &planner;
    ui::ChartWindow w(ctx, "chart-nokey");
    w.set_instrument(real);
    auto* v = w.findChild<chart::ChartView*>();
    CHECK(v->empty_hint().contains("No EODHD API key on this PC"));
    // A refused request says what the refusal means.
    planner.set_api_key("TESTKEY");
    hub.publish(hub::BudgetTopic{}, hub::ApiBudget{});
    Q_EMIT hist.fetch_failed(SeriesKey{real.id, Interval::D1, SessionMode::Regular, AdjustMode::Raw, {}}, "EODHD rejected the API key (HTTP 401)");
    spin(20);
    CHECK(v->empty_hint().contains("HTTP 401"));
}

TEST_CASE("Reset Axis: latest bar, zoom 1, visible bars in the centre 75%", "[ui]") {
    chart::ChartView v;
    v.resize(900, 500);
    auto s = std::make_shared<BarSeries>();
    for (int k = 0; k < 300; ++k)
        s->bars.push_back(bar(utc(2026, 7, 1, 13, 30) + k * 60000LL, 100 + k * 0.1, 101 + k * 0.1, 99 + k * 0.1, 100.5 + k * 0.1));
    s->interval = Interval::M1;
    chart::LayerState c;
    c.id = "chart";
    c.kind = chart::LayerKind::Chart;
    v.layers() = {c};
    v.layers_changed();
    v.set_series(s, false);
    (void)v.grab();
    // Move away from the defaults: zoom in, scroll back, and take the price axis off auto-scale.
    v.zoom(2.5);
    QKeyEvent left(QEvent::KeyPress, Qt::Key_Left, Qt::NoModifier);
    for (int i = 0; i < 10; ++i) QApplication::sendEvent(&v, &left);
    auto drag = [&](QPoint from, QPoint to) {
        for (auto [type, at] : {std::pair{QEvent::MouseButtonPress, from}, std::pair{QEvent::MouseMove, to}, std::pair{QEvent::MouseButtonRelease, to}}) {
            QMouseEvent e(type, QPointF(at), QPointF(v.mapToGlobal(at)), Qt::LeftButton,
                          type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(&v, &e);
        }
    };
    drag({400, 150}, {400, 260});
    (void)v.grab();
    REQUIRE(!v.y_auto(0));
    REQUIRE(v.bar_spacing() != Approx(chart::ChartView::kDefaultSpacing));
    REQUIRE(v.visible_range().second < 299);

    v.reset_axes();
    (void)v.grab();
    CHECK(v.bar_spacing() == Approx(chart::ChartView::kDefaultSpacing));  // zoom 1
    CHECK(v.visible_range().second == 299);                              // the latest bar is in view
    CHECK(v.y_auto(0));
    // The visible bars' range fills exactly the centre 75% of the price axis.
    const auto [a, b] = v.visible_range();
    double lo = 1e9, hi = -1e9;
    for (int i = a; i <= b; ++i) {
        lo = std::min(lo, v.display_bars()[i].l);
        hi = std::max(hi, v.display_bars()[i].h);
    }
    const auto p = v.view_state()["panes"].toArray()[0].toObject();
    const double vmin = p["min"].toDouble(), vmax = p["max"].toDouble();
    CHECK((hi - lo) / (vmax - vmin) == Approx(0.75));
    CHECK(lo - vmin == Approx(vmax - hi));  // centred
    // End does the same.
    v.zoom(2.0);
    QKeyEvent end(QEvent::KeyPress, Qt::Key_End, Qt::NoModifier);
    QApplication::sendEvent(&v, &end);
    CHECK(v.bar_spacing() == Approx(chart::ChartView::kDefaultSpacing));
}

TEST_CASE("dragging the chart moves the bars with the pointer", "[ui]") {
    chart::ChartView v;
    v.resize(900, 500);
    auto s = std::make_shared<BarSeries>();
    for (int k = 0; k < 300; ++k)
        s->bars.push_back(bar(utc(2026, 7, 1, 13, 30) + k * 60000LL, 100 + k * 0.1, 101 + k * 0.1, 99 + k * 0.1, 100.5 + k * 0.1, 1000));
    s->interval = Interval::M1;
    chart::LayerState c;
    c.id = "chart";
    c.kind = chart::LayerKind::Chart;
    v.layers() = {c};
    v.layers_changed();
    v.set_series(s, false);
    (void)v.grab();
    auto send = [&](QEvent::Type type, QPoint at, Qt::MouseButtons held) {
        QMouseEvent e(type, QPointF(at), QPointF(v.mapToGlobal(at)), type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton, held, Qt::NoModifier);
        QApplication::sendEvent(&v, &e);
    };
    auto drag = [&](QPoint from, QPoint to) {
        send(QEvent::MouseButtonPress, from, Qt::LeftButton);
        send(QEvent::MouseMove, (from + to) / 2, Qt::LeftButton);
        send(QEvent::MouseMove, to, Qt::LeftButton);
        send(QEvent::MouseButtonRelease, to, Qt::NoButton);
        (void)v.grab();
    };
    auto price_range = [&] {
        const auto p = v.view_state()["panes"].toArray()[0].toObject();
        return std::pair{p["min"].toDouble(), p["max"].toDouble()};
    };

    // Right: the bars move right, so earlier bars come into view; nearly level drags keep auto-scale.
    const auto before = v.visible_range();
    drag({400, 200}, {560, 203});
    CHECK(v.visible_range().first < before.first);
    CHECK(v.visible_range().second < before.second);
    CHECK(v.y_auto(0));
    drag({560, 200}, {400, 200});
    CHECK(v.visible_range() == before);

    // Down: the bars move down, so the pane shows higher prices; it leaves auto-scale.
    const auto [lo, hi] = price_range();
    drag({400, 150}, {400, 250});
    CHECK(!v.y_auto(0));
    const auto [lo2, hi2] = price_range();
    CHECK(lo2 > lo);
    CHECK(hi2 > hi);
    CHECK(hi2 - lo2 == Catch::Approx(hi - lo));
    // Up again by the same distance returns to (about) the same prices.
    drag({400, 250}, {400, 150});
    CHECK(price_range().first == Catch::Approx(lo).epsilon(0.02));
}

TEST_CASE("layers hold items and round-trip through JSON", "[ui]") {
    chart::LayerState l;
    l.id = "lyr-1";
    l.kind = chart::LayerKind::Indicator;
    l.name = "Trend";
    chart::LayerItem a;
    a.id = "ind-a";
    a.script = "swa.ma";
    a.inputs = QJsonObject{{"length", 50}};
    chart::LayerItem b = a;
    b.id = "ind-b";
    b.script = "swa.rsi";
    b.pane = 1;
    l.items = {a, b};
    const auto back = chart::LayerState::from_json(l.to_json());
    REQUIRE(back.items.size() == 2);
    CHECK(back.items[0].inputs["length"].toInt() == 50);
    CHECK(back.items[1].pane == 1);
    CHECK(back.kind == chart::LayerKind::Indicator);
}

TEST_CASE("chart window: drawings belong to layers; setups are saved per symbol", "[ui][integration]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    history::HistoryService hist(*s.market, cal, master, hub);
    fx::FxService fx(hub, hist, master, *s.market);
    indicators::IndicatorHost host(hist, master, cal, SWA_TEST_TZDATA);
    ui::AppContext ctx;
    ctx.hub = &hub;
    ctx.market = s.market.get();
    ctx.user = s.user.get();
    ctx.calendar = &cal;
    ctx.master = &master;
    ctx.history = &hist;
    ctx.fx = &fx;
    ctx.indicators = &host;
    auto make = [&](const QString& code) {
        Instrument in;
        in.code = code;
        in.exchange = "US";
        in.currency = "USD";
        in.synthetic = true;
        in.id = master.ensure(in);
        return in;
    };
    const Instrument aaa = make("AAA"), bbb = make("BBB");
    ui::ChartWindow w(ctx, "chart-test");
    w.set_instrument(aaa);
    REQUIRE(w.layers().size() == 3);  // chart, volume, drawings
    CHECK(w.active_layer(chart::LayerKind::Drawings) == "drawings");

    // A new drawings layer becomes the target for new drawings.
    QString support;
    w.change([&] { support = w.add_layer(chart::LayerKind::Drawings, "Support"); });
    CHECK(w.active_layer(chart::LayerKind::Drawings) == support);
    chart::Drawing d;
    d.uid = "d1";
    d.tool = chart::DrawTool::HorizontalLine;
    d.anchors = {chart::Anchor{utc(2026, 7, 1), 100.0}};
    d.layer = support;  // what the view sets from its drawing target
    Q_EMIT w.view()->drawing_created(d);
    REQUIRE(w.drawings().size() == 1);
    CHECK(w.drawings()[0].layer == support);
    CHECK(w.dirty());

    // Moving it between layers is undoable.
    w.move_drawing_to_layer("d1", "drawings");
    CHECK(w.drawings()[0].layer == "drawings");
    w.undo();
    CHECK(w.drawings()[0].layer == support);

    // Save: the setup for AAA, drawings included.
    w.save_symbol_setup();
    CHECK(!w.dirty());
    REQUIRE(s.user->layout_template("AAA.US"));

    // BBB has no setup and there is no default: the layers stay, the drawings (AAA's) do not.
    w.set_instrument(bbb);
    CHECK(w.drawings().isEmpty());
    CHECK(w.layer(support));
    // Back on AAA, its saved setup returns with its drawing on its layer.
    w.set_instrument(aaa);
    REQUIRE(w.drawings().size() == 1);
    CHECK(w.drawings()[0].layer == support);

    // The default setup carries the layers but never drawings.
    w.save_default_setup();
    const auto def = s.user->layout_template(QString());
    REQUIRE(def);
    for (const auto& v : (*def)["layers"].toArray()) CHECK(v.toObject()["drawings"].toArray().isEmpty());
    w.set_instrument(bbb);
    CHECK(w.drawings().isEmpty());
    CHECK(w.layer(support));

    // Deleting an empty layer; the drawing target moves to a remaining drawings layer.
    w.remove_layer(support);
    CHECK(!w.layer(support));
    CHECK(w.active_layer(chart::LayerKind::Drawings) == "drawings");

    // Workspaces from before layers held items: each indicator layer becomes a layer holding it.
    QJsonObject legacy{{"symbol", "AAA.US"},
                       {"interval", "1D"},
                       {"layers", QJsonArray{QJsonObject{{"id", "chart"}, {"kind", "chart"}, {"name", "Chart"}},
                                             QJsonObject{{"id", "ind-old"}, {"kind", "indicator"}, {"name", "SMA"}, {"script", "swa.sma"},
                                                         {"pane", 0}, {"z", 10}}}}};
    ui::ChartWindow w2(ctx, "chart-test-2");
    w2.restore(legacy);
    const chart::LayerState* ind = nullptr;
    for (const auto& l : w2.layers())
        if (l.kind == chart::LayerKind::Indicator) ind = &l;
    REQUIRE(ind);
    REQUIRE(ind->items.size() == 1);
    CHECK(ind->items[0].id == "ind-old");
    // The former SMA script is the MA script with its type set.
    CHECK(ind->items[0].script == "swa.ma");
    CHECK(ind->items[0].inputs["ma_type"] == "sma");
    CHECK(ind->items[0].name == "MA");
}

TEST_CASE("reopening a chart is served from the store with zero requests", "[integration]") {
    TempStores s;
    hub::DataHub hub;
    struct FakeEod final : eodhd::HttpTransport {
        int calls = 0;
        void get(const QUrl& url, const QByteArray&, std::function<void(eodhd::HttpResponse)> done) override {
            ++calls;
            QUrlQuery q(url);
            const QDate from = QDate::fromString(q.queryItemValue("from"), Qt::ISODate);
            const QDate to = QDate::fromString(q.queryItemValue("to"), Qt::ISODate);
            QJsonArray arr;
            for (QDate d = from; d <= to; d = d.addDays(1)) {
                if (d.dayOfWeek() > 5) continue;
                arr.append(QJsonObject{{"date", d.toString(Qt::ISODate)}, {"open", 10}, {"high", 11}, {"low", 9}, {"close", 10.5},
                                       {"adjusted_close", 10.5}, {"volume", 1000}});
            }
            eodhd::HttpResponse r;
            r.status = 200;
            r.body = QJsonDocument(arr).toJson();
            QTimer::singleShot(1, [done, r] { done(r); });
        }
    };
    auto t = std::make_unique<FakeEod>();
    auto* tp = t.get();
    eodhd::RequestPlanner planner(hub, *s.market, std::move(t), "https://fake.invalid/api/");
    planner.set_api_key("TESTKEY");
    eodhd::EodhdClient client(planner);
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    app::EodhdHistoryProvider provider(client, cal);
    Instrument in;
    in.code = "SYNTH";
    in.exchange = "US";
    in.currency = "USD";
    in.id = master.ensure(in);
    const SeriesKey key{in.id, Interval::D1, SessionMode::Regular, AdjustMode::Raw, {}};
    {
        history::HistoryService hist(*s.market, cal, master, hub);
        hist.set_provider(&provider);
        hist.open(key);
        for (int i = 0; i < 200 && tp->calls == 0; ++i) spin(20);
        spin(500);
        auto snap = hist.snapshot(key);
        REQUIRE(snap);
        CHECK(snap->bars.size() > 2000);  // ten years of weekdays
        CHECK(tp->calls == 1);            // one /eod request (1 call) covers the whole range
    }
    const int before = tp->calls;
    {
        history::HistoryService hist(*s.market, cal, master, hub);
        hist.set_provider(&provider);
        hist.open(key);
        spin(800);
        auto snap = hist.snapshot(key);
        REQUIRE(snap);
        CHECK(snap->bars.size() > 2000);
    }
    CHECK(tp->calls == before);  // served from the store: zero requests
}

TEST_CASE("the log never shows a registered API key", "[base]") {
    base::add_secret("SyntheticKey123.abc");
    CHECK(base::redact("GET https://eodhd.com/api/eod/X?api_token=SyntheticKey123.abc&fmt=json") ==
          "GET https://eodhd.com/api/eod/X?api_token=<redacted>&fmt=json");
    CHECK(base::redact("wss://ws/us?x=1 key SyntheticKey123.abc in text") == "wss://ws/us?x=1 key <redacted> in text");
    CHECK(base::redact("Authorization: Bearer abc.def") == "Authorization: Bearer <redacted>");
    base::add_secret("ab");  // too short to mask safely: ignored
    CHECK(base::redact("tab") == "tab");
}

namespace {
// A history source whose answers the test chooses: status 0 is "no connection".
struct ScriptedHistory final : market::IHistoryProvider {
    int status = 0;
    int calls = 0;
    QString id() const override { return "eodhd"; }
    bool available() const override { return true; }
    bool supports(SourceInterval) const override { return true; }
    int max_range_days(SourceInterval) const override { return 100000; }
    void fetch(const Instrument&, SourceInterval, Millis from, Millis to, int, std::function<void(market::FetchResult)> done) override {
        ++calls;
        market::FetchResult r;
        r.status = status;
        if (status == 0) r.error = "Host eodhd.com not found";
        if (status == 200)
            for (Millis t = std::max(from, to - 10 * 86400000LL); t < to; t += 86400000LL) r.bars.push_back(bar(t, 1, 2, 0.5, 1.5));
        done(std::move(r));
    }
    void fetch_splits(const Instrument&, std::function<void(QVector<QPair<QString, double>>)> done) override { done({}); }
};
}  // namespace

TEST_CASE("a failed request leaves the range unfetched, so it is asked for again", "[history]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    Instrument in;
    in.code = "SYNTH";
    in.exchange = "US";
    in.currency = "USD";
    in.id = master.ensure(in);
    const SeriesKey key{in.id, Interval::D1, SessionMode::Regular, AdjustMode::Raw, {}};
    ScriptedHistory src;
    QStringList failures;
    {
        history::HistoryService hist(*s.market, cal, master, hub);
        hist.set_provider(&src);
        QObject::connect(&hist, &history::HistoryService::fetch_failed, [&](SeriesKey, QString m) { failures << m; });
        hist.open(key);
        for (int i = 0; i < 100 && failures.isEmpty(); ++i) spin(20);
        CHECK(src.calls == 1);
        REQUIRE(failures.size() == 1);
        CHECK(failures[0].contains("no connection to EODHD"));
        CHECK(s.market->coverage(in.id, SourceInterval::D1).isEmpty());  // nothing recorded as fetched
    }
    src.status = 200;  // the connection works again
    {
        history::HistoryService hist(*s.market, cal, master, hub);
        hist.set_provider(&src);
        hist.open(key);
        for (int i = 0; i < 100 && (!hist.snapshot(key) || hist.snapshot(key)->bars.isEmpty()); ++i) spin(20);
        CHECK(src.calls == 2);
        REQUIRE(hist.snapshot(key));
        CHECK_FALSE(hist.snapshot(key)->bars.isEmpty());
    }
}

namespace {
// Like EODHD for a Euronext Brussels share: 5-minute and hourly bars, but no 1-minute bars at all.
// `none` lists further resolutions it has nothing for.
struct NoMinuteHistory final : market::IHistoryProvider {
    QStringList asked;  // source interval of each request
    QStringList none{"1m"};
    QString id() const override { return "eodhd"; }
    bool available() const override { return true; }
    bool supports(SourceInterval) const override { return true; }
    int max_range_days(SourceInterval) const override { return 100000; }
    void fetch(const Instrument&, SourceInterval iv, Millis from, Millis to, int, std::function<void(market::FetchResult)> done) override {
        asked << source_name(iv);
        market::FetchResult r;  // 200, and an empty list for the resolutions in `none`
        if (!none.contains(source_name(iv))) {
            const Millis step = Millis(source_minutes(iv)) * 60000;
            for (Millis t = std::max(from, to - 20 * 86400000LL) / step * step; t + step <= to; t += step)
                r.bars.push_back(bar(t, 10, 11, 9, 10.5, 100, step));
        }
        done(std::move(r));
    }
    void fetch_splits(const Instrument&, std::function<void(QVector<QPair<QString, double>>)> done) override { done({}); }
};
}  // namespace

TEST_CASE("a symbol without 1-minute data is charted from 5-minute data", "[history]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    Instrument in;
    in.code = "SYNTH";
    in.exchange = "US";
    in.currency = "USD";
    in.id = master.ensure(in);
    NoMinuteHistory src;
    history::HistoryService hist(*s.market, cal, master, hub);
    hist.set_provider(&src);
    const SeriesKey m5{in.id, Interval::M5, SessionMode::Regular, AdjustMode::Raw, {}};
    hist.open(m5);
    for (int i = 0; i < 200 && (!hist.snapshot(m5) || hist.snapshot(m5)->bars.isEmpty()); ++i) spin(20);
    REQUIRE(src.asked.size() >= 2);
    CHECK(src.asked.front() == "1m");  // first try: 1-minute data, which comes back empty
    CHECK(src.asked.contains("5m"));    // then the 5-minute data
    REQUIRE(hist.snapshot(m5));
    CHECK_FALSE(hist.snapshot(m5)->bars.isEmpty());
    CHECK(hist.snapshot(m5)->source == "5m");
    CHECK(s.market->negative_has("no1m:" + in.symbol()));
    // 5-minute bars are what a 5-minute chart shows. (This fake source also sends bars at night and at
    // weekends, which are hidden as outside trading hours and counted in the notice.)
    CHECK_FALSE(hist.snapshot(m5)->notice.contains("showing"));
    CHECK(hist.snapshot(m5)->outside_hours > 0);
    // Remembered: a 15-minute chart goes straight to 5-minute data, and a 1-minute chart shows
    // the 5-minute bars as they are and says so.
    src.asked.clear();
    const SeriesKey m15{in.id, Interval::M15, SessionMode::Regular, AdjustMode::Raw, {}};
    hist.open(m15);
    for (int i = 0; i < 200 && (!hist.snapshot(m15) || hist.snapshot(m15)->bars.isEmpty()); ++i) spin(20);
    CHECK_FALSE(src.asked.contains("1m"));
    CHECK_FALSE(hist.snapshot(m15)->bars.isEmpty());
    const SeriesKey m1{in.id, Interval::M1, SessionMode::Regular, AdjustMode::Raw, {}};
    hist.open(m1);
    for (int i = 0; i < 200 && (!hist.snapshot(m1) || hist.snapshot(m1)->bars.isEmpty()); ++i) spin(20);
    CHECK_FALSE(src.asked.contains("1m"));
    REQUIRE(hist.snapshot(m1));
    CHECK(hist.snapshot(m1)->source == "5m");
    REQUIRE_FALSE(hist.snapshot(m1)->bars.isEmpty());
    const auto& b = hist.snapshot(m1)->bars.front();
    CHECK(b.t_end - b.t == 5 * 60000);  // whole 5-minute bars, never split into 1-minute ones
    CHECK(hist.snapshot(m1)->notice.contains("showing 5-minute bars"));
}

TEST_CASE("missing resolutions fall back along 1m, 5m, 1h and daily", "[history]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    Instrument in;
    in.code = "SYNTH";
    in.exchange = "US";
    in.currency = "USD";
    in.id = master.ensure(in);
    // The source selection itself.
    bool clock = false;
    QString notice;
    using SI = SourceInterval;
    CHECK(history::choose_source(Interval::M5, 60, true, clock, notice) == SI::M1);
    CHECK(history::choose_source(Interval::M5, 60, true, clock, notice, history::source_bit(SI::M1)) == SI::M5);
    CHECK(history::choose_source(Interval::M5, 60, true, clock, notice, history::source_bit(SI::M1) | history::source_bit(SI::M5)) == SI::H1);
    CHECK(notice.contains("showing hourly bars"));
    notice.clear();
    CHECK(history::choose_source(Interval::H4, 365, true, clock, notice, history::source_bit(SI::M5)) == SI::H1);
    CHECK(notice.isEmpty());  // a 4-hour chart is still built from hourly bars
    CHECK(history::choose_source(Interval::H1, 365, true, clock, notice,
                                 history::source_bit(SI::M1) | history::source_bit(SI::M5) | history::source_bit(SI::H1)) == SI::D1);
    CHECK(notice.contains("showing daily bars"));
    // End to end: only hourly data, then only daily data.
    for (const bool hourly : {true, false}) {
        TempStores s2;
        market::MarketCalendar cal2(*s2.market, SWA_TEST_TZDATA);
        market::InstrumentMaster master2(*s2.market, "");
        Instrument in2 = in;
        in2.id = master2.ensure(in2);
        NoMinuteHistory src;
        src.none = hourly ? QStringList{"1m", "5m"} : QStringList{"1m", "5m", "1h"};
        history::HistoryService hist(*s2.market, cal2, master2, hub);
        hist.set_provider(&src);
        const SeriesKey m5{in2.id, Interval::M5, SessionMode::Regular, AdjustMode::Raw, {}};
        hist.open(m5);
        for (int i = 0; i < 300 && (!hist.snapshot(m5) || hist.snapshot(m5)->bars.isEmpty()); ++i) spin(20);
        REQUIRE(hist.snapshot(m5));
        CHECK(hist.snapshot(m5)->source == (hourly ? "1h" : "1d"));
        CHECK_FALSE(hist.snapshot(m5)->bars.isEmpty());
        CHECK(hist.snapshot(m5)->notice.contains(hourly ? "showing hourly bars" : "showing daily bars"));
        CHECK(src.asked.mid(0, hourly ? 3 : 4) == (hourly ? QStringList{"1m", "5m", "1h"} : QStringList{"1m", "5m", "1h", "1d"}));
    }
}

TEST_CASE("coverage with no bars at all (left by a failed request) is fetched again", "[history]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    Instrument in;
    in.code = "SYNTH";
    in.exchange = "US";
    in.currency = "USD";
    in.id = master.ensure(in);
    const Millis now = QDateTime::currentMSecsSinceEpoch();
    s.market->add_coverage(in.id, SourceInterval::D1, now - 4000LL * 86400000LL, now - 2 * 86400000LL, 0);
    ScriptedHistory src;
    src.status = 200;
    history::HistoryService hist(*s.market, cal, master, hub);
    hist.set_provider(&src);
    const SeriesKey key{in.id, Interval::D1, SessionMode::Regular, AdjustMode::Raw, {}};
    hist.open(key);
    for (int i = 0; i < 100 && (!hist.snapshot(key) || hist.snapshot(key)->bars.isEmpty()); ++i) spin(20);
    CHECK(src.calls >= 1);
    REQUIRE(hist.snapshot(key));
    CHECK_FALSE(hist.snapshot(key)->bars.isEmpty());
}

TEST_CASE("one built indicator module serves instances with different inputs, without rebuilding", "[ui][integration][indicators]") {
    // The MA module the build put in bin (built once through the indicator pipeline).
    const QString path = QCoreApplication::applicationDirPath() + "/share/swa/plugins/swa_ma.ntfplugin.dll";
    if (!QFileInfo::exists(path)) SKIP("the bundled EMA module is built with the app (target swa_bundle)");
    auto mod = trading::plugin::PluginModule::load(path.toStdString(), trading::plugin::TrustDecision{true, "test"});
    REQUIRE(mod);
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    history::HistoryService hist(*s.market, cal, master, hub);
    fx::FxService fx(hub, hist, master, *s.market);
    indicators::IndicatorHost host(hist, master, cal, SWA_TEST_TZDATA);
    int lookups = 0;
    host.set_module_lookup([&](const QString& id) -> std::optional<trading::plugin::PluginModule> {
        ++lookups;
        if (id == "swa.ma") return mod.value();
        return std::nullopt;
    });
    ui::AppContext ctx;
    ctx.hub = &hub;
    ctx.market = s.market.get();
    ctx.user = s.user.get();
    ctx.calendar = &cal;
    ctx.master = &master;
    ctx.history = &hist;
    ctx.fx = &fx;
    ctx.indicators = &host;
    Instrument in;
    in.code = "EMAT";
    in.exchange = "US";
    in.currency = "USD";
    in.synthetic = true;
    in.id = master.ensure(in);
    QVector<BarRec> bars;
    std::vector<double> closes;
    QDate d(2026, 3, 2);
    while (bars.size() < 60) {
        if (d.dayOfWeek() <= 5) {
            const double c = 100 + bars.size() * 0.5 + (bars.size() % 3);
            closes.push_back(c);
            bars.push_back(bar(utc(d.year(), d.month(), d.day()), c, c + 1, c - 1, c, 1000, 86400000LL));
        }
        d = d.addDays(1);
    }
    s.market->write_bars(in.id, SourceInterval::D1, bars);
    ui::ChartWindow w(ctx, "chart-ema");
    w.set_instrument(in);
    // Three EMAs of one script: lengths 7, 14 and 20, plus a saved value the script never declared.
    w.add_indicator("swa.ma", QJsonObject{{"ma_type", "ema"}, {"length", 7}});
    w.add_indicator("swa.ema", QJsonObject{{"length", 14}});  // the former EMA id still works
    w.add_indicator("swa.ma", QJsonObject{{"ma_type", "ema"}, {"length", 20}, {"color", "#FF0000FF"}});
    QVector<chart::LayerItem> items;
    for (const auto& l : w.layers())
        for (const auto& it : l.items) items.push_back(it);
    REQUIRE(items.size() == 3);
    auto last_value = [&](const chart::LayerItem& it) {
        const auto* st = host.study(w.study_uid(it.id));
        if (!st) return std::nan("");
        auto p = st->model.plots.find(1);
        return p == st->model.plots.end() || p->second.values.empty() ? std::nan("") : p->second.values.back();
    };
    for (int i = 0; i < 100; ++i) {
        spin(30);
        if (std::isfinite(last_value(items[0])) && std::isfinite(last_value(items[1])) && std::isfinite(last_value(items[2]))) break;
    }
    auto ema = [&](int n) {
        double e = 0;
        for (int i = 0; i < n; ++i) e += closes[i] / n;
        for (std::size_t i = n; i < closes.size(); ++i) e += (closes[i] - e) * 2.0 / (n + 1);
        return e;
    };
    CHECK(last_value(items[0]) == Approx(ema(7)));
    CHECK(last_value(items[1]) == Approx(ema(14)));
    CHECK(last_value(items[2]) == Approx(ema(20)));
    // The legend and layer manager show each instance's inputs.
    CHECK(w.input_summary(items[0]).startsWith("EMA 7 close"));
    CHECK(w.input_summary(items[2]).startsWith("EMA 20 close"));
    // The undeclared saved value was dropped from the item, not reported on every reload.
    spin(50);
    for (const auto& l : w.layers())
        for (const auto& it : l.items)
            if (it.id == items[2].id) CHECK(it.inputs == QJsonObject{{"ma_type", "ema"}, {"length", 20}});
    CHECK(host.study(w.study_uid(items[2].id))->notices.isEmpty());
    // The Settings dialog: OK keeps a new length as one undo step; Cancel restores the previous one.
    auto length_of = [&](const QString& id) {
        for (const auto& l : w.layers())
            for (const auto& it : l.items)
                if (it.id == id) return it.inputs.value("length").toInt();
        return -1;
    };
    auto edit_length = [&](int value, bool ok) {
        QTimer::singleShot(150, [value, ok] {
            auto* dlg = qobject_cast<ui::LayerSettingsDialog*>(QApplication::activeModalWidget());
            CHECK(dlg);
            if (!dlg) return;
            dlg->findChildren<QSpinBox*>().front()->setValue(value);  // the first input is Length
            auto* bb = dlg->findChild<QDialogButtonBox*>();
            bb->button(ok ? QDialogButtonBox::Ok : QDialogButtonBox::Cancel)->click();
        });
        w.edit_item_settings(items[0].id);
    };
    edit_length(9, true);
    CHECK(length_of(items[0].id) == 9);
    edit_length(30, false);
    CHECK(length_of(items[0].id) == 9);
    w.undo();
    CHECK(length_of(items[0].id) == 7);
    // A saved default applies to new instances.
    s.user->set_setting("indicator_defaults/swa.ma", QJsonObject{{"inputs", QJsonObject{{"length", 9}}}}.toVariantMap());
    w.add_indicator("swa.ma");
    bool found = false;
    for (const auto& l : w.layers())
        for (const auto& it : l.items)
            if (it.inputs == QJsonObject{{"length", 9}}) found = true;
    CHECK(found);
}

namespace {
// A local stand-in for EODHD's WebSocket endpoint: answers each connection with `answer`
// (or closes it when empty) and counts connections.
struct FakeWsServer {
    QWebSocketServer server{"fake", QWebSocketServer::NonSecureMode};
    QString answer;
    int connections{0};
    QList<QWebSocket*> clients;
    explicit FakeWsServer(QString a) : answer(std::move(a)) {
        REQUIRE(server.listen(QHostAddress::LocalHost, 0));
        QObject::connect(&server, &QWebSocketServer::newConnection, [this] {
            auto* c = server.nextPendingConnection();
            ++connections;
            clients << c;
            if (answer.isEmpty()) c->close();
            else c->sendTextMessage(answer);
        });
    }
    QString base() const { return QString("ws://127.0.0.1:%1/").arg(server.serverPort()); }
};
std::pair<eodhd::WsProbeResult, QString> probe(const QString& base) {
    std::optional<std::pair<eodhd::WsProbeResult, QString>> out;
    QObject ctx;
    eodhd::probe_websocket(base, "TESTKEY", &ctx, 3000, [&](eodhd::WsProbeResult r, QString why) { out = std::pair{r, why}; });
    for (int i = 0; i < 200 && !out; ++i) spin(20);
    REQUIRE(out);
    return *out;
}
}  // namespace

TEST_CASE("the WebSocket test tells an allowed key from a refused one", "[eodhd][plan]") {
    // EODHD's answers, as observed: an accepted key, and a refused one (note the field name).
    FakeWsServer ok(R"({"status_code":200,"message":"Authorized"})");
    CHECK(probe(ok.base()).first == eodhd::WsProbeResult::Available);
    FakeWsServer refused(R"({"status":403,"message":"Server error"})");
    const auto r = probe(refused.base());
    CHECK(r.first == eodhd::WsProbeResult::Refused);
    CHECK(r.second.contains("403"));
    FakeWsServer closes("");  // closes without answering
    CHECK(probe(closes.base()).first == eodhd::WsProbeResult::Refused);
    QString dead;
    {
        FakeWsServer gone("x");
        dead = gone.base();
    }  // nothing listens there any more
    CHECK(probe(dead).first == eodhd::WsProbeResult::Unknown);
}

TEST_CASE("a refused stream stops reconnecting and reports it", "[eodhd][plan]") {
    FakeWsServer refused(R"({"status":403,"message":"Server error"})");
    hub::DataHub hub;
    eodhd::WsManager ws(hub, refused.base());
    ws.set_api_key("TESTKEY");
    QString why;
    QObject::connect(&ws, &eodhd::WsManager::refused, [&](const QString&, const QString& m) { why = m; });
    eodhd::WsSymbol s;
    s.stream = eodhd::Stream::US;
    s.ws_symbol = "AAPL";
    s.instrument = 1;
    ws.set_subscriptions({s});
    for (int i = 0; i < 100 && why.isEmpty(); ++i) spin(20);
    CHECK(why.contains("403"));
    spin(2500);  // the reconnect back-off starts at about 1 s
    CHECK(refused.connections == 1);
    ws.shutdown();
}

TEST_CASE("the plan monitor learns what the key allows and locks out the rest", "[eodhd][plan]") {
    TempStores s;
    hub::DataHub hub;
    struct FakeEod final : eodhd::HttpTransport {
        void get(const QUrl& url, const QByteArray&, std::function<void(eodhd::HttpResponse)> done) override {
            eodhd::HttpResponse r;
            const QString p = url.path();
            if (p.endsWith("/user")) {
                r.status = 200;
                r.body = R"({"dailyRateLimit":20,"apiRequests":0,"subscriptionType":"free"})";
            } else if (p.contains("/intraday/")) {
                r.status = 403;
            } else if (p.contains("/real-time/")) {
                r.status = 200;
                r.body = R"({"code":"AAPL.US","timestamp":1700000000,"open":1,"high":1,"low":1,"close":1,"volume":1,"previousClose":1})";
            } else {
                r.status = 404;
            }
            QTimer::singleShot(1, [done, r] { done(r); });
        }
    };
    eodhd::RequestPlanner planner(hub, *s.market, std::make_unique<FakeEod>(), "https://fake.invalid/api/");
    planner.set_api_key("TESTKEY");
    eodhd::EodhdClient client(planner);
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    history::HistoryService hist(*s.market, cal, master, hub);
    history::QuoteService quotes(hub, hist, cal);
    app::EodhdLiveProvider live(hub, client, quotes);
    app::PlanMonitor plan(hub, *s.user, planner, live, hist);
    plan.set_probe([](const QString&, app::PlanMonitor::ProbeDone done) {
        QTimer::singleShot(1, [done] { done(eodhd::WsProbeResult::Refused, "the real-time stream refused the key (403 Server error)"); });
    });
    plan.start("TESTKEY");
    planner.sync_user();
    // One intraday refusal for a US symbol settles intraday; a delayed quote confirms delayed quotes.
    client.intraday("AAPL.US", SourceInterval::M5, 1700000000, 1700086400, eodhd::Interactive, [](auto, auto, auto) {});
    client.real_time({"AAPL.US"}, eodhd::PanelRefresh, [](auto, auto) {});
    for (int i = 0; i < 100 && !(plan.settled() && plan.features().intraday == hub::Availability::No &&
                                  plan.features().delayed_quotes == hub::Availability::Yes);
         ++i)
        spin(20);
    const auto f = hub.last(hub::PlanTopic{});
    REQUIRE(f);
    CHECK(f->realtime == hub::Availability::No);
    CHECK(f->realtime_note.contains("403"));
    CHECK(f->intraday == hub::Availability::No);
    CHECK(f->delayed_quotes == hub::Availability::Yes);
    CHECK(f->plan == "free");
    CHECK(!hist.intraday_available());  // no more intraday requests
    // Without a stream every demand is polled.
    Instrument in;
    in.code = "AAPL";
    in.exchange = "US";
    in.id = master.ensure(in);
    live.set_demands({{in, 1}}, {});
    const auto st = hub.last(hub::FeedStatusTopic{in.id});
    REQUIRE(st);
    CHECK(st->state == "delayed");
    // Saved per key: the same key starts from what was learnt, another key from unknown.
    app::PlanMonitor again(hub, *s.user, planner, live, hist);
    again.set_probe([](const QString&, app::PlanMonitor::ProbeDone) {});  // never answers
    again.start("TESTKEY");
    CHECK(again.features().intraday == hub::Availability::No);
    CHECK(again.features().realtime == hub::Availability::No);
    again.start("ANOTHERKEY");
    CHECK(again.features().intraday == hub::Availability::Unknown);
    CHECK(hist.intraday_available());
    live.shutdown();
}

TEST_CASE("streamed symbols that never deliver while their market is open fall back to polling", "[eodhd][plan]") {
    // A stream that accepts the key but only carries ETH-USD (as test keys carry only some symbols).
    QWebSocketServer server("fake", QWebSocketServer::NonSecureMode);
    REQUIRE(server.listen(QHostAddress::LocalHost, 0));
    QObject::connect(&server, &QWebSocketServer::newConnection, [&] {
        auto* c = server.nextPendingConnection();
        c->sendTextMessage(R"({"status_code":200,"message":"Authorized"})");
        QObject::connect(c, &QWebSocket::textMessageReceived, c, [c](const QString& msg) {
            if (msg.contains("subscribe")) c->sendTextMessage(R"({"s":"ETH-USD","p":2000.5,"q":0.1,"t":1700000000000})");
        });
    });
    TempStores s;
    hub::DataHub hub;
    struct NoRest final : eodhd::HttpTransport {
        void get(const QUrl&, const QByteArray&, std::function<void(eodhd::HttpResponse)> done) override {
            eodhd::HttpResponse r;
            r.status = 404;
            QTimer::singleShot(1, [done, r] { done(r); });
        }
    };
    eodhd::RequestPlanner planner(hub, *s.market, std::make_unique<NoRest>(), "https://fake.invalid/api/");
    planner.set_api_key("TESTKEY");
    eodhd::EodhdClient client(planner);
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    history::HistoryService hist(*s.market, cal, master, hub);
    history::QuoteService quotes(hub, hist, cal);
    app::EodhdLiveProvider live(hub, client, quotes, &cal, QString("ws://127.0.0.1:%1/").arg(server.serverPort()));
    live.set_api_key("TESTKEY");
    live.set_silence_check(600, 100);
    live.set_websockets_available(true);
    auto make = [&](const QString& code) {
        Instrument in;
        in.code = code;
        in.exchange = "CC";  // crypto: always open
        in.id = master.ensure(in);
        return in;
    };
    const Instrument btc = make("BTC-USD"), eth = make("ETH-USD");
    live.set_demands({{btc, 1}, {eth, 1}}, {});
    CHECK(hub.last(hub::FeedStatusTopic{btc.id})->state == "live");
    for (int i = 0; i < 100 && live.silent_symbols().isEmpty(); ++i) spin(30);
    CHECK(live.silent_symbols() == QSet<QString>{"crypto:BTC-USD"});
    const auto b = hub.last(hub::FeedStatusTopic{btc.id});
    CHECK(b->state == "delayed");
    CHECK(b->message.contains("delivers nothing"));
    CHECK(hub.last(hub::FeedStatusTopic{eth.id})->state == "live");  // it delivered: stays streamed
    live.shutdown();
}

TEST_CASE("a chart window locks out intraday when the plan lacks it", "[ui][plan]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    history::HistoryService hist(*s.market, cal, master, hub);
    fx::FxService fx(hub, hist, master, *s.market);
    indicators::IndicatorHost host(hist, master, cal, SWA_TEST_TZDATA);
    ui::AppContext ctx;
    ctx.hub = &hub;
    ctx.market = s.market.get();
    ctx.user = s.user.get();
    ctx.calendar = &cal;
    ctx.master = &master;
    ctx.history = &hist;
    ctx.fx = &fx;
    ctx.indicators = &host;
    ui::ChartWindow w(ctx, "chart-plan");
    w.set_interval(Interval::M5);
    CHECK(w.interval() == Interval::M5);
    hub::PlanFeatures f;
    f.intraday = hub::Availability::No;
    hub.publish(hub::PlanTopic{}, f);
    spin(50);
    CHECK(w.interval() == Interval::D1);  // switched to daily
    w.set_interval(Interval::H1);         // e.g. from a linked window
    CHECK(w.interval() == Interval::D1);
    auto* combo = w.findChild<QComboBox*>();
    REQUIRE(combo);
    auto* model = qobject_cast<QStandardItemModel*>(combo->model());
    REQUIRE(model);
    CHECK(!model->item(combo->findData(int(Interval::M5)))->isEnabled());
    CHECK(model->item(combo->findData(int(Interval::D1)))->isEnabled());
    f.intraday = hub::Availability::Yes;  // e.g. after an upgrade
    hub.publish(hub::PlanTopic{}, f);
    spin(50);
    CHECK(model->item(combo->findData(int(Interval::M5)))->isEnabled());
}

TEST_CASE("switching a symbol off in Live symbols stops its live feed everywhere", "[live]") {
    TempStores s;
    hub::DataHub hub;
    market::InstrumentMaster master(*s.market, "");
    history::LiveBarBuilder builder(hub, *s.market);
    struct FakeLive final : market::ILiveProvider {
        QVector<QPair<Instrument, int>> last;
        void set_demands(const QVector<QPair<Instrument, int>>& i, const QVector<QPair<QString, int>>&) override { last = i; }
    } provider;
    app::LiveCoordinator coordinator(hub, master, builder, &provider);
    Instrument btc;
    btc.code = "BTC-USD";
    btc.exchange = "CC";
    btc.currency = "USD";
    btc.id = master.ensure(btc);
    QObject chart, watchlist;
    chart.setProperty("swaLiveUser", "Chart: BTC-USD.CC - 5m");
    watchlist.setProperty("swaLiveUser", "Watchlist");
    auto d1 = hub.subscribe(hub::TradeTopic{btc.id}, &chart, [](const hub::TradeEvent&) {}, hub::Throttle::none(), hub::ChartDemand);
    auto d2 = hub.subscribe(hub::TradeTopic{btc.id}, &watchlist, [](const hub::TradeEvent&) {}, hub::Throttle::none(), hub::WatchlistDemand);
    QVector<hub::LiveSymbol> rows;
    auto rows_sub = hub.subscribe(hub::LiveSymbolsTopic{}, &chart, [&](const QVector<hub::LiveSymbol>& r) { rows = r; });
    hub::FeedStatus feed;
    auto feed_sub = hub.subscribe(hub::FeedStatusTopic{btc.id}, &chart, [&](const hub::FeedStatus& f) { feed = f; });
    spin(400);
    REQUIRE(provider.last.size() == 1);
    CHECK(provider.last[0].first.id == btc.id);
    CHECK(provider.last[0].second == hub::ChartDemand);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].name == "BTC-USD.CC");
    CHECK(rows[0].users == QStringList{"Chart: BTC-USD.CC - 5m", "Watchlist"});
    CHECK_FALSE(rows[0].muted);
    // Switched off: no stream slot or polling, and everything that shows its feed says so.
    hub.publish(hub::LiveMutedTopic{}, QStringList{"BTC-USD.CC"});
    spin(400);
    CHECK(provider.last.isEmpty());
    CHECK(feed.state == "off");
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].muted);
    CHECK(rows[0].users.size() == 2);
    // Nothing wants it any more: still listed, so it can be switched back on.
    d1.reset();
    d2.reset();
    spin(400);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].muted);
    CHECK(rows[0].users.isEmpty());
    CHECK(rows[0].instrument == btc.id);
    hub.publish(hub::LiveMutedTopic{}, QStringList{});
    spin(400);
    CHECK(rows.isEmpty());
}

TEST_CASE("a chart window's Live toggle releases its live feed and is saved", "[ui][live]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    history::HistoryService hist(*s.market, cal, master, hub);
    fx::FxService fx(hub, hist, master, *s.market);
    indicators::IndicatorHost host(hist, master, cal, SWA_TEST_TZDATA);
    ui::AppContext ctx;
    ctx.hub = &hub;
    ctx.market = s.market.get();
    ctx.user = s.user.get();
    ctx.calendar = &cal;
    ctx.master = &master;
    ctx.history = &hist;
    ctx.fx = &fx;
    ctx.indicators = &host;
    Instrument in;
    in.code = "SYNTH";
    in.exchange = "US";
    in.currency = "USD";
    in.id = master.ensure(in);
    const QString key = QString::number(in.id);
    ui::ChartWindow w(ctx, "chart-live");
    w.set_instrument(in);
    w.set_interval(Interval::M5);
    CHECK(hub.demand_priority("trade", key) == hub::ChartDemand);
    CHECK(hub.demand_users("trade", key) == QStringList{"Chart: SYNTH.US - 5m"});
    w.set_live(false);
    CHECK(hub.demand_priority("trade", key) == hub::NoDemand);  // the slot is free for something else
    CHECK(w.state()["live"].toBool() == false);
    {
        ui::ChartWindow w2(ctx, "chart-live-2");
        w2.restore(w.state());
        CHECK_FALSE(w2.live());
        CHECK(hub.demand_priority("trade", key) == hub::NoDemand);
    }
    w.set_live(true);
    CHECK(hub.demand_priority("trade", key) == hub::ChartDemand);
    // Switched off in the Live symbols panel: the window keeps its own toggle on but asks for nothing.
    hub.publish(hub::LiveMutedTopic{}, QStringList{"SYNTH.US"});
    spin(50);
    CHECK(w.live());
    CHECK_FALSE(w.live_effective());
    CHECK(hub.demand_priority("trade", key) == hub::NoDemand);
    hub.publish(hub::LiveMutedTopic{}, QStringList{});
    spin(50);
    CHECK(w.live_effective());
    CHECK(hub.demand_priority("trade", key) == hub::ChartDemand);
}

namespace {
Millis utc_ms(int y, int mo, int d, int h, int mi = 0) {
    return QDateTime(QDate(y, mo, d), QTime(h, mi), QTimeZone::UTC).toMSecsSinceEpoch();
}
const BarRec* bar_at(const BarSeriesPtr& s, Millis t) {
    for (const auto& b : s->bars)
        if (b.t == t) return &b;
    return nullptr;
}
}  // namespace

TEST_CASE("exchange calendars from EODHD: lunch breaks, extended hours, holidays and early closes", "[market][calendar]") {
    // v2 (this year's holidays and early closes, extended hours) merged with v1 (holiday history).
    const QJsonObject v2 = QJsonDocument::fromJson(R"({"Name":"Synthetic","Code":"US","Timezone":"America/New_York",
        "TradingHours":{"Open":"09:30:00","Close":"16:00:00","WorkingDays":"Mon, Tue, Wed, Thu, Fri",
                        "PreMarketOpen":"04:00:00","PreMarketClose":"09:30:00","AfterHoursOpen":"16:00:00","AfterHoursClose":"20:00:00"},
        "ExchangeHolidays":{"2026-11-26":{"Holiday":"Thanksgiving","Type":"Official"},
                            "2026-11-27":{"Holiday":"Day after Thanksgiving","Type":"EarlyClose","EarlyClose":"13:00:00"}}})")
                               .object();
    const QJsonObject v1 = QJsonDocument::fromJson(R"({"Timezone":"America/New_York",
        "TradingHours":{"Open":"09:30:00","Close":"16:00:00","WorkingDays":"Mon,Tue,Wed,Thu,Fri"},
        "ExchangeHolidays":{"0":{"Holiday":"Old holiday","Date":"2016-01-01","Type":"official"},
                            "1":{"Holiday":"Thanksgiving","Date":"2026-11-26","Type":"official"}},
        "ExchangeEarlyCloseDays":{"0":{"Holiday":"Christmas Eve","Date":"2026-12-24","Type":"official","EarlyClose":"13:00"}}})")
                               .object();
    const QJsonObject merged = eodhd::EodhdClient::merge_exchange_calendar(v2, v1);
    CHECK(merged["source"].toString() == "v2");
    CHECK(merged["PreMarketOpen"].toString() == "04:00:00");
    CHECK(merged["Holidays"].toArray().size() == 2);  // 2016-01-01 and 2026-11-26, once each
    CHECK(merged["EarlyCloses"].toObject().size() == 2);
    TempStores s;
    store::ExchangeRow row;
    row.code = "US";
    row.details = merged;
    row.details_fetched_at = QDateTime::currentMSecsSinceEpoch();
    s.market->upsert_exchange(row);
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    QStringList asked;
    cal.set_details_wanted([&](const QString& e) { asked << e; });
    CHECK(cal.is_open("US", utc_ms(2026, 11, 26, 15)) == false);  // Thanksgiving, 10:00 New York
    CHECK(cal.is_open("US", utc_ms(2026, 11, 27, 17, 30)) == true);  // 12:30, before the early close
    CHECK(cal.is_open("US", utc_ms(2026, 11, 27, 18, 30)) == false);  // 13:30, after it
    CHECK(cal.is_open("US", utc_ms(2026, 11, 27, 21, 30), SessionMode::Extended) == true);   // after-hours runs to 17:00
    CHECK(cal.is_open("US", utc_ms(2026, 11, 27, 22, 30), SessionMode::Extended) == false);
    CHECK(cal.is_open("US", utc_ms(2026, 11, 30, 10), SessionMode::Extended) == true);  // 05:00 pre-market
    CHECK(cal.is_open("US", utc_ms(2026, 11, 30, 10)) == false);
    CHECK(cal.is_open("US", utc_ms(2026, 12, 24, 19)) == false);  // v1's early close: 14:00 on Christmas Eve
    CHECK(asked.isEmpty());  // fresh details: nothing to fetch
    // A lunch break splits the regular session.
    QJsonObject hk;
    hk["Timezone"] = "Asia/Hong_Kong";
    hk["Open"] = "09:30:00";
    hk["Close"] = "16:00:00";
    hk["WorkingDays"] = "Mon, Tue, Wed, Thu, Fri";
    hk["LunchBreakStart"] = "12:00:00";
    hk["LunchBreakEnd"] = "13:00:00";
    const auto sessions = market::MarketCalendar::from_details("HK", hk);
    REQUIRE(sessions.regular.segments.size() == 2);
    CHECK(sessions.regular.segments[0].end_minute == 12 * 60);
    CHECK(sessions.regular.segments[1].start_minute == 13 * 60);
    // An exchange with no details is asked for, once.
    cal.sessions("LSE");
    cal.sessions("LSE");
    CHECK(asked == QStringList{"LSE"});
}

TEST_CASE("a series keeps a slot for every period of trading time: missing, not yet published, or quiet", "[history][gaps]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    Instrument in;
    in.code = "SYNTH";
    in.exchange = "US";
    in.currency = "USD";
    in.id = master.ensure(in);
    s.market->negative_put("no1m:SYNTH.US", QDateTime::currentMSecsSinceEpoch() + 86400000LL);  // a 5-minute source
    // Monday 16 Nov 2026, regular hours 09:30-16:00 New York = 14:30-21:00 UTC.
    QVector<BarRec> bars;
    QVector<Millis> quiet;
    for (Millis t = utc_ms(2026, 11, 16, 14, 30); t < utc_ms(2026, 11, 16, 21); t += 300000) {
        if (t >= utc_ms(2026, 11, 16, 16) && t < utc_ms(2026, 11, 16, 16, 30)) continue;  // 11:00-11:30: no data
        if (t == utc_ms(2026, 11, 16, 17)) {
            quiet << t;  // 12:00: EODHD's empty row, nothing traded
            continue;
        }
        bars << bar(t, 10, 11, 9, 10.5, 100, 300000);
    }
    bars << bar(utc_ms(2026, 11, 16, 21), 10.5, 10.6, 10.4, 10.55, 5000, 300000);  // 16:00 closing auction
    bars << bar(utc_ms(2026, 11, 16, 11), 10, 10, 10, 10, 10, 300000);             // 06:00 pre-market
    bars << bar(utc_ms(2026, 11, 21, 15), 10, 10, 10, 10, 10, 300000);             // a Saturday: outside hours
    for (Millis t = utc_ms(2026, 11, 17, 14, 30); t < utc_ms(2026, 11, 17, 15); t += 300000) bars << bar(t, 11, 12, 10, 11.5, 100, 300000);
    std::sort(bars.begin(), bars.end(), [](const BarRec& a, const BarRec& b) { return a.t < b.t; });
    s.market->write_bars(in.id, SourceInterval::M5, bars);
    s.market->write_no_trade(in.id, SourceInterval::M5, quiet);
    // EODHD's data is final up to Tuesday 00:00; after that it may still arrive.
    s.market->add_coverage(in.id, SourceInterval::M5, utc_ms(2026, 11, 16, 0), utc_ms(2026, 11, 17, 0), 0);
    s.market->add_coverage(in.id, SourceInterval::M5, utc_ms(2026, 11, 17, 0), QDateTime::currentMSecsSinceEpoch(), 1);
    history::HistoryService hist(*s.market, cal, master, hub);
    const SeriesKey key{in.id, Interval::M5, SessionMode::Regular, AdjustMode::Raw, {}};
    const auto series = hist.build_now(key, utc_ms(2026, 11, 16, 0));
    REQUIRE(series);
    CHECK(series->source == "5m");
    // 11:00-11:30 keeps its six slots, marked missing.
    for (Millis t = utc_ms(2026, 11, 16, 16); t < utc_ms(2026, 11, 16, 16, 30); t += 300000) {
        const BarRec* h = bar_at(series, t);
        REQUIRE(h);
        CHECK(is_placeholder(*h));
        CHECK((h->status & kBarMissing));
        CHECK(std::isnan(h->c));
    }
    CHECK(series->missing_slots == 6);
    // The quiet slot is compressed like a closure: no bar and no placeholder.
    CHECK(bar_at(series, utc_ms(2026, 11, 16, 17)) == nullptr);
    // The closing auction is kept and labelled; pre-market is left out of a regular-hours chart; the
    // Saturday bar is outside trading hours and counted.
    REQUIRE(bar_at(series, utc_ms(2026, 11, 16, 21)));
    CHECK((bar_at(series, utc_ms(2026, 11, 16, 21))->status & kBarAuction));
    CHECK(bar_at(series, utc_ms(2026, 11, 16, 11)) == nullptr);
    CHECK(series->outside_hours == 1);
    CHECK(series->notice.contains("outside trading hours"));
    // Tuesday after 10:00: not yet published (EODHD's data there is not final).
    const BarRec* p = bar_at(series, utc_ms(2026, 11, 17, 15));
    REQUIRE(p);
    CHECK((p->status & kBarPending));
    CHECK(series->pending_slots > 0);
    // Placeholders go to indicators as missing bars.
    CHECK(history::HistoryService::to_ntf(*p, true).missing);
    CHECK_FALSE(history::HistoryService::to_ntf(*bar_at(series, utc_ms(2026, 11, 16, 14, 30)), true).missing);
}

TEST_CASE("1-minute data: a short quiet spell is compressed, a long hole is marked; partial bars are incomplete", "[history][gaps]") {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    market::InstrumentMaster master(*s.market, "");
    Instrument coin;
    coin.code = "QUIET-USD";
    coin.exchange = "CC";
    coin.currency = "USD";
    coin.id = master.ensure(coin);
    QVector<BarRec> bars;
    for (Millis t = utc_ms(2026, 11, 16, 0); t < utc_ms(2026, 11, 16, 2); t += 60000) {
        if (t >= utc_ms(2026, 11, 16, 0, 30) && t < utc_ms(2026, 11, 16, 0, 40)) continue;  // 10 minutes: quiet
        if (t >= utc_ms(2026, 11, 16, 1, 0) && t < utc_ms(2026, 11, 16, 1, 20)) continue;   // 20 minutes: missing
        bars << bar(t, 100, 101, 99, 100.5);
    }
    s.market->write_bars(coin.id, SourceInterval::M1, bars);
    s.market->add_coverage(coin.id, SourceInterval::M1, utc_ms(2026, 11, 16, 0), utc_ms(2026, 11, 16, 2), 0);
    history::HistoryService hist(*s.market, cal, master, hub);
    const auto m1 = hist.build_now(SeriesKey{coin.id, Interval::M1, SessionMode::Regular, AdjustMode::Raw, {}}, utc_ms(2026, 11, 16, 0));
    REQUIRE(m1);
    CHECK(bar_at(m1, utc_ms(2026, 11, 16, 0, 35)) == nullptr);  // compressed
    for (Millis t = utc_ms(2026, 11, 16, 1, 0); t < utc_ms(2026, 11, 16, 1, 20); t += 60000) {
        const BarRec* h = bar_at(m1, t);
        REQUIRE(h);
        CHECK((h->status & kBarMissing));
    }
    // 15-minute bars from 5-minute data: a missing 5-minute slot makes its bar incomplete; a slot
    // in which nothing traded does not.
    Instrument st;
    st.code = "PART";
    st.exchange = "US";
    st.currency = "USD";
    st.id = master.ensure(st);
    s.market->negative_put("no1m:PART.US", QDateTime::currentMSecsSinceEpoch() + 86400000LL);
    QVector<BarRec> b5;
    for (Millis t = utc_ms(2026, 11, 16, 14, 30); t < utc_ms(2026, 11, 16, 21); t += 300000) {
        if (t == utc_ms(2026, 11, 16, 15, 5) || t == utc_ms(2026, 11, 16, 15, 20)) continue;
        b5 << bar(t, 10, 11, 9, 10.5, 100, 300000);
    }
    s.market->write_bars(st.id, SourceInterval::M5, b5);
    s.market->write_no_trade(st.id, SourceInterval::M5, {utc_ms(2026, 11, 16, 15, 20)});
    s.market->add_coverage(st.id, SourceInterval::M5, utc_ms(2026, 11, 16, 0), utc_ms(2026, 11, 17, 0), 0);
    const auto m15 = hist.build_now(SeriesKey{st.id, Interval::M15, SessionMode::Regular, AdjustMode::Raw, {}}, utc_ms(2026, 11, 16, 0));
    REQUIRE(m15);
    REQUIRE(bar_at(m15, utc_ms(2026, 11, 16, 15, 0)));
    CHECK((bar_at(m15, utc_ms(2026, 11, 16, 15, 0))->status & kBarIncomplete));        // 10:05 New York missing
    REQUIRE(bar_at(m15, utc_ms(2026, 11, 16, 15, 15)));
    CHECK_FALSE((bar_at(m15, utc_ms(2026, 11, 16, 15, 15))->status & kBarIncomplete));  // 10:20 had no trades
    CHECK_FALSE((bar_at(m15, utc_ms(2026, 11, 16, 14, 30))->status & kBarIncomplete));
}

TEST_CASE("the chart draws a slot run without data as a band that keeps its width", "[chart][gaps]") {
    auto series = std::make_shared<BarSeries>();
    series->interval = Interval::M1;
    const Millis t0 = utc_ms(2026, 11, 27, 22);
    for (int i = 0; i < 200; ++i) {
        BarRec b = bar(t0 + i * 60000LL, 100, 101, 99, 100.5);
        if (i >= 120 && i < 150) {
            b.o = b.h = b.l = b.c = kNaN;
            b.v = kNaN;
            b.status = i < 140 ? kBarMissing : kBarPending;
        }
        series->bars << b;
    }
    chart::ChartView v;
    v.resize(800, 500);
    v.set_header("BTC-USD.CC", "USD", Interval::M1, 2);
    v.set_series(series, false);
    CHECK(v.display_bars().size() == 200);  // the slots keep their places on the axis
    const auto gaps = v.data_gaps();
    REQUIRE(gaps.size() == 2);
    CHECK(gaps[0].first == 120);
    CHECK(gaps[0].last == 139);
    CHECK_FALSE(gaps[0].pending);
    CHECK(gaps[0].trading == 20 * 60000LL);
    CHECK(gaps[1].pending);
    v.set_render_log(true);
    v.grab();
    CHECK(v.render_log().filter("gap 120..139 missing minutes=20").size() == 1);
    CHECK(v.render_log().filter("gap 140..149 pending minutes=10").size() == 1);
}

TEST_CASE("whether a market is open: forex weekends, crypto always, unknown hours never claimed", "[market]") {
    TempStores s;
    market::MarketCalendar cal(*s.market, SWA_TEST_TZDATA);
    const auto utc = [](int d, int h, int m = 0) {
        return QDateTime(QDate(2026, 11, d), QTime(h, m), QTimeZone::UTC).toMSecsSinceEpoch();
    };
    // 27 Nov 2026 is a Friday, 28 a Saturday, 29 a Sunday, 30 a Monday.
    CHECK(cal.is_open("FOREX", utc(27, 21, 59)) == true);
    CHECK(cal.is_open("FOREX", utc(27, 22, 0)) == false);  // closes Friday 22:00 UTC
    CHECK(cal.is_open("FOREX", utc(28, 22, 0)) == false);  // the Saturday of the GBPEUR question
    CHECK(cal.is_open("FOREX", utc(29, 21, 59)) == false);
    CHECK(cal.is_open("FOREX", utc(29, 22, 0)) == true);   // opens Sunday 22:00 UTC
    CHECK(cal.is_open("CC", utc(28, 22, 0)) == true);      // crypto trades every day
    CHECK(cal.is_open("US", utc(28, 15, 0)) == false);
    CHECK(cal.is_open("US", utc(30, 15, 0)) == true);      // 10:00 New York on a Monday
    CHECK_FALSE(cal.is_open("INDX", utc(28, 3, 0)).has_value());  // index hours are not known
    CHECK_FALSE(cal.is_open("XYZ", utc(30, 3, 0)).has_value());   // nor an unknown exchange's
    // A forex weekend is not a gap in the data; an index night is never marked either.
    CHECK(history::trading_time_between(cal.open_calendar("FOREX"), utc(27, 22, 0), utc(29, 22, 0)) == 0);
    CHECK(history::trading_time_between(cal.open_calendar("FOREX"), utc(27, 21, 0), utc(29, 23, 0)) == 2 * 3600000LL);
    CHECK(history::trading_time_between(cal.open_calendar("INDX"), utc(27, 21, 0), utc(30, 14, 0)) == 0);
}

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    return Catch::Session().run(argc, argv);
}
