// SPDX-License-Identifier: Apache-2.0
// Built-in indicator: Relative Strength Index (swa.rsi). Own pane, fixed 0-100 scale.
//
// Inputs (per chart instance, no rebuild):
//   RSI Settings  Length, Source, Calculate Divergence
//   Smoothing     None, or an average of the RSI (SMA, EMA, SMMA (RMA), WMA, VWMA) with its own
//                 length: the line shown is then the smoothed RSI
//   Levels        Overbought, Middle and Oversold levels
// Drawn: one line (the RSI), the three levels and the background between overbought and
// oversold. To shade the RSI beyond a level, add a Fill item (outlier = RSI, centre = the level).
//
// Divergence (when switched on): pivots of the RSI are found with 5 bars on each side, so a pivot
// is confirmed 5 bars after it. A regular bullish divergence is a pivot low of the RSI above the
// previous one while price made a lower low; bearish is the mirror image at pivot highs. The two
// pivots must be 5 to 60 bars apart. Each divergence draws a line between the pivots and a label.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <trading/trading.hpp>

class RsiStudy final : public trading::IStudy {
public:
    struct Pivot {
        std::int64_t bar{-1};
        double osc{0}, price{0};
    };
    struct Divergences {
        Pivot low, high;
        std::vector<std::uint64_t> objects;  // oldest first, capped
    };

    trading::Result<void> define(trading::StudyBuilder& b) override {
        using namespace trading;
        TRADING_TRY(b.layer_hints({"RSI", "momentum", "momentum", false, false}));
        TRADING_TRY(b.chart().set_overlay(false));
        TRADING_TRY_ASSIGN(length, b.inputs().group("RSI Settings").integer("length", "RSI Length", 14, 1, 2000));
        TRADING_TRY_ASSIGN(source, b.inputs().source("source", "Source", "close"));
        TRADING_TRY_ASSIGN(divergence, b.inputs().boolean("divergence", "Calculate Divergence", false,
                                                           "Mark regular bullish and bearish divergences between the RSI and price"));
        TRADING_TRY_ASSIGN(smooth, b.inputs().group("Smoothing").options("smooth_type", "Type", "none",
                                                                          {{"none", "None"},
                                                                           {"sma", "SMA"},
                                                                           {"ema", "EMA"},
                                                                           {"rma", "SMMA (RMA)"},
                                                                           {"wma", "WMA"},
                                                                           {"vwma", "VWMA"}}));
        TRADING_TRY_ASSIGN(smooth_length, b.inputs().integer("smooth_length", "Length", 14, 1, 2000));
        TRADING_TRY_ASSIGN(upper, b.inputs().group("Levels").floating("overbought", "Overbought", 70, 50, 100, 1));
        TRADING_TRY_ASSIGN(middle, b.inputs().floating("middle", "Middle", 50, 0, 100, 1));
        TRADING_TRY_ASSIGN(lower, b.inputs().floating("oversold", "Oversold", 30, 0, 50, 1));

        // One line: the RSI, or its smoothed average when smoothing is chosen.
        TRADING_TRY_ASSIGN(rsi, b.ta().rsi(source, length));
        if (smooth.value() != "none") {
            TRADING_TRY_ASSIGN(s, b.ta().ma(smooth.value(), rsi, smooth_length));
            rsi = s;
        }
        const PaneId pane = b.chart().own_pane();
        TRADING_TRY(b.chart().pane_scale(pane, 0.0, 100.0));
        TRADING_TRY(b.chart().plot("RSI", rsi, PlotStyle::Line, Color::rgb(126, 87, 194)));

        // Levels and the background between overbought and oversold. Shading the RSI beyond a
        // level is a Fill item in the layer (outlier = RSI, centre = the level).
        const Color level = Color::rgb(120, 123, 134);
        TRADING_TRY_ASSIGN(hi, b.chart().hline("RSI Upper Band", upper, level, LineStyle::Dashed, 1.0, pane));
        TRADING_TRY(b.chart().hline("RSI Middle Band", middle, level.with_transparency(50), LineStyle::Dotted, 1.0, pane));
        TRADING_TRY_ASSIGN(lo, b.chart().hline("RSI Lower Band", lower, level, LineStyle::Dashed, 1.0, pane));
        TRADING_TRY(b.chart().fill(hi, lo, Color::rgb(126, 87, 194).with_transparency(90), "RSI Background Fill"));

        TRADING_TRY(b.alerts().condition("rsi_overbought", signals::cross_above(rsi, upper.value()),
                                         "{{ticker}} RSI crossed above {{plot:RSI}}"));
        TRADING_TRY(b.alerts().condition("rsi_oversold", signals::cross_below(rsi, lower.value()),
                                         "{{ticker}} RSI crossed below {{plot:RSI}}"));

        divergence_ = divergence;
        rsi_ = rsi;
        low_ = b.market().low();
        high_ = b.market().high();
        pane_ = pane;
        if (divergence_) {
            TRADING_TRY_ASSIGN(st, b.state().persistent<Divergences>("divergences", Divergences{}));
            state_ = st;
        }
        return {};
    }

    trading::Result<void> on_bar(trading::BarContext& ctx) override {
        using namespace trading;
        if (!divergence_) return {};
        constexpr int kLeft = 5, kRight = 5, kMinApart = 5, kMaxApart = 60;
        const std::int64_t now = ctx.bar_index();
        if (now < kLeft + kRight) return {};
        double osc[kLeft + kRight + 1];
        for (int k = 0; k <= kLeft + kRight; ++k) {
            auto v = ctx.value(rsi_, k);
            if (!v || !v.value().has_value()) return {};
            osc[k] = v.value().value();
        }
        const double c = osc[kRight];
        bool is_low = true, is_high = true;
        for (int k = 0; k <= kLeft + kRight; ++k) {
            if (k == kRight) continue;
            // Older bars (k > kRight) must be strictly beyond the pivot; newer ones may tie.
            if (k > kRight ? !(c < osc[k]) : !(c <= osc[k])) is_low = false;
            if (k > kRight ? !(c > osc[k]) : !(c >= osc[k])) is_high = false;
        }
        if (!is_low && !is_high) return {};
        Divergences& st = ctx.state().modify(state_);
        const std::int64_t bar = now - kRight;
        auto apart = [&](const Pivot& prev) { return prev.bar >= 0 && bar - prev.bar >= kMinApart && bar - prev.bar <= kMaxApart; };
        if (is_low) {
            auto p = ctx.value(low_, kRight);
            if (p && p.value().has_value()) {
                const Pivot cur{bar, c, p.value().value()};
                if (apart(st.low) && cur.osc > st.low.osc && cur.price < st.low.price)
                    TRADING_TRY(mark(ctx, st, st.low, cur, true));
                st.low = cur;
            }
        }
        if (is_high) {
            auto p = ctx.value(high_, kRight);
            if (p && p.value().has_value()) {
                const Pivot cur{bar, c, p.value().value()};
                if (apart(st.high) && cur.osc < st.high.osc && cur.price > st.high.price)
                    TRADING_TRY(mark(ctx, st, st.high, cur, false));
                st.high = cur;
            }
        }
        return {};
    }

private:
    trading::Result<void> mark(trading::BarContext& ctx, Divergences& st, const Pivot& a, const Pivot& z, bool bullish) {
        using namespace trading;
        const Color col = bullish ? Color::rgb(76, 175, 80) : Color::rgb(242, 54, 69);
        chart::LineSpec line;
        line.a = chart::ChartPoint::at_bar(a.bar, a.osc);
        line.b = chart::ChartPoint::at_bar(z.bar, z.osc);
        line.color = col;
        line.width = 2.0;
        line.pane = pane_;
        TRADING_TRY_ASSIGN(lid, ctx.chart().line(line));
        chart::LabelSpec label;
        label.at = chart::ChartPoint::at_bar(z.bar, bullish ? z.osc - 6.0 : z.osc + 6.0);
        label.text = bullish ? "Bull" : "Bear";
        label.style = bullish ? chart::LabelStyle::Up : chart::LabelStyle::Down;
        label.color = col;
        label.text_color = colors::white;
        label.pane = pane_;
        TRADING_TRY_ASSIGN(tid, ctx.chart().label(label));
        st.objects.push_back(lid.value());
        st.objects.push_back(tid.value());
        // Keep the most recent 200 divergences (400 objects) within the drawing budget.
        while (st.objects.size() > 400) {
            if (ctx.chart().exists(ObjectId(st.objects.front()))) TRADING_TRY(ctx.chart().remove(ObjectId(st.objects.front())));
            st.objects.erase(st.objects.begin());
        }
        return {};
    }

    bool divergence_{false};
    trading::Series<double> rsi_, low_, high_;
    trading::PaneId pane_{};
    trading::StateCell<Divergences> state_;
};

TRADING_REGISTER_STUDY(RsiStudy, "swa.rsi", 1)
