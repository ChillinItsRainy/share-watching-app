// SPDX-License-Identifier: Apache-2.0
// NTF chart: renderer-neutral plot declarations, drawing objects, output events and the
// host-side output model (NTF spec §9.8). The core never draws pixels.
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "trading/core/color.hpp"
#include "trading/core/ids.hpp"
#include "trading/core/json.hpp"
#include "trading/core/result.hpp"
#include "trading/core/value.hpp"

namespace trading::chart {

enum class PlotStyle : std::uint8_t {
    Line, StepLine, StepLineDiamond, Histogram, Columns, Area, Circles, Crosses, Shapes, Characters
};
enum class Shape : std::uint8_t {
    XCross, Cross, Circle, UpTriangle, DownTriangle, Flag, ArrowUp, ArrowDown, LabelUp, LabelDown, Square, Diamond
};
enum class Location : std::uint8_t { AboveBar, BelowBar, Top, Bottom, Absolute };
enum class LineStyle : std::uint8_t { Solid, Dashed, Dotted };
enum class LabelStyle : std::uint8_t { None, Up, Down, Left, Right, Center };
enum class HAlign : std::uint8_t { Left, Center, Right };
enum class VAlign : std::uint8_t { Top, Center, Bottom };
enum class Extend : std::uint8_t { None, Left, Right, Both };
enum class TableAnchor : std::uint8_t {
    TopLeft = 1, TopCenter, TopRight, MiddleLeft, MiddleCenter, MiddleRight, BottomLeft, BottomCenter, BottomRight
};
enum class ObjectType : std::uint8_t { Line = 1, Polyline = 2, Box = 3, Label = 4, Arrow = 5, Marker = 6, LineFill = 7 };

// ---------------------------------------------------------------- declarations (define())
struct PlotOptions {
    double line_width{1.5};
    PaneId pane{};
    bool visible{true};
    double histbase{0.0};
    std::string text;  // shapes/characters
    // Draws the plot shifted by this many bars (positive = to the right, into the future), as
    // A plot offset, as in other commercial scripting interfaces. Values stay indexed by their own bar; only the display moves.
    int offset{0};
};

struct PaneDecl {
    PaneId id;
    std::string name;
    Value<double> fixed_min, fixed_max;
    int precision{-1};
};

struct PlotDecl {
    PlotId id;
    std::string title;
    PlotStyle style{PlotStyle::Line};
    Color color{colors::blue};
    double line_width{1.5};
    PaneId pane;
    Shape shape{Shape::Circle};
    Location location{Location::Absolute};
    std::string character;
    std::string text;
    bool visible{true};
    double histbase{0.0};
    bool dynamic_color{false};
    bool is_level{false};  // hline
    double level{0.0};
    LineStyle line_style{LineStyle::Solid};
    int offset{0};  // display shift in bars (PlotOptions::offset)
};

struct FillDecl {
    std::uint64_t id{0};
    PlotId a;
    PlotId b;           // invalid when use_level
    bool use_level{false};
    double level{0.0};
    Color color;
    std::string title;
};

struct LayerHints {
    std::string default_name;
    std::string icon;
    std::string category{"other"};  // moving_average, volume, volatility, momentum, levels, other
    bool requires_time_axis{false};
    bool requires_intraday{false};
};

// ---------------------------------------------------------------- drawing objects (on_bar())
struct ChartPoint {
    enum class Kind : std::uint8_t { BarIndex = 1, Time = 2 };
    Kind kind{Kind::Time};
    std::int64_t bar{0};
    Timestamp time{0};
    double price{0.0};
    static ChartPoint at_time(Timestamp t, double p) { return ChartPoint{Kind::Time, 0, t, p}; }
    static ChartPoint at_bar(std::int64_t b, double p) { return ChartPoint{Kind::BarIndex, b, 0, p}; }
    friend bool operator==(const ChartPoint&, const ChartPoint&) = default;
};

struct LineSpec {
    ChartPoint a, b;
    Color color{colors::blue};
    LineStyle style{LineStyle::Solid};
    double width{1.0};
    Extend extend{Extend::None};
    PaneId pane{};
};

struct LabelSpec {
    ChartPoint at;
    std::string text;
    LabelStyle style{LabelStyle::None};
    Color color{Color::rgba(0, 0, 0, 0)};  // background
    Color text_color{colors::gray};
    double font_size{0.0};
    HAlign halign{HAlign::Center};
    VAlign valign{VAlign::Center};
    std::string tooltip;
    PaneId pane{};
};

struct BoxSpec {
    ChartPoint top_left, bottom_right;
    Color border{colors::blue};
    Color fill{colors::blue.with_transparency(85)};
    double width{1.0};
    std::string text;
    Color text_color{colors::gray};
    PaneId pane{};
};

struct PriceHistogramRow {
    double price_low{0}, price_high{0}, value_a{0}, value_b{0};
    friend bool operator==(const PriceHistogramRow&, const PriceHistogramRow&) = default;
};

struct PriceHistogramSpec {
    Timestamp time_start{0}, time_end{0};
    std::vector<PriceHistogramRow> rows;
    bool grow_from_start{true};
    double width_fraction{0.7};
    Color color_a{colors::teal.with_transparency(40)};
    Color color_b{colors::red.with_transparency(40)};
    Value<double> poc_price;
    Value<double> value_area_low, value_area_high;
    Color poc_color{colors::yellow};
    Color value_area_color{colors::blue.with_transparency(85)};
    PaneId pane{};
    Result<void> validate() const;
};

struct TableCell {
    std::uint32_t row{0}, column{0};
    std::string text, tooltip;
    Color text_color{colors::white}, background{Color::rgba(0, 0, 0, 0)};
    HAlign align{HAlign::Center};
    double text_size{0.0};
};

struct TableSpec {
    TableAnchor anchor{TableAnchor::TopRight};
    std::uint32_t rows{1}, columns{1};
    std::vector<TableCell> cells;
    Color background{Color::rgba(0, 0, 0, 0)};
    Color frame{colors::gray};
    double frame_width{1.0};
    PaneId pane{};
};

// Host-visible object state (used by the output model and the ABI adapter).
struct DrawingObject {
    ObjectId id;
    ObjectType type{ObjectType::Line};
    PaneId pane;
    std::int32_t z{0};
    std::uint32_t style{1};        // NTF_LINE_* / NTF_LABEL_* / NTF_SHAPE_* (1-based)
    std::uint32_t extension{0};    // 0 none, 1 left, 2 right, 3 both
    std::vector<ChartPoint> points;
    std::string text, tooltip;
    Color color, fill, text_color;
    double line_width{1.0};
    double font_size{0.0};
    std::uint32_t halign{2}, valign{2};  // NTF_ALIGN_* / NTF_VALIGN_*
};

struct PriceHistogram {
    ObjectId id;
    PriceHistogramSpec spec;
};

struct Table {
    ObjectId id;
    TableSpec spec;
};

// ---------------------------------------------------------------- output events
inline constexpr std::uint32_t kOutputFrameReplace = 1u << 0;
inline constexpr std::uint32_t kOutputProvisional = 1u << 1;
inline constexpr std::uint32_t kOutputCommitted = 1u << 2;
inline constexpr std::uint32_t kOutputIntrabarAlert = 1u << 3;

enum class OutputType : std::uint8_t {
    PlotUpdate = 1, Drawing = 2, Alert = 3, Diagnostic = 5, RunStatus = 6, Table = 8, BarStyle = 9,
    PriceHistogram = 11
};
enum class ObjectOp : std::uint8_t { Create = 1, Replace = 2, Delete = 3 };

struct PlotUpdate {
    PlotId plot;
    std::int64_t first_bar_index{0};
    std::vector<double> values;             // NaN = missing
    std::vector<std::uint32_t> colors;      // empty, or one per value (0 alpha 0 allowed)
    std::vector<std::uint8_t> color_present;
};

struct DrawingEvent {
    ObjectOp op{ObjectOp::Create};
    DrawingObject object;
};

struct HistogramEvent {
    ObjectOp op{ObjectOp::Create};
    PriceHistogram histogram;
};

struct TableEvent {
    ObjectOp op{ObjectOp::Create};
    Table table;
};

struct AlertEvent {
    std::uint64_t alert_id{0};
    std::string key;
    std::string message;
    Timestamp timestamp{0};
    std::int64_t bar_index{-1};
    std::uint32_t severity{2};  // NTF_SEVERITY_*
    bool intrabar{false};
};

struct DiagnosticEvent {
    std::uint32_t severity{2};
    std::int32_t code{0};
    Timestamp timestamp{0};
    std::int64_t bar_index{-1};
    std::string component;
    std::string message;
};

struct RunStatusEvent {
    std::uint32_t state{2};
    std::int32_t code{0};
    std::string message;
};

struct BarStyleEvent {
    std::int64_t bar_index{0};
    std::uint32_t flags{0};  // bit 3 = background
    std::uint32_t background_rgba{0};
};

struct OutputEvent {
    OutputType type{OutputType::PlotUpdate};
    std::uint32_t flags{0};
    std::uint64_t output_sequence{0};
    std::uint64_t frame_revision{0};
    std::int64_t bar_index{-1};
    std::variant<PlotUpdate, DrawingEvent, HistogramEvent, TableEvent, AlertEvent, DiagnosticEvent, RunStatusEvent,
                 BarStyleEvent>
        payload;
};

class OutputSink {
public:
    virtual ~OutputSink() = default;
    virtual Result<void> emit(const OutputEvent& event) = 0;
};

class VectorSink final : public OutputSink {
public:
    std::vector<OutputEvent> events;
    Result<void> emit(const OutputEvent& e) override {
        events.push_back(e);
        return {};
    }
};

// ---------------------------------------------------------------- parsed descriptor (host side)
struct InputSchema {
    std::string key, label, type, group, tooltip;
    Json default_value;
    Value<double> min, max, step;
    std::vector<std::pair<std::string, std::string>> options;  // key, label
};

struct AlertConditionDecl {
    std::uint64_t id{0};
    std::string key, message;
    std::uint32_t frequency{0};  // 0 once per bar close, 1 once per bar
};

struct StudyDescriptor {
    std::string id;
    std::uint32_t version{1};
    std::string name;
    std::string kind{"indicator"};
    std::string profile;
    bool overlay{true};
    std::vector<PaneDecl> panes;
    std::vector<PlotDecl> plots;  // includes hlines (is_level)
    std::vector<FillDecl> fills;
    std::vector<InputSchema> inputs;
    std::vector<AlertConditionDecl> alert_conditions;
    LayerHints hints;
    bool has_bgcolor{false};

    static Result<StudyDescriptor> from_json(const Json& j);
    const PlotDecl* plot(PlotId id) const;
    const PaneDecl* pane(PaneId id) const;
};

// ---------------------------------------------------------------- output model (host side)
struct PlotData {
    PlotId id;
    std::vector<double> values;  // indexed by bar index; NaN = missing
    std::vector<std::uint32_t> colors;
    std::vector<std::uint8_t> color_present;
    bool any_color{false};
};

class OutputModel {
public:
    void clear();
    void apply(const OutputEvent& e);

    std::map<std::uint64_t, PlotData> plots;
    std::map<std::uint64_t, DrawingObject> drawings;
    std::map<std::uint64_t, PriceHistogram> histograms;
    std::map<std::uint64_t, Table> tables;
    std::map<std::int64_t, std::uint32_t> backgrounds;
    std::vector<AlertEvent> alerts;
    std::vector<DiagnosticEvent> diagnostics;
    std::int64_t last_bar_index{-1};
    bool provisional{false};
    std::uint64_t last_sequence{0};
    std::uint64_t revision{0};  // bumps on every applied change (render-cache key)
    RunStatusEvent status;
};

// Enum <-> descriptor string conversions.
std::string_view to_string(PlotStyle v) noexcept;
std::string_view to_string(Shape v) noexcept;
std::string_view to_string(Location v) noexcept;
std::string_view to_string(LineStyle v) noexcept;
PlotStyle plot_style_from(std::string_view s) noexcept;
Shape shape_from(std::string_view s) noexcept;
Location location_from(std::string_view s) noexcept;
LineStyle line_style_from(std::string_view s) noexcept;
std::string color_to_json(Color c);
Color color_from_json(const Json& j, Color fallback);

}  // namespace trading::chart

namespace trading {
using chart::Location;
using chart::PlotStyle;
using chart::Shape;
}  // namespace trading
