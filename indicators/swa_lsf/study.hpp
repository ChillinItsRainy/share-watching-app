// SPDX-License-Identifier: Apache-2.0
// Built-in indicator: Linear Least Squares Fit (swa.lsf).
//
// One straight line: the least-squares fit of the chosen source over the last N bars, drawn from
// the first to the last of those bars. It is redrawn as each bar arrives (the whole line moves), so
// it is a chart line rather than a plot.
//   Source           the series fitted (close, open, high, low, hl2, hlc3, ohlc4, ...)
//   Number of bars   the window; bars without data (gaps) are left out of the fit
//   Style            colour, width and line style; optionally extend the line to the right
// The fit is y = a + b * x with x the bar's position in the window, so gaps keep their width.
#pragma once

#include <cmath>
#include <cstdint>
#include <optional>
#include <vector>

#include <trading/trading.hpp>

class LsfStudy final : public trading::IStudy {
public:
    struct Point {
        double x{0}, y{0};
    };
    struct Fit {
        double intercept{0}, slope{0};  // y = intercept + slope * x
    };
    // Ordinary least squares; nullopt with fewer than two points or no spread in x.
    static std::optional<Fit> fit(const std::vector<Point>& pts) {
        const double n = double(pts.size());
        if (pts.size() < 2) return std::nullopt;
        double sx = 0, sy = 0;
        for (const auto& p : pts) {
            sx += p.x;
            sy += p.y;
        }
        const double mx = sx / n, my = sy / n;
        double sxx = 0, sxy = 0;
        for (const auto& p : pts) {
            sxx += (p.x - mx) * (p.x - mx);
            sxy += (p.x - mx) * (p.y - my);
        }
        if (!(sxx > 0)) return std::nullopt;
        Fit f;
        f.slope = sxy / sxx;
        f.intercept = my - f.slope * mx;
        return f;
    }

    trading::Result<void> define(trading::StudyBuilder& b) override {
        using namespace trading;
        TRADING_TRY(b.layer_hints({"LSF", "moving_average", "moving_average", false, false}));
        TRADING_TRY_ASSIGN(source, b.inputs().source("source", "Source", "close"));
        TRADING_TRY_ASSIGN(length, b.inputs().integer("length", "Number of bars", 100, 2, 5000));
        TRADING_TRY_ASSIGN(color, b.inputs().group("Style").color("color", "Colour", Color::rgb(255, 152, 0)));
        TRADING_TRY_ASSIGN(width, b.inputs().floating("width", "Width", 2.0, 0.5, 8.0, 0.5));
        TRADING_TRY_ASSIGN(style, b.inputs().options("line_style", "Line style", "solid",
                                                      {{"solid", "Solid"}, {"dashed", "Dashed"}, {"dotted", "Dotted"}}));
        TRADING_TRY_ASSIGN(extend, b.inputs().boolean("extend", "Extend to the right", false));
        TRADING_TRY_ASSIGN(line, b.state().persistent<std::uint64_t>("line", 0));
        source_ = source;
        time_ = b.market().time();
        length_ = length;
        color_ = color;
        width_ = width;
        style_ = style.value() == "dashed" ? LineStyle::Dashed : style.value() == "dotted" ? LineStyle::Dotted : LineStyle::Solid;
        extend_ = extend;
        line_ = line;
        return {};
    }

    trading::Result<void> on_bar(trading::BarContext& ctx) override {
        using namespace trading;
        const auto& bs = ctx.bar_state();
        // Only the newest bar's line is shown: fit once history is loaded, then on every update.
        if (!(bs.is_last_confirmed_history || bs.is_realtime || bs.is_last_dataset_bar.is_true())) return {};
        std::vector<Point> pts;
        pts.reserve(std::size_t(length_));
        Timestamp first_time = 0, last_time = 0;
        double first_x = 0, last_x = 0;
        for (int k = 0; k < length_ && k <= ctx.bar_index(); ++k) {
            const auto v = ctx.value(source_, k);
            const auto t = ctx.value(time_, k);
            if (!v || !t || !v.value().has_value() || !t.value().has_value()) continue;  // a gap, or before the data
            const double y = v.value().value();
            if (!std::isfinite(y)) continue;
            const double x = double(length_ - 1 - k);  // oldest bar of the window at 0
            pts.push_back({x, y});
            if (last_time == 0) {
                last_time = t.value().value();
                last_x = x;
            }
            first_time = t.value().value();
            first_x = x;
        }
        const auto f = fit(pts);
        std::uint64_t& id = ctx.state().modify(line_);
        if (!f) {
            if (id != 0 && ctx.chart().exists(ObjectId(id))) TRADING_TRY(ctx.chart().remove(ObjectId(id)));
            id = 0;
            return {};
        }
        chart::LineSpec l;
        l.a = chart::ChartPoint::at_time(first_time, f->intercept + f->slope * first_x);
        l.b = chart::ChartPoint::at_time(last_time, f->intercept + f->slope * last_x);
        l.color = color_;
        l.width = width_;
        l.style = style_;
        l.extend = extend_ ? chart::Extend::Right : chart::Extend::None;
        if (id != 0 && ctx.chart().exists(ObjectId(id))) {
            TRADING_TRY(ctx.chart().update_line(ObjectId(id), l));
        } else {
            TRADING_TRY_ASSIGN(nid, ctx.chart().line(l));
            id = nid.value();
        }
        return {};
    }

private:
    trading::Series<double> source_;
    trading::Series<std::int64_t> time_;
    int length_{100};
    trading::Color color_;
    double width_{2.0};
    trading::LineStyle style_{trading::LineStyle::Solid};
    bool extend_{false};
    trading::StateCell<std::uint64_t> line_;
};

TRADING_REGISTER_STUDY(LsfStudy, "swa.lsf", 1)
