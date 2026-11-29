// SPDX-License-Identifier: Apache-2.0
// Built-in indicator: volume profile (swa.volume_profile).
//
// Inputs (per chart instance, no rebuild):
//   Inputs      Period (each regular session, each extended session, or a fixed range);
//               Rows Layout (Number of Rows, or Ticks Per Row) and Row Size; Volume (Up/Down,
//               Total or Delta); Value Area Volume %; how many periods are kept
//   Fixed range start and end
//   Appearance  show the histogram, its placement (left or right of the period) and width,
//               show the POC and the value area, extend the POC to the right
//   Style       colours of up and down volume, the POC and the value area
//
// For each period the price range is split into rows. Each bar's volume is spread uniformly over
// the rows its [low, high] overlaps, in proportion to the overlap (an approximation: bars carry no
// intrabar volume), and split into up/down volume by close >= open. POC = row with the most total
// volume. The value area grows from the POC by adding the adjacent row with more volume until it
// holds the requested share of the total. Delta shows up minus down volume per row (positive in
// the up colour, negative in the down colour).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

#include <trading/trading.hpp>

class VolumeProfileStudy final : public trading::IStudy {
public:
    struct BarSlice {
        double low{0}, high{0}, up{0}, down{0};
    };
    struct Period {
        std::int64_t key{INT64_MIN};
        std::int64_t start{0}, end{0};
        std::uint64_t object{0};    // the histogram
        std::uint64_t poc_line{0};  // the extended POC line, when shown
        std::vector<BarSlice> bars;
    };
    using Done = std::vector<std::pair<std::uint64_t, std::uint64_t>>;  // histogram, POC line

    trading::Result<void> define(trading::StudyBuilder& b) override {
        using namespace trading;
        TRADING_TRY(b.layer_hints({"Volume profile", "volume_profile", "volume", true, false}));
        TRADING_TRY_ASSIGN(period, b.inputs().group("Inputs").options("period", "Period", "regular",
                                                                       {{"regular", "Each regular session"},
                                                                        {"extended", "Each extended session"},
                                                                        {"fixed", "Fixed range"}}));
        TRADING_TRY_ASSIGN(layout, b.inputs().options("rows_layout", "Rows Layout", "count",
                                                       {{"count", "Number of Rows"}, {"ticks", "Ticks Per Row"}}));
        TRADING_TRY_ASSIGN(rows, b.inputs().integer("rows", "Row Size", 24, 1, 1000));
        TRADING_TRY_ASSIGN(volume, b.inputs().options("volume", "Volume", "updown",
                                                       {{"updown", "Up/Down"}, {"total", "Total"}, {"delta", "Delta"}}));
        TRADING_TRY_ASSIGN(va, b.inputs().floating("value_area", "Value Area Volume %", 70.0, 1.0, 100.0, 1.0));
        TRADING_TRY_ASSIGN(keep, b.inputs().integer("max_periods", "Periods kept", 60, 1, 500));
        TRADING_TRY_ASSIGN(from, b.inputs().group("Fixed range").datetime("start", "Start", 0));
        TRADING_TRY_ASSIGN(to, b.inputs().datetime("end", "End", 4102444800000LL));
        TRADING_TRY_ASSIGN(show_hist, b.inputs().group("Appearance").boolean("show_histogram", "Show histogram", true));
        TRADING_TRY_ASSIGN(placement, b.inputs().options("placement", "Placement", "left", {{"left", "Left"}, {"right", "Right"}}));
        TRADING_TRY_ASSIGN(width, b.inputs().floating("width_pct", "Width (% of the period)", 35.0, 5.0, 100.0, 5.0));
        TRADING_TRY_ASSIGN(show_poc, b.inputs().boolean("show_poc", "Show POC", true));
        TRADING_TRY_ASSIGN(extend_poc, b.inputs().boolean("extend_poc", "Extend POC Right", false));
        TRADING_TRY_ASSIGN(show_va, b.inputs().boolean("show_va", "Show value area", true));
        TRADING_TRY_ASSIGN(up, b.inputs().group("Style").color("up_color", "Up volume", Color::rgb(38, 166, 154).with_transparency(45)));
        TRADING_TRY_ASSIGN(dn, b.inputs().color("down_color", "Down volume", Color::rgb(239, 83, 80).with_transparency(45)));
        TRADING_TRY_ASSIGN(poc, b.inputs().color("poc_color", "POC", Color::rgb(255, 235, 59)));
        TRADING_TRY_ASSIGN(vac, b.inputs().color("va_color", "Value area", Color::rgb(41, 98, 255).with_transparency(88)));
        mode_ = period.value() == "fixed" ? 2 : period.value() == "extended" ? 1 : 0;
        fixed_from_ = from;
        fixed_to_ = to;
        ticks_layout_ = layout.value() == "ticks";
        rows_ = rows;
        volume_ = volume.value() == "total" ? 1 : volume.value() == "delta" ? 2 : 0;
        va_ = va.value() / 100.0;
        keep_ = keep;
        show_hist_ = show_hist;
        right_ = placement.value() == "right";
        width_ = width.value() / 100.0;
        show_poc_ = show_poc;
        extend_poc_ = extend_poc;
        show_va_ = show_va;
        up_ = up;
        down_ = dn;
        poc_ = poc;
        vac_ = vac;
        if (mode_ != 2) {
            TRADING_TRY_ASSIGN(cal, b.time().session(mode_ == 1 ? SessionSelection::Extended : SessionSelection::Regular));
            cal_ = cal;
        }
        TRADING_TRY_ASSIGN(cur, b.state().persistent<Period>("period", Period{}));
        TRADING_TRY_ASSIGN(done, b.state().persistent<Done>("done", {}));
        cur_ = cur;
        done_ = done;
        return {};
    }

    trading::Result<void> on_bar(trading::BarContext& ctx) override {
        using namespace trading;
        const auto& bar = ctx.market().bar();
        if (bar.missing) return {};  // no data for this slot: nothing to add to the profile
        std::int64_t key = INT64_MIN, start = 0, end = 0;
        if (mode_ == 2) {
            if (bar.time_open >= fixed_from_ && bar.time_open < fixed_to_) {
                key = fixed_from_;
                start = fixed_from_;
                end = std::min<std::int64_t>(fixed_to_, std::max<std::int64_t>(bar.time_close, fixed_from_ + 1));
            }
        } else if (const auto inst = cal_.instance_at(bar.time_open)) {
            key = inst->start;
            start = inst->start;
            end = inst->end;
        }
        Period& p = ctx.state().modify(cur_);
        if (key != INT64_MIN && key != p.key) {
            if (p.key != INT64_MIN) {
                TRADING_TRY(publish(ctx, p));
                auto& done = ctx.state().modify(done_);
                done.push_back({p.object, p.poc_line});
                while (static_cast<std::int64_t>(done.size()) >= keep_) {
                    for (const std::uint64_t id : {done.front().first, done.front().second})
                        if (id != 0 && ctx.chart().exists(ObjectId(id))) TRADING_TRY(ctx.chart().remove(ObjectId(id)));
                    done.erase(done.begin());
                }
            }
            p = Period{};
            p.key = key;
            p.start = start;
            p.end = end;
        }
        if (key != INT64_MIN && bar.volume.has_value()) {
            BarSlice s;
            s.low = bar.low;
            s.high = bar.high;
            (bar.close >= bar.open ? s.up : s.down) = bar.volume.value();
            p.bars.push_back(s);
            if (mode_ == 2) p.end = std::max(p.end, std::min<std::int64_t>(fixed_to_, bar.time_close));
        }
        const auto& bs = ctx.bar_state();
        if (p.key != INT64_MIN && (bs.is_last_confirmed_history || bs.is_realtime || bs.is_last_dataset_bar.is_true()))
            TRADING_TRY(publish(ctx, p));
        return {};
    }

private:
    trading::Result<void> publish(trading::BarContext& ctx, Period& p) {
        using namespace trading;
        if (p.bars.empty()) return {};
        double lo = p.bars.front().low, hi = p.bars.front().high;
        for (const auto& s : p.bars) {
            lo = std::min(lo, s.low);
            hi = std::max(hi, s.high);
        }
        const double tick = std::max(ctx.market().symbol().min_tick, 1e-9);
        if (hi - lo < tick) {
            lo -= tick / 2;
            hi += tick / 2;
        }
        int n = rows_;
        double step = (hi - lo) / n;
        if (ticks_layout_) {
            // Ticks Per Row: fixed-height rows from the period's low; at most 500 rows.
            step = std::max(tick * rows_, (hi - lo) / 500.0);
            n = std::max(1, static_cast<int>(std::ceil((hi - lo) / step - 1e-9)));
            hi = lo + step * n;
        }
        chart::PriceHistogramSpec spec;
        spec.time_start = p.start;
        spec.time_end = std::max(p.end, p.start + 1);
        spec.width_fraction = width_;
        spec.grow_from_start = !right_;
        spec.color_a = show_hist_ ? up_ : up_.with_transparency(100);
        spec.color_b = show_hist_ ? down_ : down_.with_transparency(100);
        spec.poc_color = poc_;
        spec.value_area_color = vac_;
        spec.rows.resize(static_cast<std::size_t>(n));
        for (int r = 0; r < n; ++r) {
            spec.rows[r].price_low = lo + step * r;
            spec.rows[r].price_high = r + 1 == n ? hi : lo + step * (r + 1);
        }
        for (const auto& s : p.bars) {
            const double span = s.high - s.low;
            if (span <= 0) {
                const int r = std::clamp(static_cast<int>((s.low - lo) / step), 0, n - 1);
                spec.rows[r].value_a += s.up;
                spec.rows[r].value_b += s.down;
                continue;
            }
            const int r0 = std::clamp(static_cast<int>((s.low - lo) / step), 0, n - 1);
            const int r1 = std::clamp(static_cast<int>((s.high - lo) / step), 0, n - 1);
            for (int r = r0; r <= r1; ++r) {
                const double ov = std::min(s.high, spec.rows[r].price_high) - std::max(s.low, spec.rows[r].price_low);
                if (ov <= 0) continue;
                const double f = ov / span;
                spec.rows[r].value_a += s.up * f;
                spec.rows[r].value_b += s.down * f;
            }
        }
        // POC and value area always use total volume.
        auto vol = [&](int r) { return spec.rows[r].value_a + spec.rows[r].value_b; };
        double total = 0;
        int poc = 0;
        for (int r = 0; r < n; ++r) {
            total += vol(r);
            if (vol(r) > vol(poc)) poc = r;
        }
        const double poc_price = (spec.rows[poc].price_low + spec.rows[poc].price_high) / 2;
        if (total > 0 && show_poc_) spec.poc_price = Value<double>::of(poc_price);
        if (total > 0 && show_va_) {
            int a = poc, z = poc;
            double acc = vol(poc);
            while (acc < va_ * total && (a > 0 || z < n - 1)) {
                const double below = a > 0 ? vol(a - 1) : -1.0;
                const double above = z < n - 1 ? vol(z + 1) : -1.0;
                if (above >= below) acc += vol(++z);
                else acc += vol(--a);
            }
            spec.value_area_low = Value<double>::of(spec.rows[a].price_low);
            spec.value_area_high = Value<double>::of(spec.rows[z].price_high);
        }
        // What the rows show.
        for (auto& row : spec.rows) {
            if (volume_ == 1) {
                row.value_a += row.value_b;
                row.value_b = 0;
            } else if (volume_ == 2) {
                const double d = row.value_a - row.value_b;
                row.value_a = std::max(d, 0.0);
                row.value_b = std::max(-d, 0.0);
            }
        }
        if (p.object != 0 && ctx.chart().exists(ObjectId(p.object))) {
            TRADING_TRY(ctx.chart().update_price_histogram(ObjectId(p.object), spec));
        } else {
            TRADING_TRY_ASSIGN(id, ctx.chart().price_histogram(spec));
            p.object = id.value();
        }
        if (extend_poc_ && show_poc_ && total > 0) {
            chart::LineSpec line;
            line.a = chart::ChartPoint::at_time(spec.time_end, poc_price);
            line.b = chart::ChartPoint::at_time(spec.time_end, poc_price);
            line.extend = chart::Extend::Right;
            line.color = poc_;
            line.style = LineStyle::Dashed;
            if (p.poc_line != 0 && ctx.chart().exists(ObjectId(p.poc_line))) {
                TRADING_TRY(ctx.chart().update_line(ObjectId(p.poc_line), line));
            } else {
                TRADING_TRY_ASSIGN(id, ctx.chart().line(line));
                p.poc_line = id.value();
            }
        }
        return {};
    }

    int mode_{0};
    trading::Timestamp fixed_from_{0}, fixed_to_{0};
    bool ticks_layout_{false};
    int rows_{24};
    int volume_{0};  // 0 up/down, 1 total, 2 delta
    double va_{0.7};
    std::int64_t keep_{60};
    bool show_hist_{true}, right_{false}, show_poc_{true}, extend_poc_{false}, show_va_{true};
    double width_{0.35};
    trading::Color up_, down_, poc_, vac_;
    trading::time::SessionCalendar cal_;
    trading::StateCell<Period> cur_;
    trading::StateCell<Done> done_;
};

TRADING_REGISTER_STUDY(VolumeProfileStudy, "swa.volume_profile", 1)
