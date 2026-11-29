// SPDX-License-Identifier: Apache-2.0
// Built-in indicator: MACD with a four-colour histogram, signal-cross dots and an optional higher
// timeframe (swa.macd). After the "CM_MacD_Ult_MTF" design by ChrisMoody (2014); written natively
// for this application.
//
//   MACD      = EMA(source, fast) - EMA(source, slow)      (EMAs are SMA-seeded)
//   Signal    = SMA(MACD, signal length)
//   Histogram = MACD - Signal
//
// Inputs (per chart instance, no rebuild):
//   Inputs    Source; Fast, Slow and Signal lengths; Timeframe (the chart's, or a higher one)
//   Display   show the MACD and Signal lines; dots where they cross; the histogram; MACD colour
//             changing with the signal cross; a four-colour histogram (else one colour)
//   Colours   MACD above / below the signal, the signal line, the histogram's four states (rising
//             or falling, above or below zero), a flat histogram, the one-colour histogram, zero line
//
// Histogram colours: rising above zero, falling above zero, falling at or below zero, rising at or
// below zero; unchanged from the previous bar: the flat colour.
//
// Higher timeframe: the chart's bars are combined into bars of the chosen timeframe (aligned to the
// trading session where the hours are known, else to the clock; days by trading date, weeks from
// Monday). Each higher-timeframe value develops with the chart bars inside it and never uses later
// bars. A timeframe shorter than the chart's gives the chart's values.
#pragma once

#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include <trading/trading.hpp>

class MacdStudy final : public trading::IStudy {
public:
    // One SMA-seeded EMA over completed (higher-timeframe) bars, with a developing value for the bar
    // still forming.
    struct Ema {
        int n{0};          // completed values seen
        double sum{0};     // their sum, until the seed
        double value{0};   // the EMA of the completed values, once n >= length
        double next(int length, double x) const {  // value including a developing x; NaN before the seed
            if (n + 1 < length) return std::numeric_limits<double>::quiet_NaN();
            if (n + 1 == length) return (sum + x) / length;
            const double a = 2.0 / (length + 1.0);
            return a * x + (1 - a) * value;
        }
        void commit(int length, double x) {
            const double v = next(length, x);
            ++n;
            if (n <= length) sum += x;
            if (n >= length) value = v;
        }
    };
    struct Calc {
        std::int64_t bucket{std::numeric_limits<std::int64_t>::min()};
        double o{0}, h{0}, l{0}, c{0}, v{0};  // the forming higher-timeframe bar
        bool have{false};
        Ema fast, slow;
        std::vector<double> macd_done;  // the latest completed MACD values (signal length - 1 at most)
        double prev_hist{std::numeric_limits<double>::quiet_NaN()};
        double prev_diff{std::numeric_limits<double>::quiet_NaN()};  // MACD - Signal on the previous bar
    };

    static double source_of(const std::string& s, double o, double h, double l, double c, double v) {
        if (s == "open") return o;
        if (s == "high") return h;
        if (s == "low") return l;
        if (s == "hl2") return (h + l) / 2;
        if (s == "hlc3") return (h + l + c) / 3;
        if (s == "ohlc4") return (o + h + l + c) / 4;
        if (s == "hlcc4") return (h + l + c + c) / 4;
        if (s == "volume") return v;
        return c;
    }

    trading::Result<void> define(trading::StudyBuilder& b) override {
        using namespace trading;
        TRADING_TRY(b.layer_hints({"MACD", "momentum", "momentum", false, false}));
        TRADING_TRY(b.chart().set_overlay(false));
        TRADING_TRY_ASSIGN(source, b.inputs().group("Inputs").options("source", "Source", "close",
                                                                       {{"close", "Close"}, {"open", "Open"}, {"high", "High"},
                                                                        {"low", "Low"}, {"hl2", "HL2"}, {"hlc3", "HLC3"},
                                                                        {"ohlc4", "OHLC4"}, {"hlcc4", "HLCC4"}}));
        TRADING_TRY_ASSIGN(fast, b.inputs().integer("fast", "Fast length", 12, 1, 2000));
        TRADING_TRY_ASSIGN(slow, b.inputs().integer("slow", "Slow length", 26, 1, 2000));
        TRADING_TRY_ASSIGN(signal, b.inputs().integer("signal", "Signal length", 9, 1, 2000));
        TRADING_TRY_ASSIGN(tf, b.inputs().options("timeframe", "Timeframe", "chart",
                                                   {{"chart", "Chart"},
                                                    {"5", "5 minutes"},
                                                    {"15", "15 minutes"},
                                                    {"30", "30 minutes"},
                                                    {"60", "1 hour"},
                                                    {"120", "2 hours"},
                                                    {"240", "4 hours"},
                                                    {"D", "1 day"},
                                                    {"W", "1 week"}}));
        TRADING_TRY_ASSIGN(show_lines, b.inputs().group("Display").boolean("show_lines", "Show MACD & Signal lines", true));
        TRADING_TRY_ASSIGN(show_dots, b.inputs().boolean("show_dots", "Show dots where MACD crosses the Signal line", true));
        TRADING_TRY_ASSIGN(show_hist, b.inputs().boolean("show_histogram", "Show histogram", true));
        TRADING_TRY_ASSIGN(macd_change, b.inputs().boolean("macd_color_change", "MACD colour changes at a Signal cross", true));
        TRADING_TRY_ASSIGN(hist_four, b.inputs().boolean("histogram_4_colors", "Histogram in 4 colours", true));
        TRADING_TRY_ASSIGN(c_above, b.inputs().group("Colours").color("macd_above", "MACD above Signal", Color::rgb(0, 255, 0)));
        TRADING_TRY_ASSIGN(c_below, b.inputs().color("macd_below", "MACD below Signal", Color::rgb(255, 0, 0)));
        TRADING_TRY_ASSIGN(c_signal, b.inputs().color("signal_color", "Signal line", Color::rgb(255, 255, 0)));
        TRADING_TRY_ASSIGN(c_up_pos, b.inputs().color("hist_up_above", "Histogram rising above zero", Color::rgb(0, 255, 255)));
        TRADING_TRY_ASSIGN(c_dn_pos, b.inputs().color("hist_down_above", "Histogram falling above zero", Color::rgb(0, 0, 255)));
        TRADING_TRY_ASSIGN(c_dn_neg, b.inputs().color("hist_down_below", "Histogram falling below zero", Color::rgb(255, 0, 0)));
        TRADING_TRY_ASSIGN(c_up_neg, b.inputs().color("hist_up_below", "Histogram rising below zero", Color::rgb(128, 0, 0)));
        TRADING_TRY_ASSIGN(c_flat, b.inputs().color("hist_flat", "Histogram unchanged", Color::rgb(255, 255, 0)));
        TRADING_TRY_ASSIGN(c_one, b.inputs().color("hist_one", "Histogram (one colour)", Color::rgb(128, 128, 128)));
        TRADING_TRY_ASSIGN(c_zero, b.inputs().color("zero_color", "Zero line", Color::rgb(255, 255, 255)));

        source_ = source.value();
        fast_ = fast;
        slow_ = slow;
        signal_ = signal;
        tf_ = tf.value();
        show_lines_ = show_lines;
        show_dots_ = show_dots;
        show_hist_ = show_hist;
        macd_change_ = macd_change;
        hist_four_ = hist_four;
        above_ = c_above;
        below_ = c_below;
        signal_color_ = c_signal;
        up_pos_ = c_up_pos;
        dn_pos_ = c_dn_pos;
        dn_neg_ = c_dn_neg;
        up_neg_ = c_up_neg;
        flat_ = c_flat;
        one_ = c_one;
        if (tf_ != "chart") {
            // Session hours align intraday buckets and give the trading date; without them, the clock.
            if (auto cal = b.time().session(SessionSelection::Regular)) {
                cal_ = cal.value();
                have_cal_ = cal_.valid();
            }
        }

        TRADING_TRY_ASSIGN(m, b.series().computed<double>("macd"));
        TRADING_TRY_ASSIGN(s, b.series().computed<double>("signal"));
        TRADING_TRY_ASSIGN(h, b.series().computed<double>("histogram"));
        TRADING_TRY_ASSIGN(x, b.series().computed<double>("cross"));
        TRADING_TRY_ASSIGN(mc, b.series().computed<Color>("macd_color"));
        TRADING_TRY_ASSIGN(sc, b.series().computed<Color>("signal_color"));
        TRADING_TRY_ASSIGN(hc, b.series().computed<Color>("hist_color"));
        macd_out_ = m;
        signal_out_ = s;
        hist_out_ = h;
        cross_out_ = x;
        macd_color_ = mc;
        signal_color_out_ = sc;
        hist_color_ = hc;
        const PaneId pane = b.chart().own_pane();
        chart::PlotOptions hist_opt;
        hist_opt.line_width = 4;
        TRADING_TRY(b.chart().plot("Histogram", h, PlotStyle::Histogram, hc, hist_opt));
        chart::PlotOptions macd_opt;
        macd_opt.line_width = 4;
        TRADING_TRY(b.chart().plot("MACD", m, PlotStyle::Line, mc, macd_opt));
        chart::PlotOptions sig_opt;
        sig_opt.line_width = 2;
        TRADING_TRY(b.chart().plot("Signal Line", s, PlotStyle::Line, sc, sig_opt));
        chart::PlotOptions dot_opt;
        dot_opt.line_width = 4;
        TRADING_TRY(b.chart().plot("Cross", x, PlotStyle::Circles, mc, dot_opt));
        TRADING_TRY(b.chart().hline("0 Line", 0.0, c_zero, LineStyle::Solid, 2.0, pane));
        TRADING_TRY_ASSIGN(st, b.state().persistent<Calc>("calc", Calc{}));
        calc_ = st;
        return {};
    }

    trading::Result<void> on_bar(trading::BarContext& ctx) override {
        using namespace trading;
        const auto& bar = ctx.market().bar();
        if (bar.missing) return {};  // no data for this slot: nothing is drawn there
        Calc& k = ctx.state().modify(calc_);
        const std::int64_t key = bucket(ctx.bar_index(), bar.time_open);
        const double vol = bar.volume.has_value() ? bar.volume.value() : 0.0;
        if (key != k.bucket) {
            if (k.have) commit(k);  // the previous (higher-timeframe) bar is complete
            k.bucket = key;
            k.o = bar.open;
            k.h = bar.high;
            k.l = bar.low;
            k.c = bar.close;
            k.v = vol;
            k.have = true;
        } else {
            k.h = std::max(k.h, bar.high);
            k.l = std::min(k.l, bar.low);
            k.c = bar.close;
            k.v += vol;
        }
        // Values as of this chart bar: completed bars plus the forming one.
        const double x = source_of(source_, k.o, k.h, k.l, k.c, k.v);
        const double macd = k.fast.next(fast_, x) - k.slow.next(slow_, x);
        double sig = std::numeric_limits<double>::quiet_NaN();
        if (std::isfinite(macd) && int(k.macd_done.size()) >= signal_ - 1) {
            double sum = macd;
            for (int i = 0; i < signal_ - 1; ++i) sum += k.macd_done[k.macd_done.size() - 1 - std::size_t(i)];
            sig = sum / signal_;
        }
        if (!std::isfinite(macd)) return {};
        const double hist = std::isfinite(sig) ? macd - sig : std::numeric_limits<double>::quiet_NaN();
        const bool above = std::isfinite(sig) && macd >= sig;
        const Color mcol = macd_change_ && above ? above_ : below_;  // no Signal yet: not above
        const Color scol = macd_change_ ? signal_color_ : above_;
        if (show_lines_) {
            TRADING_TRY(ctx.series().set(macd_out_, Value<double>::of(macd)));
            if (std::isfinite(sig)) TRADING_TRY(ctx.series().set(signal_out_, Value<double>::of(sig)));
        }
        TRADING_TRY(ctx.series().set(macd_color_, Value<Color>::of(mcol)));
        TRADING_TRY(ctx.series().set(signal_color_out_, Value<Color>::of(scol)));
        if (std::isfinite(hist)) {
            Color hcol = one_;
            if (hist_four_) {
                const double p = k.prev_hist;
                if (!std::isfinite(p) || hist == p) hcol = flat_;
                else if (hist > 0) hcol = hist > p ? up_pos_ : dn_pos_;
                else hcol = hist < p ? dn_neg_ : up_neg_;
            }
            if (show_hist_) TRADING_TRY(ctx.series().set(hist_out_, Value<double>::of(hist)));
            TRADING_TRY(ctx.series().set(hist_color_, Value<Color>::of(hcol)));
            // A cross: MACD moved from one side of the Signal line to the other (or onto it).
            const double d = macd - sig, pd = k.prev_diff;
            const bool cross = std::isfinite(pd) && ((d > 0 && pd <= 0) || (d < 0 && pd >= 0));
            if (show_dots_ && cross) TRADING_TRY(ctx.series().set(cross_out_, Value<double>::of(sig)));
            k.prev_hist = hist;
            k.prev_diff = d;
        }
        return {};
    }

private:
    std::int64_t bucket(std::int64_t index, trading::Timestamp t) const {
        constexpr std::int64_t kMin = 60000, kDay = 86400000;
        if (tf_ == "chart") return index;
        if (tf_ == "D" || tf_ == "W") {
            std::int64_t day = trading::time::floor_div(t, kDay);
            if (have_cal_)
                if (const auto inst = cal_.instance_at(t)) day = inst->trading_day;
            // 1970-01-01 was a Thursday: weeks start on Monday.
            return tf_ == "D" ? day : trading::time::floor_div(day + 3, 7);
        }
        const std::int64_t len = std::int64_t(std::stoi(tf_)) * kMin;
        if (have_cal_)
            if (const auto inst = cal_.instance_at(t)) return inst->start + ((t - inst->start) / len) * len;
        return trading::time::floor_div(t, len) * len;
    }
    void commit(Calc& k) const {
        const double x = source_of(source_, k.o, k.h, k.l, k.c, k.v);
        const double m = k.fast.next(fast_, x) - k.slow.next(slow_, x);
        k.fast.commit(fast_, x);
        k.slow.commit(slow_, x);
        if (std::isfinite(m)) {
            k.macd_done.push_back(m);
            const std::size_t keep = std::size_t(std::max(1, signal_ - 1));
            if (k.macd_done.size() > keep) k.macd_done.erase(k.macd_done.begin(), k.macd_done.end() - std::ptrdiff_t(keep));
        }
    }

    std::string source_{"close"}, tf_{"chart"};
    int fast_{12}, slow_{26}, signal_{9};
    bool show_lines_{true}, show_dots_{true}, show_hist_{true}, macd_change_{true}, hist_four_{true};
    trading::Color above_, below_, signal_color_, up_pos_, dn_pos_, dn_neg_, up_neg_, flat_, one_;
    trading::time::SessionCalendar cal_;
    bool have_cal_{false};
    trading::ComputedSeries<double> macd_out_, signal_out_, hist_out_, cross_out_;
    trading::ComputedSeries<trading::Color> macd_color_, signal_color_out_, hist_color_;
    trading::StateCell<Calc> calc_;
};

TRADING_REGISTER_STUDY(MacdStudy, "swa.macd", 1)
