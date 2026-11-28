// SPDX-License-Identifier: Apache-2.0
// @NAME@: an oscillator in its own pane. Edit, then press Ctrl+B to build and hot-reload.
#pragma once

#include <trading/trading.hpp>

class @CLASS@ final : public trading::IStudy {
public:
    trading::Result<void> define(trading::StudyBuilder& b) override {
        using namespace trading;
        TRADING_TRY(b.layer_hints({"@NAME@", "momentum", "momentum", false, false}));
        TRADING_TRY(b.chart().set_overlay(false));
        TRADING_TRY_ASSIGN(length, b.inputs().integer("length", "Length", 10, 1, 1000));
        TRADING_TRY_ASSIGN(mom, b.ta().mom(b.market().close(), length) );
        TRADING_TRY_ASSIGN(hist, b.chart().plot("Momentum", mom, PlotStyle::Histogram,
                                                select(mom > 0.0, Color::rgb(38, 166, 154), Color::rgb(239, 83, 80))));
        (void)hist;
        TRADING_TRY(b.chart().hline("Zero", 0.0, colors::gray, LineStyle::Dotted, 1.0, b.chart().own_pane()));
        return {};
    }
    trading::Result<void> on_bar(trading::BarContext&) override { return {}; }
};

TRADING_REGISTER_STUDY(@CLASS@, "@ID@", 1)
