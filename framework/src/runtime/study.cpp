// SPDX-License-Identifier: Apache-2.0
#include <cmath>

#include "trading/runtime/study.hpp"

namespace trading {
namespace detail {

namespace {
class SourceNode final : public TypedNode<double> {};
class TimeSourceNode final : public TypedNode<std::int64_t> {};
}  // namespace

void StudyCore::init_sources() {
    auto src = [this](const char* key) {
        auto n = std::make_unique<SourceNode>();
        n->source = true;
        return graph.add(std::move(n), std::string("src:") + key);
    };
    src_open = src("open");
    src_high = src("high");
    src_low = src("low");
    src_close = src("close");
    src_volume = src("volume");
    src_hl2 = src("hl2");
    src_hlc3 = src("hlc3");
    src_ohlc4 = src("ohlc4");
    src_hlcc4 = src("hlcc4");
    auto t1 = std::make_unique<TimeSourceNode>();
    t1->source = true;
    src_time = graph.add(std::move(t1), "src:time");
    auto t2 = std::make_unique<TimeSourceNode>();
    t2->source = true;
    src_time_close = graph.add(std::move(t2), "src:time_close");
}

Result<time::SessionCalendar> StudyCore::calendar(data::SessionSelection sel) const {
    time::SessionSpec spec = sel == data::SessionSelection::Extended && !symbol.session_extended.empty()
                                 ? symbol.session_extended
                                 : symbol.session_regular;
    if (spec.empty()) {
        // 24-hour instruments (forex, crypto): one daily segment in the symbol's zone (default UTC).
        spec.zone = symbol.timezone.empty() ? "UTC" : symbol.timezone;
        spec.segments = {{0, 1440}};
        spec.day_mask = 0x7F;
    }
    if (!tzdb) {
        if (spec.zone == "UTC") return time::SessionCalendar(time::TimeZone::utc(), spec);
        return Error(ErrorCode::InvalidConfiguration, "no time-zone database configured", "time");
    }
    TRADING_TRY_ASSIGN(zone, tzdb->get(spec.zone));
    return time::SessionCalendar(zone, spec);
}

// ---------------------------------------------------------------- ChartRegistry
void ChartRegistry::begin_execution(bool confirmed) {
    if (!confirmed) {
        if (!has_saved_) {
            saved_ = live;
            saved_next_id_ = next_id;
            has_saved_ = true;
        } else {
            for (const auto& [id, e] : live) dirty.insert(id);
            for (const auto& [id, e] : saved_) dirty.insert(id);
            live = saved_;
            next_id = saved_next_id_;
        }
    } else if (has_saved_) {
        for (const auto& [id, e] : live) dirty.insert(id);
        for (const auto& [id, e] : saved_) dirty.insert(id);
        live = saved_;
        next_id = saved_next_id_;
    }
}

void ChartRegistry::reset() {
    for (const auto& [id, e] : live) dirty.insert(id);
    live.clear();
    saved_.clear();
    has_saved_ = false;
    next_id = 1;
}

std::size_t ChartRegistry::count_kind(std::size_t index) const {
    std::size_t n = 0;
    for (const auto& [id, e] : live)
        if (e.object.index() == index) ++n;
    return n;
}

std::size_t ChartRegistry::histogram_rows() const {
    std::size_t n = 0;
    for (const auto& [id, e] : live)
        if (const auto* h = std::get_if<chart::PriceHistogram>(&e.object)) n += h->spec.rows.size();
    return n;
}

Result<ObjectId> ChartRegistry::create(RegistryEntry e) {
    const std::size_t kind = e.object.index();
    if (kind == 2 && count_kind(2) >= max_tables)
        return Error(ErrorCode::ResourceLimit, "table budget exceeded", "chart");
    if (kind != 2 && (live.size() - count_kind(2)) >= max_objects)
        return Error(ErrorCode::ResourceLimit, "drawing-object budget exceeded", "chart");
    if (const auto* h = std::get_if<chart::PriceHistogram>(&e.object))
        if (histogram_rows() + h->spec.rows.size() > max_histogram_rows)
            return Error(ErrorCode::ResourceLimit, "price-histogram row budget exceeded", "chart");
    const std::uint64_t id = next_id++;
    e.version = version_counter++;
    std::visit([id](auto& o) { o.id = ObjectId(id); }, e.object);
    live[id] = std::move(e);
    dirty.insert(id);
    return ObjectId(id);
}

Result<void> ChartRegistry::replace(ObjectId id, RegistryEntry e) {
    auto it = live.find(id.value());
    if (it == live.end()) return Error(ErrorCode::InvalidArgument, "unknown drawing object", "chart");
    if (it->second.object.index() != e.object.index())
        return Error(ErrorCode::InvalidArgument, "drawing object kind cannot change", "chart");
    if (const auto* h = std::get_if<chart::PriceHistogram>(&e.object)) {
        const auto* old = std::get_if<chart::PriceHistogram>(&it->second.object);
        if (histogram_rows() - old->spec.rows.size() + h->spec.rows.size() > max_histogram_rows)
            return Error(ErrorCode::ResourceLimit, "price-histogram row budget exceeded", "chart");
    }
    e.version = version_counter++;
    std::visit([id](auto& o) { o.id = id; }, e.object);
    it->second = std::move(e);
    dirty.insert(id.value());
    return {};
}

Result<void> ChartRegistry::remove(ObjectId id) {
    if (live.erase(id.value()) == 0) return Error(ErrorCode::InvalidArgument, "unknown drawing object", "chart");
    dirty.insert(id.value());
    return {};
}

}  // namespace detail

// ================================================================ define() facades
Result<Series<double>> MarketSources::source(std::string_view name) const {
    if (name == "open") return open();
    if (name == "high") return high();
    if (name == "low") return low();
    if (name == "close") return close();
    if (name == "volume") return volume();
    if (name == "hl2") return hl2();
    if (name == "hlc3") return hlc3();
    if (name == "ohlc4") return ohlc4();
    if (name == "hlcc4") return hlcc4();
    return Error(ErrorCode::InvalidArgument, "unknown source series '" + std::string(name) + "'", "market");
}

namespace {
std::vector<InputOption> source_options() {
    return {{"close", "Close"}, {"open", "Open"},   {"high", "High"},     {"low", "Low"},       {"hl2", "HL2"},
            {"hlc3", "HLC3"},   {"ohlc4", "OHLC4"}, {"hlcc4", "HLCC4"},   {"volume", "Volume"}};
}
Result<void> require_define(const detail::StudyCore* c) {
    if (!c->defining) return Error(ErrorCode::InvalidConfiguration, "declarations are only valid inside define()", "study");
    return {};
}
}  // namespace

Result<Input<bool>> InputsBuilder::boolean(std::string key, std::string label, bool def, std::string tooltip) {
    TRADING_TRY(require_define(c_));
    InputDef d;
    d.key = key;
    d.label = std::move(label);
    d.type = InputType::Bool;
    d.default_value = def;
    d.tooltip = std::move(tooltip);
    TRADING_TRY_ASSIGN(r, c_->inputs.declare(std::move(d)));
    return Input<bool>(r->value.get<bool>(), key);
}

Result<Input<int>> InputsBuilder::integer(std::string key, std::string label, int def, int min, int max, int step) {
    TRADING_TRY(require_define(c_));
    if (min > max) return Error(ErrorCode::InvalidArgument, "input min > max", "inputs");
    InputDef d;
    d.key = key;
    d.label = std::move(label);
    d.type = InputType::Int;
    d.default_value = def;
    d.min = Value<double>::of(min);
    d.max = Value<double>::of(max);
    d.step = Value<double>::of(step);
    TRADING_TRY_ASSIGN(r, c_->inputs.declare(std::move(d)));
    return Input<int>(static_cast<int>(r->value.get<std::int64_t>()), key);
}

Result<Input<double>> InputsBuilder::floating(std::string key, std::string label, double def, double min, double max,
                                              double step) {
    TRADING_TRY(require_define(c_));
    InputDef d;
    d.key = key;
    d.label = std::move(label);
    d.type = InputType::Float;
    d.default_value = def;
    d.min = Value<double>::of(min);
    d.max = Value<double>::of(max);
    d.step = Value<double>::of(step);
    TRADING_TRY_ASSIGN(r, c_->inputs.declare(std::move(d)));
    return Input<double>(r->value.get<double>(), key);
}

Result<Input<std::string>> InputsBuilder::string(std::string key, std::string label, std::string def) {
    TRADING_TRY(require_define(c_));
    InputDef d;
    d.key = key;
    d.label = std::move(label);
    d.type = InputType::String;
    d.default_value = def;
    TRADING_TRY_ASSIGN(r, c_->inputs.declare(std::move(d)));
    return Input<std::string>(r->value.get<std::string>(), key);
}

Result<Input<Series<double>>> InputsBuilder::source(std::string key, std::string label, std::string def) {
    TRADING_TRY(require_define(c_));
    InputDef d;
    d.key = key;
    d.label = std::move(label);
    d.type = InputType::Source;
    d.default_value = def;
    d.options = source_options();
    TRADING_TRY_ASSIGN(r, c_->inputs.declare(std::move(d)));
    TRADING_TRY_ASSIGN(s, MarketSources(*c_).source(r->value.get<std::string>()));
    return Input<Series<double>>(s, key);
}

Result<Input<std::string>> InputsBuilder::options(std::string key, std::string label, std::string def,
                                                  std::vector<InputOption> opts) {
    TRADING_TRY(require_define(c_));
    InputDef d;
    d.key = key;
    d.label = std::move(label);
    d.type = InputType::Enum;
    d.default_value = def;
    d.options = std::move(opts);
    TRADING_TRY_ASSIGN(r, c_->inputs.declare(std::move(d)));
    return Input<std::string>(r->value.get<std::string>(), key);
}

Result<Input<Color>> InputsBuilder::color(std::string key, std::string label, Color def) {
    TRADING_TRY(require_define(c_));
    InputDef d;
    d.key = key;
    d.label = std::move(label);
    d.type = InputType::Color;
    d.default_value = def.to_hex();
    TRADING_TRY_ASSIGN(r, c_->inputs.declare(std::move(d)));
    TRADING_TRY_ASSIGN(col, Color::from_hex(r->value.get<std::string>()));
    return Input<Color>(col, key);
}

Result<Input<Timeframe>> InputsBuilder::timeframe(std::string key, std::string label, Timeframe def) {
    TRADING_TRY(require_define(c_));
    InputDef d;
    d.key = key;
    d.label = std::move(label);
    d.type = InputType::Timeframe;
    d.default_value = def.to_string();
    TRADING_TRY_ASSIGN(r, c_->inputs.declare(std::move(d)));
    TRADING_TRY_ASSIGN(tf, Timeframe::parse(r->value.get<std::string>()));
    return Input<Timeframe>(tf, key);
}

Result<Input<time::SessionSpec>> InputsBuilder::session(std::string key, std::string label, time::SessionSpec def) {
    TRADING_TRY(require_define(c_));
    InputDef d;
    d.key = key;
    d.label = std::move(label);
    d.type = InputType::Session;
    d.default_value = def.to_json();
    TRADING_TRY_ASSIGN(r, c_->inputs.declare(std::move(d)));
    TRADING_TRY_ASSIGN(s, time::SessionSpec::from_json(r->value));
    return Input<time::SessionSpec>(s, key);
}

Result<Input<Timestamp>> InputsBuilder::datetime(std::string key, std::string label, Timestamp def) {
    TRADING_TRY(require_define(c_));
    InputDef d;
    d.key = key;
    d.label = std::move(label);
    d.type = InputType::DateTime;
    d.default_value = def;
    TRADING_TRY_ASSIGN(r, c_->inputs.declare(std::move(d)));
    return Input<Timestamp>(r->value.get<std::int64_t>(), key);
}

Result<Series<double>> TaFacade::atr(std::int64_t n) const {
    MarketSources m(*c_);
    return ta::atr(m.high(), m.low(), m.close(), n);
}
Result<Series<double>> TaFacade::vwma(const Series<double>& s, std::int64_t n) const {
    return ta::vwma(s, MarketSources(*c_).volume(), n);
}
Result<Series<double>> TaFacade::ma(std::string_view type, const Series<double>& s, std::int64_t n) const {
    if (type == "sma") return ta::sma(s, n);
    if (type == "ema") return ta::ema(s, n);
    if (type == "rma" || type == "smma") return ta::rma(s, n);
    if (type == "wma") return ta::wma(s, n);
    if (type == "vwma") return vwma(s, n);
    return Error(ErrorCode::InvalidArgument, "unknown moving-average type '" + std::string(type) + "'", "ta.ma");
}
Series<double> TaFacade::true_range() const {
    MarketSources m(*c_);
    return ta::true_range(m.high(), m.low(), m.close());
}
Result<Series<double>> TaFacade::session_vwap(const Series<double>& s, const ta::SessionAnchor& a) const {
    return ta::session_vwap(s, MarketSources(*c_).volume(), a);
}
Result<ta::VwapResult> TaFacade::session_vwap_bands(const Series<double>& s, const ta::SessionAnchor& a) const {
    return ta::session_vwap_bands(s, MarketSources(*c_).volume(), a);
}

Result<ta::SessionAnchor> TimeFacade::anchor(data::SessionSelection sel) const {
    TRADING_TRY_ASSIGN(cal, c_->calendar(sel));
    return ta::SessionAnchor{cal};
}

// ---------------------------------------------------------------- ChartBuilder
Result<void> ChartBuilder::check_defining() const { return require_define(c_); }

Result<void> ChartBuilder::set_overlay(bool overlay) {
    TRADING_TRY(check_defining());
    if (!c_->plots.empty()) return Error(ErrorCode::InvalidConfiguration, "set_overlay() must precede plot declarations", "chart");
    c_->overlay = overlay;
    return {};
}

PaneId ChartBuilder::own_pane() {
    if (c_->overlay) return PaneId{0};
    if (!c_->own_pane_created) {
        chart::PaneDecl p;
        p.id = PaneId{1};
        p.name = c_->hints.default_name;
        c_->panes.insert(c_->panes.begin(), p);
        c_->own_pane_created = true;
        // Renumber any panes declared earlier so ids stay 1, 2, ...
        for (std::size_t i = 0; i < c_->panes.size(); ++i) c_->panes[i].id = PaneId{i + 1};
    }
    return PaneId{1};
}

Result<PaneId> ChartBuilder::pane(std::string name) {
    TRADING_TRY(check_defining());
    if (!c_->overlay) own_pane();
    chart::PaneDecl p;
    p.id = PaneId{c_->panes.size() + 1};
    p.name = std::move(name);
    c_->panes.push_back(p);
    return p.id;
}

Result<void> ChartBuilder::pane_scale(PaneId pane, double min, double max) {
    TRADING_TRY(check_defining());
    if (!(std::isfinite(min) && std::isfinite(max) && min < max))
        return Error(ErrorCode::InvalidArgument, "pane scale needs finite min < max", "chart");
    if (pane.value == 0 && !c_->overlay) pane = own_pane();
    if (pane.value == 0 && !c_->overlay) own_pane();
    for (auto& p : c_->panes)
        if (p.id == pane) {
            p.fixed_min = Value<double>::of(min);
            p.fixed_max = Value<double>::of(max);
            return {};
        }
    return Error(ErrorCode::InvalidArgument, "unknown pane", "chart");
}

Result<PlotId> ChartBuilder::add_plot(detail::PlotBinding p) {
    TRADING_TRY(check_defining());
    if (c_->plots.size() >= 64) return Error(ErrorCode::ResourceLimit, "plot budget (64) exceeded", "chart");
    if (p.decl.pane.value == 0 && !c_->overlay) p.decl.pane = own_pane();
    if (p.decl.pane.value > c_->panes.size()) return Error(ErrorCode::InvalidArgument, "unknown pane", "chart");
    p.decl.id = PlotId(c_->next_plot_id++);
    c_->plots.push_back(std::move(p));
    return c_->plots.back().decl.id;
}

Result<PlotId> ChartBuilder::plot(std::string title, const Series<double>& series, PlotStyle style, Color color,
                                  chart::PlotOptions o) {
    if (!series || series.graph() != &c_->graph) return Error(ErrorCode::InvalidArgument, "plot: invalid series", "chart");
    detail::PlotBinding p;
    p.decl.title = std::move(title);
    p.decl.style = style;
    p.decl.color = color;
    p.decl.line_width = o.line_width;
    p.decl.pane = o.pane;
    p.decl.visible = o.visible;
    p.decl.histbase = o.histbase;
    p.decl.text = o.text;
    p.decl.offset = o.offset;
    p.value_series = series.raw_id();
    return add_plot(std::move(p));
}

Result<PlotId> ChartBuilder::plot(std::string title, const Series<double>& series, PlotStyle style,
                                  const Series<Color>& color, chart::PlotOptions o) {
    if (!color || color.graph() != &c_->graph) return Error(ErrorCode::InvalidArgument, "plot: invalid colour series", "chart");
    TRADING_TRY_ASSIGN(id, plot(std::move(title), series, style, colors::blue, o));
    c_->plots.back().color_series = color.raw_id();
    c_->plots.back().decl.dynamic_color = true;
    return id;
}

Result<PlotId> ChartBuilder::shape(std::string title, const Series<bool>& when, Shape shape, Location location,
                                   Color color, chart::PlotOptions o) {
    if (!when.raw_id() || when.graph() != &c_->graph) return Error(ErrorCode::InvalidArgument, "shape: invalid series", "chart");
    auto y = select(when, 1.0, std::nan(""));
    TRADING_TRY_ASSIGN(id, plot(std::move(title), y, PlotStyle::Shapes, color, o));
    c_->plots.back().decl.shape = shape;
    c_->plots.back().decl.location = location;
    return id;
}

Result<PlotId> ChartBuilder::shape_at(std::string title, const Series<bool>& when, const Series<double>& y, Shape shape,
                                      Color color, chart::PlotOptions o) {
    if (!when.raw_id() || !y) return Error(ErrorCode::InvalidArgument, "shape_at: invalid series", "chart");
    auto v = select(when, y, std::nan(""));
    TRADING_TRY_ASSIGN(id, plot(std::move(title), v, PlotStyle::Shapes, color, o));
    c_->plots.back().decl.shape = shape;
    c_->plots.back().decl.location = Location::Absolute;
    return id;
}

Result<PlotId> ChartBuilder::character(std::string title, const Series<bool>& when, std::string ch, Location location,
                                       Color color, chart::PlotOptions o) {
    if (!when.raw_id() || when.graph() != &c_->graph) return Error(ErrorCode::InvalidArgument, "character: invalid series", "chart");
    auto y = select(when, 1.0, std::nan(""));
    TRADING_TRY_ASSIGN(id, plot(std::move(title), y, PlotStyle::Characters, color, o));
    c_->plots.back().decl.character = std::move(ch);
    c_->plots.back().decl.location = location;
    return id;
}

Result<PlotId> ChartBuilder::hline(std::string title, double level, Color color, chart::LineStyle style, double width,
                                   PaneId pane) {
    TRADING_TRY(check_defining());
    if (!std::isfinite(level)) return Error(ErrorCode::InvalidArgument, "hline level must be finite", "chart");
    detail::PlotBinding p;
    p.decl.title = std::move(title);
    p.decl.is_level = true;
    p.decl.level = level;
    p.decl.color = color;
    p.decl.line_style = style;
    p.decl.line_width = width;
    p.decl.pane = pane;
    return add_plot(std::move(p));
}

Result<void> ChartBuilder::fill(PlotId a, PlotId b, Color color, std::string title) {
    TRADING_TRY(check_defining());
    chart::FillDecl f;
    f.id = c_->next_fill_id++;
    f.a = a;
    f.b = b;
    f.color = color;
    f.title = std::move(title);
    c_->fills.push_back(f);
    return {};
}

Result<void> ChartBuilder::fill(PlotId a, double level, Color color, std::string title) {
    TRADING_TRY(check_defining());
    chart::FillDecl f;
    f.id = c_->next_fill_id++;
    f.a = a;
    f.use_level = true;
    f.level = level;
    f.color = color;
    f.title = std::move(title);
    c_->fills.push_back(f);
    return {};
}

Result<void> ChartBuilder::bgcolor(const Series<Color>& color, PaneId pane) {
    TRADING_TRY(check_defining());
    if (!color || color.graph() != &c_->graph) return Error(ErrorCode::InvalidArgument, "bgcolor: invalid series", "chart");
    c_->backgrounds.push_back({color.raw_id(), pane});
    return {};
}

Result<AlertId> AlertsBuilder::condition(std::string key, const Series<bool>& when, std::string message,
                                         AlertOptions options) {
    TRADING_TRY(require_define(c_));
    if (!when.raw_id() || when.graph() != &c_->graph) return Error(ErrorCode::InvalidArgument, "alert condition: invalid series", "alerts");
    if (key.empty()) return Error(ErrorCode::InvalidArgument, "alert key must not be empty", "alerts");
    for (char ch : key)
        if (!(std::isalnum(static_cast<unsigned char>(ch)) || ch == '_' || ch == '.' || ch == '-'))
            return Error(ErrorCode::InvalidArgument, "alert key has invalid characters", "alerts");
    for (const auto& a : c_->alert_conditions)
        if (a.decl.key == key) return Error(ErrorCode::InvalidConfiguration, "duplicate alert key", "alerts");
    // Validate placeholders.
    for (std::size_t p = message.find("{{"); p != std::string::npos; p = message.find("{{", p + 2)) {
        if (message.compare(p, 4, "{{{{") == 0) {
            p += 2;
            continue;
        }
        const auto e = message.find("}}", p);
        if (e == std::string::npos) return Error(ErrorCode::InvalidConfiguration, "unterminated placeholder", "alerts");
        const std::string name = message.substr(p + 2, e - p - 2);
        static const char* known[] = {"ticker", "exchange", "interval", "time", "open", "high", "low", "close", "volume"};
        bool ok = name.rfind("plot:", 0) == 0;
        for (const char* k : known) ok = ok || name == k;
        if (!ok) return Error(ErrorCode::InvalidConfiguration, "unknown placeholder {{" + name + "}}", "alerts");
    }
    detail::AlertBinding b;
    b.decl.id = c_->next_alert_id++;
    b.decl.key = std::move(key);
    b.decl.message = std::move(message);
    b.decl.frequency = options.frequency == AlertFrequency::OncePerBar ? 1u : 0u;
    b.series = when.raw_id();
    b.options = options;
    c_->alert_conditions.push_back(std::move(b));
    return AlertId(c_->alert_conditions.back().decl.id);
}

Result<void> StudyBuilder::set_kind(StudyKind kind) {
    TRADING_TRY(require_define(c_));
    if (c_->kind_set || c_->any_declaration || !c_->plots.empty() || !c_->inputs.defs().empty())
        return Error(ErrorCode::InvalidConfiguration, "set_kind() must be the first declaration, at most once", "study");
    if (kind == StudyKind::Strategy && c_->indicator_profile)
        return Error(ErrorCode::UnsupportedFeature, "strategies are not available in the Indicator Profile", "study");
    if (kind == StudyKind::Strategy)
        return Error(ErrorCode::UnsupportedFeature, "the strategy module is not part of this build", "study");
    c_->kind = kind;
    c_->kind_set = true;
    return {};
}

Result<void> StudyBuilder::set_calculation_policy(CalculationPolicy policy) {
    TRADING_TRY(require_define(c_));
    if (policy.on_order_fill) return Error(ErrorCode::InvalidConfiguration, "on_order_fill is invalid for indicators", "study");
    return {};
}

Result<void> StudyBuilder::layer_hints(chart::LayerHints hints) {
    TRADING_TRY(require_define(c_));
    c_->hints = std::move(hints);
    for (auto& p : c_->panes)
        if (p.id.value == 1 && p.name.empty()) p.name = c_->hints.default_name;
    return {};
}

// ================================================================ on_bar() facades
namespace {
std::uint32_t line_style_abi(chart::LineStyle s) { return static_cast<std::uint32_t>(s) + 1; }
std::uint32_t ext_abi(chart::Extend e) { return static_cast<std::uint32_t>(e); }
Result<void> check_point(const chart::ChartPoint& p) {
    if (!std::isfinite(p.price)) return Error(ErrorCode::InvalidArgument, "chart point price must be finite", "chart");
    return {};
}

chart::DrawingObject line_object(const chart::LineSpec& s) {
    chart::DrawingObject o;
    o.type = chart::ObjectType::Line;
    o.pane = s.pane;
    o.style = line_style_abi(s.style);
    o.extension = ext_abi(s.extend);
    o.points = {s.a, s.b};
    o.color = s.color;
    o.line_width = s.width;
    return o;
}
chart::DrawingObject label_object(const chart::LabelSpec& s) {
    chart::DrawingObject o;
    o.type = chart::ObjectType::Label;
    o.pane = s.pane;
    o.style = static_cast<std::uint32_t>(s.style) + 1;
    o.points = {s.at};
    o.text = s.text;
    o.tooltip = s.tooltip;
    o.fill = s.color;
    o.color = s.color;
    o.text_color = s.text_color;
    o.font_size = s.font_size;
    o.halign = static_cast<std::uint32_t>(s.halign) + 1;
    o.valign = static_cast<std::uint32_t>(s.valign) + 1;
    return o;
}
chart::DrawingObject box_object(const chart::BoxSpec& s) {
    chart::DrawingObject o;
    o.type = chart::ObjectType::Box;
    o.pane = s.pane;
    o.style = 1;
    o.points = {s.top_left, s.bottom_right};
    o.color = s.border;
    o.fill = s.fill;
    o.line_width = s.width;
    o.text = s.text;
    o.text_color = s.text_color;
    return o;
}
}  // namespace

Result<ObjectId> ChartContext::line(const chart::LineSpec& s) {
    TRADING_TRY(check_point(s.a));
    TRADING_TRY(check_point(s.b));
    return c_->registry.create({line_object(s), 0});
}
Result<void> ChartContext::update_line(ObjectId id, const chart::LineSpec& s) {
    TRADING_TRY(check_point(s.a));
    TRADING_TRY(check_point(s.b));
    return c_->registry.replace(id, {line_object(s), 0});
}
Result<ObjectId> ChartContext::label(const chart::LabelSpec& s) {
    TRADING_TRY(check_point(s.at));
    return c_->registry.create({label_object(s), 0});
}
Result<void> ChartContext::update_label(ObjectId id, const chart::LabelSpec& s) {
    TRADING_TRY(check_point(s.at));
    return c_->registry.replace(id, {label_object(s), 0});
}
Result<ObjectId> ChartContext::box(const chart::BoxSpec& s) {
    TRADING_TRY(check_point(s.top_left));
    TRADING_TRY(check_point(s.bottom_right));
    return c_->registry.create({box_object(s), 0});
}
Result<void> ChartContext::update_box(ObjectId id, const chart::BoxSpec& s) {
    return c_->registry.replace(id, {box_object(s), 0});
}
Result<ObjectId> ChartContext::price_histogram(const chart::PriceHistogramSpec& s) {
    TRADING_TRY(s.validate());
    chart::PriceHistogram h;
    h.spec = s;
    return c_->registry.create({h, 0});
}
Result<void> ChartContext::update_price_histogram(ObjectId id, const chart::PriceHistogramSpec& s) {
    TRADING_TRY(s.validate());
    chart::PriceHistogram h;
    h.spec = s;
    return c_->registry.replace(id, {h, 0});
}
Result<ObjectId> ChartContext::table(const chart::TableSpec& s) {
    if (s.rows == 0 || s.columns == 0 || s.rows > 100 || s.columns > 100)
        return Error(ErrorCode::InvalidArgument, "table dimensions must be 1..100", "chart");
    chart::Table t;
    t.spec = s;
    return c_->registry.create({t, 0});
}
Result<void> ChartContext::update_table(ObjectId id, const chart::TableSpec& s) {
    chart::Table t;
    t.spec = s;
    return c_->registry.replace(id, {t, 0});
}
Result<void> ChartContext::remove(ObjectId id) { return c_->registry.remove(id); }
bool ChartContext::exists(ObjectId id) const { return c_->registry.live.count(id.value()) != 0; }

#if !defined(NTF_PROFILE_INDICATOR)
Result<void> AlertContext::emit(std::string key, std::string message, AlertOptions options) {
    chart::AlertEvent a;
    a.key = std::move(key);
    a.message = std::move(message);
    a.timestamp = c_->bar.time_open;
    a.bar_index = c_->graph.current;
    a.severity = options.severity == AlertSeverity::Critical ? 5u : options.severity == AlertSeverity::Warning ? 3u : 2u;
    a.intrabar = !c_->bar_state.is_confirmed;
    c_->pending_imperative_alerts.push_back(std::move(a));
    return {};
}
#endif

void DiagnosticsContext::log(LogLevel level, std::string message) {
    chart::DiagnosticEvent d;
    d.severity = static_cast<std::uint32_t>(level);
    d.timestamp = c_->bar.time_open;
    d.bar_index = c_->graph.current;
    d.component = "study";
    d.message = std::move(message);
    c_->pending_diagnostics.push_back(std::move(d));
}

const time::TimeZone* TimeContext::exchange_zone() const {
    if (!c_->tzdb) return time::TimeZone::utc().get();
    auto z = c_->tzdb->get(c_->symbol.timezone);
    return z ? z.value().get() : time::TimeZone::utc().get();
}

void BarContext::push_invalid_series() const {
    chart::DiagnosticEvent d;
    d.severity = 3;
    d.code = static_cast<std::int32_t>(ErrorCode::InvalidArgument);
    d.bar_index = c_->graph.current;
    d.component = "series";
    d.message = "ctx.value() called with a series from another study or a null handle";
    c_->pending_diagnostics.push_back(std::move(d));
}

}  // namespace trading
