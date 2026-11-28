// SPDX-License-Identifier: Apache-2.0
// Built-in indicator: Moving Average (swa.ma). Built through the user indicator pipe.
//
// One line. Inputs are edited per chart instance (Settings > Inputs, or double-click the legend)
// without rebuilding: the module is compiled once and define() runs again.
//   Type            SMA, EMA (SMA-seeded), SMMA (RMA), WMA or VWMA
//   Length, Source  the average's window and input series
//   Offset          shifts the line by bars
// Colour, width and visibility are in the Style tab. For a signal line, add a second MA (a longer
// length or another type); to shade between the two, add a Fill item to the indicator layer.
#pragma once

#include <trading/trading.hpp>

class MaStudy final : public trading::IStudy {
public:
    trading::Result<void> define(trading::StudyBuilder& b) override {
        using namespace trading;
        TRADING_TRY(b.layer_hints({"MA", "moving_average", "moving_average", false, false}));
        TRADING_TRY_ASSIGN(type, b.inputs().options("ma_type", "Type", "sma",
                                                     {{"sma", "SMA"}, {"ema", "EMA"}, {"rma", "SMMA (RMA)"}, {"wma", "WMA"}, {"vwma", "VWMA"}}));
        TRADING_TRY_ASSIGN(length, b.inputs().integer("length", "Length", 20, 1, 5000));
        TRADING_TRY_ASSIGN(source, b.inputs().source("source", "Source", "close"));
        TRADING_TRY_ASSIGN(offset, b.inputs().integer("offset", "Offset", 0, -500, 500));
        TRADING_TRY_ASSIGN(ma, b.ta().ma(type.value(), source, length));
        chart::PlotOptions o;
        o.offset = offset;
        TRADING_TRY(b.chart().plot("MA", ma, PlotStyle::Line, Color::rgb(41, 98, 255), o));
        return {};
    }
    trading::Result<void> on_bar(trading::BarContext&) override { return {}; }
};

TRADING_REGISTER_STUDY(MaStudy, "swa.ma", 1)
