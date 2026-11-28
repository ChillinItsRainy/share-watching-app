// SPDX-License-Identifier: Apache-2.0
// @NAME@: a blank indicator. define() declares inputs, series and outputs; on_bar() runs per bar.
#pragma once

#include <trading/trading.hpp>

class @CLASS@ final : public trading::IStudy {
public:
    trading::Result<void> define(trading::StudyBuilder& b) override {
        using namespace trading;
        TRADING_TRY(b.layer_hints({"@NAME@", "other", "other", false, false}));
        TRADING_TRY(b.chart().plot("Close", b.market().close(), PlotStyle::Line, colors::blue));
        return {};
    }
    trading::Result<void> on_bar(trading::BarContext&) override { return {}; }
};

TRADING_REGISTER_STUDY(@CLASS@, "@ID@", 1)
