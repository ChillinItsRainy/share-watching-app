// SPDX-License-Identifier: Apache-2.0
// NTF runtime: IStudy, StudyBuilder (define()) and BarContext (on_bar()) (NTF spec §7, §8).
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "trading/alerts/alerts.hpp"
#include "trading/chart/chart.hpp"
#include "trading/core/color.hpp"
#include "trading/core/result.hpp"
#include "trading/core/value.hpp"
#include "trading/data/market_data.hpp"
#include "trading/inputs/inputs.hpp"
#include "trading/runtime/state.hpp"
#include "trading/series/ops.hpp"
#include "trading/series/series.hpp"
#include "trading/ta/ta.hpp"
#include "trading/time/session.hpp"
#include "trading/time/tz.hpp"

namespace trading {

enum class StudyKind : std::uint8_t { Indicator, Strategy };
enum class ResetReason : std::uint32_t { Reconfigure = 1, Replay = 2, DataChange = 3 };
enum class ExecutionMode : std::uint8_t { HistoricalBatch, RealtimeBarClose, RealtimeEveryUpdate, Replay, Backtest };

struct CalculationPolicy {
    std::optional<bool> on_every_realtime_update;
    bool on_order_fill{false};
};

struct BarState {
    bool is_first_dataset_bar{false};
    Value<bool> is_last_dataset_bar;
    bool is_latest_available_bar{false};
    bool is_historical{true};
    bool is_realtime{false};
    bool is_confirmed{true};
    bool is_new_bar{true};
    bool is_last_confirmed_history{false};
    bool is_first_realtime_bar{false};
    Value<bool> is_session_first;
    Value<bool> is_session_last;
    bool is_missing{false};  // a slot without data: every price source is missing (data::Bar::missing)
};

class StudyBuilder;
class BarContext;

class IStudy {
public:
    virtual ~IStudy() = default;
    virtual Result<void> define(StudyBuilder& builder) = 0;
    virtual Result<void> on_bar(BarContext& context) = 0;
    virtual Result<void> on_reset(ResetReason) { return {}; }
};

template <class T>
struct StudyDescriptorOf;  // specialised by TRADING_REGISTER_STUDY

namespace detail {

struct PlotBinding {
    chart::PlotDecl decl;
    std::uint64_t value_series{0};  // Series<double>
    std::uint64_t color_series{0};  // Series<Color>, 0 = static
};

struct AlertBinding {
    chart::AlertConditionDecl decl;
    std::uint64_t series{0};  // Series<bool>
    alerts::AlertOptions options;
};

struct BgBinding {
    std::uint64_t color_series{0};
    PaneId pane;
};

struct RegistryEntry {
    std::variant<chart::DrawingObject, chart::PriceHistogram, chart::Table> object;
    std::uint64_t version{0};
};

// Drawing-object registry with rollback and dirty tracking (NTF §7.4, §9.8 budgets).
class ChartRegistry {
public:
    std::map<std::uint64_t, RegistryEntry> live;
    std::set<std::uint64_t> dirty;
    std::uint64_t next_id{1};
    std::uint64_t version_counter{1};
    std::size_t max_objects{1000};
    std::size_t max_tables{100};
    std::size_t max_histogram_rows{50000};

    void begin_execution(bool confirmed);
    void commit() { has_saved_ = false; }
    void reset();
    Result<ObjectId> create(RegistryEntry e);
    Result<void> replace(ObjectId id, RegistryEntry e);
    Result<void> remove(ObjectId id);
    std::size_t count_kind(std::size_t index) const;
    std::size_t histogram_rows() const;

private:
    std::map<std::uint64_t, RegistryEntry> saved_;
    std::uint64_t saved_next_id_{1};
    bool has_saved_{false};
};

struct StudyCore {
    Graph graph;
    InputRegistry inputs;
    StateStore state;
    ChartRegistry registry;
    std::vector<PlotBinding> plots;
    std::vector<chart::FillDecl> fills;
    std::vector<chart::PaneDecl> panes;  // declared sub-panes (id >= 1)
    std::vector<AlertBinding> alert_conditions;
    std::vector<BgBinding> backgrounds;
    std::set<std::string> computed_keys;
    chart::LayerHints hints;
    bool overlay{true};
    bool own_pane_created{false};
    StudyKind kind{StudyKind::Indicator};
    bool kind_set{false};
    bool any_declaration{false};
    bool defining{false};
    bool indicator_profile{false};
    std::uint64_t next_plot_id{1};
    std::uint64_t next_fill_id{1};
    std::uint64_t next_alert_id{1};
    data::SymbolInfo symbol;
    data::DataContext context;
    const time::TzDatabase* tzdb{nullptr};
    std::vector<Timestamp> time_open, time_close;  // per bar, owned here for session-aware nodes
    // Market source node ids.
    std::uint64_t src_open{0}, src_high{0}, src_low{0}, src_close{0}, src_volume{0}, src_hl2{0}, src_hlc3{0},
        src_ohlc4{0}, src_hlcc4{0}, src_time{0}, src_time_close{0};
    // Execution state.
    data::Bar bar;
    BarState bar_state;
    std::vector<chart::DiagnosticEvent> pending_diagnostics;
    std::vector<chart::AlertEvent> pending_imperative_alerts;
    std::uint64_t diagnostics_emitted{0};

    void init_sources();
    Result<time::SessionCalendar> calendar(data::SessionSelection sel) const;
};

}  // namespace detail

// ================================================================ define() facades
class MarketSources {
public:
    explicit MarketSources(detail::StudyCore& c) : c_(&c) {}
    Series<double> open() const { return {&c_->graph, c_->src_open}; }
    Series<double> high() const { return {&c_->graph, c_->src_high}; }
    Series<double> low() const { return {&c_->graph, c_->src_low}; }
    Series<double> close() const { return {&c_->graph, c_->src_close}; }
    Series<double> volume() const { return {&c_->graph, c_->src_volume}; }
    Series<double> hl2() const { return {&c_->graph, c_->src_hl2}; }
    Series<double> hlc3() const { return {&c_->graph, c_->src_hlc3}; }
    Series<double> ohlc4() const { return {&c_->graph, c_->src_ohlc4}; }
    Series<double> hlcc4() const { return {&c_->graph, c_->src_hlcc4}; }
    Series<std::int64_t> time() const { return {&c_->graph, c_->src_time}; }
    Series<std::int64_t> time_close() const { return {&c_->graph, c_->src_time_close}; }
    Result<Series<double>> source(std::string_view name) const;

private:
    detail::StudyCore* c_;
};

class InputsBuilder {
public:
    explicit InputsBuilder(detail::StudyCore& c) : c_(&c) {}
    InputsBuilder& group(std::string name) {
        c_->inputs.set_group(std::move(name));
        return *this;
    }
    Result<Input<bool>> boolean(std::string key, std::string label, bool def, std::string tooltip = {});
    Result<Input<int>> integer(std::string key, std::string label, int def, int min, int max, int step = 1);
    Result<Input<double>> floating(std::string key, std::string label, double def, double min, double max,
                                  double step = 0.1);
    Result<Input<std::string>> string(std::string key, std::string label, std::string def);
    Result<Input<Series<double>>> source(std::string key, std::string label, std::string def = "close");
    Result<Input<std::string>> options(std::string key, std::string label, std::string def,
                                       std::vector<InputOption> options);
    Result<Input<Color>> color(std::string key, std::string label, Color def);
    Result<Input<Timeframe>> timeframe(std::string key, std::string label, Timeframe def);
    Result<Input<time::SessionSpec>> session(std::string key, std::string label, time::SessionSpec def);
    Result<Input<Timestamp>> datetime(std::string key, std::string label, Timestamp def);

private:
    detail::StudyCore* c_;
};

class TaFacade {
public:
    explicit TaFacade(detail::StudyCore& c) : c_(&c) {}
    Result<Series<double>> sma(const Series<double>& s, std::int64_t n) const { return ta::sma(s, n); }
    Result<Series<double>> ema(const Series<double>& s, std::int64_t n) const { return ta::ema(s, n); }
    Result<Series<double>> rma(const Series<double>& s, std::int64_t n) const { return ta::rma(s, n); }
    Result<Series<double>> wma(const Series<double>& s, std::int64_t n) const { return ta::wma(s, n); }
    // Volume-weighted moving average against the chart's volume.
    Result<Series<double>> vwma(const Series<double>& s, std::int64_t n) const;
    // A moving average chosen by key, for "MA type" inputs: "sma", "ema", "rma" (SMMA / Wilder),
    // "wma" or "vwma".
    Result<Series<double>> ma(std::string_view type, const Series<double>& s, std::int64_t n) const;
    Result<Series<double>> stdev(const Series<double>& s, std::int64_t n) const { return ta::stdev(s, n); }
    Result<Series<double>> highest(const Series<double>& s, std::int64_t n) const { return ta::highest(s, n); }
    Result<Series<double>> lowest(const Series<double>& s, std::int64_t n) const { return ta::lowest(s, n); }
    Result<Series<double>> rsi(const Series<double>& s, std::int64_t n) const { return ta::rsi(s, n); }
    Result<Series<double>> atr(std::int64_t n) const;
    Series<double> true_range() const;
    Result<ta::BandsResult> bbands(const Series<double>& s, std::int64_t n, double m) const {
        return ta::bbands(s, n, m);
    }
    Result<ta::MacdResult> macd(const Series<double>& s, std::int64_t f, std::int64_t sl, std::int64_t sig) const {
        return ta::macd(s, f, sl, sig);
    }
    Result<Series<double>> session_vwap(const Series<double>& s, const ta::SessionAnchor& a) const;
    Result<ta::VwapResult> session_vwap_bands(const Series<double>& s, const ta::SessionAnchor& a) const;

private:
    detail::StudyCore* c_;
};

class TimeFacade {
public:
    explicit TimeFacade(detail::StudyCore& c) : c_(&c) {}
    Result<time::SessionCalendar> session(data::SessionSelection sel) const { return c_->calendar(sel); }
    Result<ta::SessionAnchor> anchor(data::SessionSelection sel) const;

private:
    detail::StudyCore* c_;
};

class SeriesBuilder {
public:
    explicit SeriesBuilder(detail::StudyCore& c) : c_(&c) {}
    template <class T>
    Result<ComputedSeries<T>> computed(std::string key);

private:
    detail::StudyCore* c_;
};

class StateBuilder {
public:
    explicit StateBuilder(detail::StudyCore& c) : c_(&c) {}
    template <class T>
    Result<StateCell<T>> persistent(std::string key, T initial) {
        return c_->state.declare<T>(std::move(key), std::move(initial), StateCategory::Persistent);
    }
    template <class T>
    Result<StateCell<T>> transient(std::string key, T initial) {
        return c_->state.declare<T>(std::move(key), std::move(initial), StateCategory::Transient);
    }
    template <class T>
    Result<StateCell<T>> intrabar(std::string key, T initial, IntrabarResetPolicy policy,
                                  std::function<T(const T&)> fn = {}) {
        return c_->state.declare<T>(std::move(key), std::move(initial), StateCategory::Intrabar, policy,
                                    std::move(fn));
    }

private:
    detail::StudyCore* c_;
};

class ChartBuilder {
public:
    explicit ChartBuilder(detail::StudyCore& c) : c_(&c) {}
    Result<void> set_overlay(bool overlay);
    Result<PaneId> pane(std::string name);
    // Fixed price-scale range for a pane (0 = the study's own pane when not overlaying).
    Result<void> pane_scale(PaneId pane, double min, double max);
    Result<PlotId> plot(std::string title, const Series<double>& series, PlotStyle style, Color color,
                        chart::PlotOptions options = {});
    Result<PlotId> plot(std::string title, const Series<double>& series, PlotStyle style,
                        const Series<Color>& color, chart::PlotOptions options = {});
    Result<PlotId> shape(std::string title, const Series<bool>& when, Shape shape, Location location,
                         Color color = colors::blue, chart::PlotOptions options = {});
    Result<PlotId> shape_at(std::string title, const Series<bool>& when, const Series<double>& y, Shape shape,
                            Color color = colors::blue, chart::PlotOptions options = {});
    Result<PlotId> character(std::string title, const Series<bool>& when, std::string ch, Location location,
                             Color color = colors::blue, chart::PlotOptions options = {});
    Result<PlotId> hline(std::string title, double level, Color color, chart::LineStyle style = chart::LineStyle::Dashed,
                         double width = 1.0, PaneId pane = {});
    Result<void> fill(PlotId a, PlotId b, Color color, std::string title = {});
    Result<void> fill(PlotId a, double level, Color color, std::string title = {});
    Result<void> bgcolor(const Series<Color>& color, PaneId pane = {});
    // The pane a non-overlay study's outputs default to.
    PaneId own_pane();

private:
    Result<void> check_defining() const;
    Result<PlotId> add_plot(detail::PlotBinding p);
    detail::StudyCore* c_;
};

class AlertsBuilder {
public:
    explicit AlertsBuilder(detail::StudyCore& c) : c_(&c) {}
    Result<AlertId> condition(std::string key, const Series<bool>& when, std::string message_template,
                              AlertOptions options = {});

private:
    detail::StudyCore* c_;
};

class StudyBuilder {
public:
    explicit StudyBuilder(detail::StudyCore& c) : c_(&c) {}
    Result<void> set_kind(StudyKind kind);
    Result<void> set_calculation_policy(CalculationPolicy policy);
    Result<void> layer_hints(chart::LayerHints hints);
    MarketSources market() { return MarketSources(*c_); }
    InputsBuilder inputs() { return InputsBuilder(*c_); }
    TaFacade ta() { return TaFacade(*c_); }
    TimeFacade time() { return TimeFacade(*c_); }
    SeriesBuilder series() { return SeriesBuilder(*c_); }
    StateBuilder state() { return StateBuilder(*c_); }
    ChartBuilder chart() { return ChartBuilder(*c_); }
    AlertsBuilder alerts() { return AlertsBuilder(*c_); }
    const data::SymbolInfo& symbol() const { return c_->symbol; }
    const data::DataContext& context() const { return c_->context; }

private:
    detail::StudyCore* c_;
};

// ================================================================ on_bar() facades
class MarketContext {
public:
    explicit MarketContext(detail::StudyCore& c) : c_(&c) {}
    const data::Bar& bar() const { return c_->bar; }
    std::int64_t bar_index() const { return c_->graph.current; }
    const data::SymbolInfo& symbol() const { return c_->symbol; }

private:
    detail::StudyCore* c_;
};

class SeriesContext {
public:
    explicit SeriesContext(detail::StudyCore& c) : c_(&c) {}
    template <class T>
    Result<void> set(const ComputedSeries<T>& s, const Value<T>& v) {
        auto* n = c_->graph.node(s.raw_id());
        if (!n || !n->computed || s.graph() != &c_->graph)
            return Error(ErrorCode::InvalidArgument, "not a computed series of this study", "series");
        static_cast<detail::TypedNode<T>*>(n)->col.set(c_->graph.current, v);
        return {};
    }

private:
    detail::StudyCore* c_;
};

class StateContext {
public:
    explicit StateContext(detail::StudyCore& c) : c_(&c) {}
    template <class T>
    const T& get(const StateCell<T>& cell) const {
        return c_->state.get(cell);
    }
    template <class T>
    void set(const StateCell<T>& cell, T v) {
        c_->state.set(cell, std::move(v));
    }
    template <class T>
    T& modify(const StateCell<T>& cell) {
        return c_->state.modify(cell);
    }

private:
    detail::StudyCore* c_;
};

class ChartContext {
public:
    explicit ChartContext(detail::StudyCore& c) : c_(&c) {}
    Result<ObjectId> line(const chart::LineSpec& spec);
    Result<void> update_line(ObjectId id, const chart::LineSpec& spec);
    Result<ObjectId> label(const chart::LabelSpec& spec);
    Result<void> update_label(ObjectId id, const chart::LabelSpec& spec);
    Result<ObjectId> box(const chart::BoxSpec& spec);
    Result<void> update_box(ObjectId id, const chart::BoxSpec& spec);
    Result<ObjectId> price_histogram(const chart::PriceHistogramSpec& spec);
    Result<void> update_price_histogram(ObjectId id, const chart::PriceHistogramSpec& spec);
    Result<ObjectId> table(const chart::TableSpec& spec);
    Result<void> update_table(ObjectId id, const chart::TableSpec& spec);
    Result<void> remove(ObjectId id);
    bool exists(ObjectId id) const;

private:
    detail::StudyCore* c_;
};

class AlertContext {
public:
    explicit AlertContext(detail::StudyCore& c) : c_(&c) {}
#if !defined(NTF_PROFILE_INDICATOR)
    // Imperative alerts are excluded from the Indicator Profile (NTF §14.6 item 5).
    Result<void> emit(std::string key, std::string message, AlertOptions options = {});
#endif

private:
    detail::StudyCore* c_;
};

class DiagnosticsContext {
public:
    explicit DiagnosticsContext(detail::StudyCore& c) : c_(&c) {}
    void log(LogLevel level, std::string message);

private:
    detail::StudyCore* c_;
};

class TimeContext {
public:
    explicit TimeContext(detail::StudyCore& c) : c_(&c) {}
    const time::TimeZone* exchange_zone() const;

private:
    detail::StudyCore* c_;
};

class BarContext {
public:
    explicit BarContext(detail::StudyCore& c) : c_(&c) {}
    template <class T>
    Value<T> value(const Series<T>& s) const {
        if (s.graph() != &c_->graph) {
            push_invalid_series();
            return {};
        }
        return s.value_at_offset(0);
    }
    template <class T>
    Result<Value<T>> value(const Series<T>& s, std::int64_t bars_ago) const {
        if (s.graph() != &c_->graph)
            return Error(ErrorCode::InvalidArgument, "series does not belong to this study", "series");
        return s.checked_at(bars_ago);
    }
    MarketContext market() { return MarketContext(*c_); }
    SeriesContext series() { return SeriesContext(*c_); }
    StateContext state() { return StateContext(*c_); }
    ChartContext chart() { return ChartContext(*c_); }
    AlertContext alerts() { return AlertContext(*c_); }
    DiagnosticsContext diagnostics() { return DiagnosticsContext(*c_); }
    TimeContext time() { return TimeContext(*c_); }
    const BarState& bar_state() const { return c_->bar_state; }
    std::int64_t bar_index() const { return c_->graph.current; }

private:
    void push_invalid_series() const;
    detail::StudyCore* c_;
};

// ---------------------------------------------------------------- template definitions
template <class T>
Result<ComputedSeries<T>> SeriesBuilder::computed(std::string key) {
    if (!c_->defining) return Error(ErrorCode::InvalidConfiguration, "computed() is only valid in define()", "series");
    if (key.empty() || c_->computed_keys.count(key))
        return Error(ErrorCode::InvalidConfiguration, "computed series key must be unique and non-empty", "series");
    c_->computed_keys.insert(key);
    auto n = std::make_unique<detail::TypedNode<T>>();
    n->computed = true;
    const auto id = c_->graph.add(std::move(n));
    if (id == 0) return Error(ErrorCode::InvalidConfiguration, "graph is frozen", "series");
    return ComputedSeries<T>(&c_->graph, id);
}

}  // namespace trading

// Declares the compile-time study descriptor (NTF spec §8.1). No static registrar is involved.
#define TRADING_REGISTER_STUDY(Class, Id, Version)                                    \
    namespace trading {                                                               \
    template <>                                                                       \
    struct StudyDescriptorOf<Class> {                                                 \
        static constexpr std::string_view id = Id;                                    \
        static constexpr std::uint32_t version = Version;                             \
    };                                                                                \
    }
