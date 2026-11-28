// SPDX-License-Identifier: Apache-2.0
// Built-in indicator: Average True Range (swa.atr), own pane.
//
// Inputs (per chart instance, no rebuild): Length, and Smoothing = how the true range is averaged:
// RMA (Wilder, the classic ATR), SMA, EMA or WMA. Colour and width are in the Style tab.
#pragma once

#include <trading/trading.hpp>

class AtrStudy final : public trading::IStudy {
public:
    trading::Result<void> define(trading::StudyBuilder& b) override {
        using namespace trading;
        TRADING_TRY(b.layer_hints({"ATR", "volatility", "volatility", false, false}));
        TRADING_TRY(b.chart().set_overlay(false));
        TRADING_TRY_ASSIGN(length, b.inputs().integer("length", "Length", 14, 1, 1000));
        TRADING_TRY_ASSIGN(smoothing, b.inputs().options("smoothing", "Smoothing", "rma",
                                                          {{"rma", "RMA"}, {"sma", "SMA"}, {"ema", "EMA"}, {"wma", "WMA"}}));
        TRADING_TRY_ASSIGN(atr, b.ta().ma(smoothing.value(), b.ta().true_range(), length));
        TRADING_TRY(b.chart().plot("ATR", atr, PlotStyle::Line, Color::rgb(183, 28, 28)));
        return {};
    }
    trading::Result<void> on_bar(trading::BarContext&) override { return {}; }
};

TRADING_REGISTER_STUDY(AtrStudy, "swa.atr", 1)
