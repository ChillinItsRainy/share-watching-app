// SPDX-License-Identifier: Apache-2.0
// Umbrella header of the Native C++ Trading Framework (NTF). Study authors include this file.
#pragma once

#include "trading/alerts/alerts.hpp"
#include "trading/chart/chart.hpp"
#include "trading/core/color.hpp"
#include "trading/core/ids.hpp"
#include "trading/core/json.hpp"
#include "trading/core/result.hpp"
#include "trading/core/value.hpp"
#include "trading/data/market_data.hpp"
#include "trading/inputs/inputs.hpp"
#include "trading/runtime/state.hpp"
#include "trading/runtime/study.hpp"
#include "trading/series/ops.hpp"
#include "trading/series/series.hpp"
#include "trading/ta/ta.hpp"
#include "trading/time/session.hpp"
#include "trading/time/timeframe.hpp"
#include "trading/time/tz.hpp"

namespace trading {
using chart::LineStyle;
using data::SessionSelection;
}  // namespace trading
