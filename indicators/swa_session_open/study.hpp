// SPDX-License-Identifier: Apache-2.0
// Built-in indicator: session open levels (swa.session_open).
// For each shown session, a horizontal level at the session's first-bar open, drawn from the
// session start to the session end, with an optional label. The current session plus `previous`
// earlier sessions are kept; older levels are deleted. Intraday only.
//
// Inputs (per chart instance, no rebuild):
//   Sessions  which opens to show (regular, extended), how many previous sessions to keep
//   Lines     width, line style per session type, extend the latest level to the right
//   Labels    show labels, what they say (name and price, price, name), where (session end or start)
//   Style     colour per session type
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include <trading/trading.hpp>

class SessionOpenStudy final : public trading::IStudy {
public:
    struct Latest {  // the newest level, so its right extension can be removed when it is superseded
        std::uint64_t line{0};
        std::int64_t start{0}, end{0};
        double price{0};
    };

    trading::Result<void> define(trading::StudyBuilder& b) override {
        using namespace trading;
        TRADING_TRY(b.layer_hints({"Session open levels", "levels", "levels", true, true}));
        TRADING_TRY_ASSIGN(show_regular, b.inputs().group("Sessions").boolean("show_regular", "Show regular-session open", true));
        TRADING_TRY_ASSIGN(show_extended, b.inputs().boolean("show_extended", "Show extended-session open (04:00 ET for US)", false));
        TRADING_TRY_ASSIGN(previous, b.inputs().integer("previous", "Previous sessions", 3, 0, 50));
        const std::vector<InputOption> styles = {{"solid", "Solid"}, {"dashed", "Dashed"}, {"dotted", "Dotted"}};
        TRADING_TRY_ASSIGN(width, b.inputs().group("Lines").floating("line_width", "Line width", 1.5, 0.5, 6.0, 0.5));
        TRADING_TRY_ASSIGN(rstyle, b.inputs().options("regular_style", "Regular line style", "solid", styles));
        TRADING_TRY_ASSIGN(xstyle, b.inputs().options("extended_style", "Extended line style", "dashed", styles));
        TRADING_TRY_ASSIGN(extend, b.inputs().boolean("extend_latest", "Extend the latest level to the right", false));
        TRADING_TRY_ASSIGN(label, b.inputs().group("Labels").boolean("label", "Show labels", true));
        TRADING_TRY_ASSIGN(text, b.inputs().options("label_text", "Label text", "name_price",
                                                     {{"name_price", "Name and price"}, {"price", "Price"}, {"name", "Name"}}));
        TRADING_TRY_ASSIGN(where, b.inputs().options("label_position", "Label position", "end",
                                                      {{"end", "Session end"}, {"start", "Session start"}}));
        TRADING_TRY_ASSIGN(rcol, b.inputs().group("Style").color("regular_color", "Regular open colour", Color::rgb(255, 152, 0)));
        TRADING_TRY_ASSIGN(xcol, b.inputs().color("extended_color", "Extended open colour", Color::rgb(0, 188, 212)));
        auto style_of = [](const std::string& s) {
            return s == "dashed" ? LineStyle::Dashed : s == "dotted" ? LineStyle::Dotted : LineStyle::Solid;
        };
        show_[0] = show_regular;
        show_[1] = show_extended;
        keep_ = previous.value() + 1;
        width_ = width;
        style_[0] = style_of(rstyle.value());
        style_[1] = style_of(xstyle.value());
        extend_ = extend;
        label_ = label;
        label_text_ = text.value();
        label_at_start_ = where.value() == "start";
        color_[0] = rcol;
        color_[1] = xcol;
        precision_ = b.symbol().price_precision;
        intraday_ = b.context().timeframe.is_intraday();
        if (intraday_) {
            for (int k = 0; k < 2; ++k) {
                if (!show_[k]) continue;
                TRADING_TRY_ASSIGN(cal, b.time().session(k == 0 ? SessionSelection::Regular : SessionSelection::Extended));
                cal_[k] = cal;
                TRADING_TRY_ASSIGN(start, b.state().persistent<std::int64_t>(k == 0 ? "reg_start" : "ext_start", INT64_MIN));
                TRADING_TRY_ASSIGN(objs, b.state().persistent<std::vector<std::uint64_t>>(k == 0 ? "reg_objs" : "ext_objs", {}));
                TRADING_TRY_ASSIGN(latest, b.state().persistent<Latest>(k == 0 ? "reg_latest" : "ext_latest", Latest{}));
                start_[k] = start;
                objs_[k] = objs;
                latest_[k] = latest;
            }
        }
        return {};
    }

    trading::Result<void> on_bar(trading::BarContext& ctx) override {
        using namespace trading;
        if (!intraday_) {
            if (ctx.bar_state().is_first_dataset_bar)
                ctx.diagnostics().log(LogLevel::Warning, "Session open levels need an intraday interval");
            return {};
        }
        const auto& bar = ctx.market().bar();
        if (bar.missing) return {};  // no data for this slot (the level waits for the first real bar)
        for (int k = 0; k < 2; ++k) {
            if (!show_[k]) continue;
            const auto inst = cal_[k].instance_at(bar.time_open);
            if (!inst) continue;
            if (ctx.state().get(start_[k]) == inst->start) continue;  // not the session's first bar
            ctx.state().set(start_[k], inst->start);
            auto objs = ctx.state().get(objs_[k]);
            Latest& latest = ctx.state().modify(latest_[k]);
            // The previous latest level stops at its session end once a newer one exists.
            if (extend_ && latest.line != 0 && ctx.chart().exists(ObjectId(latest.line)))
                TRADING_TRY(ctx.chart().update_line(ObjectId(latest.line), spec(k, latest.start, latest.end, latest.price, false)));
            TRADING_TRY_ASSIGN(lid, ctx.chart().line(spec(k, inst->start, inst->end, bar.open, extend_)));
            latest = Latest{lid.value(), inst->start, inst->end, bar.open};
            objs.push_back(lid.value());
            if (label_) {
                chart::LabelSpec l;
                l.at = chart::ChartPoint::at_time(label_at_start_ ? inst->start : inst->end, bar.open);
                const char* name = k == 0 ? "RTH open" : "ETH open";
                char buf[64];
                if (label_text_ == "price") std::snprintf(buf, sizeof buf, "%.*f", precision_, bar.open);
                else if (label_text_ == "name") std::snprintf(buf, sizeof buf, "%s", name);
                else std::snprintf(buf, sizeof buf, "%s %.*f", name, precision_, bar.open);
                l.text = buf;
                l.style = chart::LabelStyle::Left;
                l.color = color_[k].with_transparency(20);
                l.text_color = colors::white;
                l.halign = chart::HAlign::Left;
                TRADING_TRY_ASSIGN(tid, ctx.chart().label(l));
                objs.push_back(tid.value());
            }
            // Keep the current session plus `previous` sessions.
            const std::size_t per = label_ ? 2 : 1;
            while (objs.size() > per * static_cast<std::size_t>(keep_)) {
                for (std::size_t j = 0; j < per; ++j) TRADING_TRY(ctx.chart().remove(ObjectId(objs[j])));
                objs.erase(objs.begin(), objs.begin() + static_cast<std::ptrdiff_t>(per));
            }
            ctx.state().set(objs_[k], std::move(objs));
        }
        return {};
    }

private:
    trading::chart::LineSpec spec(int k, std::int64_t start, std::int64_t end, double price, bool extend) const {
        trading::chart::LineSpec line;
        line.a = trading::chart::ChartPoint::at_time(start, price);
        line.b = trading::chart::ChartPoint::at_time(end, price);
        line.color = color_[k];
        line.width = width_;
        line.style = style_[k];
        line.extend = extend ? trading::chart::Extend::Right : trading::chart::Extend::None;
        return line;
    }

    bool show_[2]{true, false};
    int keep_{4};
    double width_{1.5};
    trading::chart::LineStyle style_[2]{trading::chart::LineStyle::Solid, trading::chart::LineStyle::Dashed};
    bool extend_{false};
    bool label_{true};
    std::string label_text_{"name_price"};
    bool label_at_start_{false};
    trading::Color color_[2];
    int precision_{2};
    bool intraday_{true};
    trading::time::SessionCalendar cal_[2];
    trading::StateCell<std::int64_t> start_[2];
    trading::StateCell<std::vector<std::uint64_t>> objs_[2];
    trading::StateCell<Latest> latest_[2];
};

TRADING_REGISTER_STUDY(SessionOpenStudy, "swa.session_open", 1)
