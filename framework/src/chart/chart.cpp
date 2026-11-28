// SPDX-License-Identifier: Apache-2.0
#include <cmath>

#include "trading/chart/chart.hpp"

namespace trading::chart {

namespace {
const char* kPlotStyles[] = {"line", "step_line", "step_line_diamond", "histogram", "columns",
                             "area", "circles", "crosses", "shapes", "characters"};
const char* kShapes[] = {"xcross", "cross", "circle", "triangle_up", "triangle_down", "flag",
                         "arrow_up", "arrow_down", "label_up", "label_down", "square", "diamond"};
const char* kLocations[] = {"above_bar", "below_bar", "top", "bottom", "absolute"};
const char* kLineStyles[] = {"solid", "dashed", "dotted"};

template <std::size_t N>
int index_of(const char* (&arr)[N], std::string_view s) {
    for (std::size_t i = 0; i < N; ++i)
        if (s == arr[i]) return static_cast<int>(i);
    return -1;
}
}  // namespace

std::string_view to_string(PlotStyle v) noexcept { return kPlotStyles[static_cast<int>(v)]; }
std::string_view to_string(Shape v) noexcept { return kShapes[static_cast<int>(v)]; }
std::string_view to_string(Location v) noexcept { return kLocations[static_cast<int>(v)]; }
std::string_view to_string(LineStyle v) noexcept { return kLineStyles[static_cast<int>(v)]; }
PlotStyle plot_style_from(std::string_view s) noexcept {
    const int i = index_of(kPlotStyles, s);
    return i < 0 ? PlotStyle::Line : static_cast<PlotStyle>(i);
}
Shape shape_from(std::string_view s) noexcept {
    const int i = index_of(kShapes, s);
    return i < 0 ? Shape::Circle : static_cast<Shape>(i);
}
Location location_from(std::string_view s) noexcept {
    const int i = index_of(kLocations, s);
    return i < 0 ? Location::Absolute : static_cast<Location>(i);
}
LineStyle line_style_from(std::string_view s) noexcept {
    const int i = index_of(kLineStyles, s);
    return i < 0 ? LineStyle::Solid : static_cast<LineStyle>(i);
}
std::string color_to_json(Color c) { return c.to_hex(); }
Color color_from_json(const Json& j, Color fallback) {
    if (!j.is_string()) return fallback;
    auto c = Color::from_hex(j.get<std::string>());
    return c ? c.value() : fallback;
}

Result<void> PriceHistogramSpec::validate() const {
    if (time_end <= time_start) return Error(ErrorCode::InvalidArgument, "price histogram needs time_end > time_start", "chart");
    if (!(width_fraction > 0.0 && width_fraction <= 1.0))
        return Error(ErrorCode::InvalidArgument, "price histogram width_fraction must be in (0, 1]", "chart");
    double prev_high = -INFINITY;
    for (const auto& r : rows) {
        if (!std::isfinite(r.price_low) || !std::isfinite(r.price_high) || !std::isfinite(r.value_a) ||
            !std::isfinite(r.value_b) || r.price_low >= r.price_high || r.value_a < 0 || r.value_b < 0)
            return Error(ErrorCode::InvalidArgument, "invalid price histogram row", "chart");
        if (r.price_low < prev_high - 1e-12)
            return Error(ErrorCode::InvalidArgument, "price histogram rows must be ascending and non-overlapping", "chart");
        prev_high = r.price_high;
    }
    if (value_area_low.has_value() != value_area_high.has_value())
        return Error(ErrorCode::InvalidArgument, "value area needs both bounds", "chart");
    return {};
}

Result<StudyDescriptor> StudyDescriptor::from_json(const Json& j) {
    if (!j.is_object()) return Error(ErrorCode::InvalidConfiguration, "descriptor must be an object", "chart");
    try {
        StudyDescriptor d;
        d.id = j.value("id", "");
        d.version = j.value("version", 1u);
        d.name = j.value("name", d.id);
        d.kind = j.value("kind", "indicator");
        d.profile = j.value("profile", "");
        d.overlay = j.value("overlay", true);
        d.has_bgcolor = j.value("bgcolor", false);
        for (const auto& p : j.value("panes", Json::array())) {
            PaneDecl pd;
            pd.id = PaneId{p.value("id", 0ull)};
            pd.name = p.value("name", "");
            if (p.contains("min") && p["min"].is_number()) pd.fixed_min = Value<double>::of(p["min"].get<double>());
            if (p.contains("max") && p["max"].is_number()) pd.fixed_max = Value<double>::of(p["max"].get<double>());
            pd.precision = p.value("precision", -1);
            d.panes.push_back(pd);
        }
        for (const auto& p : j.value("plots", Json::array())) {
            PlotDecl pd;
            pd.id = PlotId(p.value("id", 0ull));
            pd.title = p.value("title", "");
            pd.style = plot_style_from(p.value("style", "line"));
            pd.color = color_from_json(p.value("color", Json()), colors::blue);
            pd.line_width = p.value("line_width", 1.5);
            pd.pane = PaneId{p.value("pane", 0ull)};
            pd.shape = shape_from(p.value("shape", "circle"));
            pd.location = location_from(p.value("location", "absolute"));
            pd.character = p.value("character", "");
            pd.text = p.value("text", "");
            pd.visible = p.value("visible", true);
            pd.histbase = p.value("histbase", 0.0);
            pd.dynamic_color = p.value("dynamic_color", false);
            pd.offset = p.value("offset", 0);
            d.plots.push_back(pd);
        }
        for (const auto& p : j.value("levels", Json::array())) {
            PlotDecl pd;
            pd.is_level = true;
            pd.id = PlotId(p.value("id", 0ull));
            pd.title = p.value("title", "");
            pd.level = p.value("level", 0.0);
            pd.color = color_from_json(p.value("color", Json()), colors::gray);
            pd.line_style = line_style_from(p.value("line_style", "dashed"));
            pd.line_width = p.value("line_width", 1.0);
            pd.pane = PaneId{p.value("pane", 0ull)};
            d.plots.push_back(pd);
        }
        for (const auto& f : j.value("fills", Json::array())) {
            FillDecl fd;
            fd.id = f.value("id", 0ull);
            fd.a = PlotId(f.value("a", 0ull));
            if (f.contains("level")) {
                fd.use_level = true;
                fd.level = f["level"].get<double>();
            } else {
                fd.b = PlotId(f.value("b", 0ull));
            }
            fd.color = color_from_json(f.value("color", Json()), colors::blue.with_transparency(90));
            fd.title = f.value("title", "");
            d.fills.push_back(fd);
        }
        for (const auto& i : j.value("inputs", Json::array())) {
            InputSchema s;
            s.key = i.value("key", "");
            s.label = i.value("label", s.key);
            s.type = i.value("type", "string");
            s.group = i.value("group", "");
            s.tooltip = i.value("tooltip", "");
            s.default_value = i.value("default", Json());
            if (i.contains("min")) s.min = Value<double>::of(i["min"].get<double>());
            if (i.contains("max")) s.max = Value<double>::of(i["max"].get<double>());
            if (i.contains("step")) s.step = Value<double>::of(i["step"].get<double>());
            for (const auto& o : i.value("options", Json::array()))
                s.options.emplace_back(o.value("key", ""), o.value("label", o.value("key", "")));
            d.inputs.push_back(s);
        }
        for (const auto& a : j.value("alert_conditions", Json::array())) {
            AlertConditionDecl ad;
            ad.id = a.value("id", 0ull);
            ad.key = a.value("key", "");
            ad.message = a.value("message", "");
            ad.frequency = a.value("frequency", "once_per_bar_close") == "once_per_bar" ? 1u : 0u;
            d.alert_conditions.push_back(ad);
        }
        if (j.contains("host_hints")) {
            const auto& h = j["host_hints"];
            d.hints.default_name = h.value("default_name", "");
            d.hints.icon = h.value("icon", "");
            d.hints.category = h.value("category", "other");
            d.hints.requires_time_axis = h.value("requires_time_axis", false);
            d.hints.requires_intraday = h.value("requires_intraday", false);
        }
        if (d.name.empty()) d.name = d.hints.default_name.empty() ? d.id : d.hints.default_name;
        return d;
    } catch (const std::exception& e) {
        return Error(ErrorCode::InvalidConfiguration, std::string("malformed descriptor: ") + e.what(), "chart");
    }
}

const PlotDecl* StudyDescriptor::plot(PlotId id) const {
    for (const auto& p : plots)
        if (p.id == id) return &p;
    return nullptr;
}

const PaneDecl* StudyDescriptor::pane(PaneId id) const {
    for (const auto& p : panes)
        if (p.id == id) return &p;
    return nullptr;
}

void OutputModel::clear() {
    plots.clear();
    drawings.clear();
    histograms.clear();
    tables.clear();
    backgrounds.clear();
    alerts.clear();
    diagnostics.clear();
    last_bar_index = -1;
    provisional = false;
    ++revision;
}

void OutputModel::apply(const OutputEvent& e) {
    ++revision;
    if (e.output_sequence > last_sequence) last_sequence = e.output_sequence;
    switch (e.type) {
        case OutputType::PlotUpdate: {
            const auto& u = std::get<PlotUpdate>(e.payload);
            auto& p = plots[u.plot.value()];
            p.id = u.plot;
            const std::int64_t end = u.first_bar_index + static_cast<std::int64_t>(u.values.size());
            if (end > static_cast<std::int64_t>(p.values.size())) p.values.resize(static_cast<std::size_t>(end), NAN);
            for (std::size_t k = 0; k < u.values.size(); ++k)
                p.values[static_cast<std::size_t>(u.first_bar_index) + k] = u.values[k];
            if (!u.colors.empty()) {
                p.any_color = true;
                if (end > static_cast<std::int64_t>(p.colors.size())) {
                    p.colors.resize(static_cast<std::size_t>(end), 0);
                    p.color_present.resize(static_cast<std::size_t>(end), 0);
                }
                for (std::size_t k = 0; k < u.colors.size(); ++k) {
                    p.colors[static_cast<std::size_t>(u.first_bar_index) + k] = u.colors[k];
                    p.color_present[static_cast<std::size_t>(u.first_bar_index) + k] =
                        k < u.color_present.size() ? u.color_present[k] : 1;
                }
            }
            if (end - 1 > last_bar_index) last_bar_index = end - 1;
            provisional = (e.flags & kOutputProvisional) != 0;
            break;
        }
        case OutputType::Drawing: {
            const auto& d = std::get<DrawingEvent>(e.payload);
            if (d.op == ObjectOp::Delete) {
                // Deletes are by id across object kinds (the runtime does not track deleted kinds).
                drawings.erase(d.object.id.value());
                histograms.erase(d.object.id.value());
                tables.erase(d.object.id.value());
            } else {
                drawings[d.object.id.value()] = d.object;
            }
            break;
        }
        case OutputType::PriceHistogram: {
            const auto& h = std::get<HistogramEvent>(e.payload);
            if (h.op == ObjectOp::Delete) histograms.erase(h.histogram.id.value());
            else histograms[h.histogram.id.value()] = h.histogram;
            break;
        }
        case OutputType::Table: {
            const auto& t = std::get<TableEvent>(e.payload);
            if (t.op == ObjectOp::Delete) tables.erase(t.table.id.value());
            else tables[t.table.id.value()] = t.table;
            break;
        }
        case OutputType::Alert:
            alerts.push_back(std::get<AlertEvent>(e.payload));
            if (alerts.size() > 20000) alerts.erase(alerts.begin(), alerts.begin() + 5000);
            break;
        case OutputType::Diagnostic:
            diagnostics.push_back(std::get<DiagnosticEvent>(e.payload));
            if (diagnostics.size() > 2000) diagnostics.erase(diagnostics.begin(), diagnostics.begin() + 500);
            break;
        case OutputType::RunStatus:
            status = std::get<RunStatusEvent>(e.payload);
            break;
        case OutputType::BarStyle: {
            const auto& b = std::get<BarStyleEvent>(e.payload);
            if (b.flags & (1u << 3)) backgrounds[b.bar_index] = b.background_rgba;
            else backgrounds.erase(b.bar_index);
            break;
        }
    }
}

}  // namespace trading::chart
