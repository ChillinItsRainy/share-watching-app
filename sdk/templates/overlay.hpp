// SPDX-License-Identifier: Apache-2.0
// @NAME@: an overlay line on the price pane. Edit, then press Ctrl+B to build and hot-reload.
#pragma once

#include <trading/trading.hpp>

class @CLASS@ final : public trading::IStudy {
public:
    trading::Result<void> define(trading::StudyBuilder& b) override {
        using namespace trading;
        TRADING_TRY(b.layer_hints({"@NAME@", "moving_average", "moving_average", false, false}));
        TRADING_TRY_ASSIGN(source, b.inputs().source("source", "Source", "close"));
        TRADING_TRY_ASSIGN(length, b.inputs().integer("length", "Length", 50, 1, 5000));
        TRADING_TRY_ASSIGN(color, b.inputs().color("color", "Colour", Color::rgb(0, 150, 136)));
        TRADING_TRY_ASSIGN(line, b.ta().wma(source, length));
        TRADING_TRY(b.chart().plot("@NAME@", line, PlotStyle::Line, color));
        return {};
    }
    trading::Result<void> on_bar(trading::BarContext&) override { return {}; }
};

TRADING_REGISTER_STUDY(@CLASS@, "@ID@", 1)
