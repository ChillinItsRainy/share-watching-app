// SPDX-License-Identifier: Apache-2.0
// NTF ta: technical analysis functions (NTF spec §9.3). Pinned semantics are documented per
// function in docs/api/ta.md and tested by the golden vectors in framework/tests.
#pragma once

#include <cstdint>

#include "trading/core/result.hpp"
#include "trading/series/ops.hpp"
#include "trading/series/series.hpp"
#include "trading/time/session.hpp"

namespace trading::ta {

// Standard: no losses gives 100 (the usual convention in commercial apps); Neutral: no movement gives 50.
enum class RsiZeroPolicy : std::uint8_t { Standard, Neutral };

struct BandsResult {
    Series<double> basis, upper, lower;
};
struct MacdResult {
    Series<double> line, signal, histogram;
};
struct VwapResult {
    Series<double> vwap;   // volume-weighted average price since the anchor
    Series<double> stdev;  // volume-weighted standard deviation since the anchor
};

// Session anchor for session_vwap: accumulators reset at the start of each session segment of
// the calendar; bars whose open lies outside every segment produce missing.
struct SessionAnchor {
    time::SessionCalendar calendar;
};

// Moving averages and smoothers ----------------------------------------------------------
// sma: StrictWindow; first valid at bar n-1.
Result<Series<double>> sma(const Series<double>& source, std::int64_t length);
// ema: alpha = 2/(n+1); seeded with the SMA of the first n consecutive valid inputs; afterwards
// PauseAndEmitMissing on missing input.
Result<Series<double>> ema(const Series<double>& source, std::int64_t length);
// rma: Wilder smoothing alpha = 1/n; seed and missing policy as ema.
Result<Series<double>> rma(const Series<double>& source, std::int64_t length);
// wma: weights 1..n oldest to newest; StrictWindow.
Result<Series<double>> wma(const Series<double>& source, std::int64_t length);
// vwma: sma(source * volume, n) / sma(volume, n); StrictWindow (missing volume -> missing).
Result<Series<double>> vwma(const Series<double>& source, const Series<double>& volume, std::int64_t length);

// Statistics ------------------------------------------------------------------------------
// Population (biased) standard deviation over the window; StrictWindow.
Result<Series<double>> stdev(const Series<double>& source, std::int64_t length);
// Extremes skip missing values; missing when the whole window is missing. Valid from bar n-1.
Result<Series<double>> highest(const Series<double>& source, std::int64_t length);
Result<Series<double>> lowest(const Series<double>& source, std::int64_t length);

// Volatility ------------------------------------------------------------------------------
// true_range: max(h-l, |h-c[1]|, |l-c[1]|); first bar h-l.
Series<double> true_range(const Series<double>& high, const Series<double>& low, const Series<double>& close);
// atr: rma(true_range, n).
Result<Series<double>> atr(const Series<double>& high, const Series<double>& low, const Series<double>& close,
                           std::int64_t length);
Result<BandsResult> bbands(const Series<double>& source, std::int64_t length, double multiplier);

// Momentum --------------------------------------------------------------------------------
// rsi: Wilder averages of gains/losses; first valid at bar n. avg_loss == 0 -> 100 (default).
Result<Series<double>> rsi(const Series<double>& source, std::int64_t length,
                           RsiZeroPolicy policy = RsiZeroPolicy::Standard);
Result<MacdResult> macd(const Series<double>& source, std::int64_t fast, std::int64_t slow, std::int64_t signal);
Result<Series<double>> mom(const Series<double>& source, std::int64_t length);

// Volume ----------------------------------------------------------------------------------
// vwap: cumulative sum(source*vol)/sum(vol); accumulators reset before the first bar where
// reset is true. Missing volume is skipped; zero cumulative volume yields missing.
Series<double> vwap(const Series<double>& source, const Series<double>& volume, const Series<bool>& reset);
// session_vwap: reset at each session segment start of the anchor's calendar (needs the
// runtime's bar times). Bars outside the anchored session are missing.
Result<Series<double>> session_vwap(const Series<double>& source, const Series<double>& volume,
                                    const SessionAnchor& anchor);
Result<VwapResult> session_vwap_bands(const Series<double>& source, const Series<double>& volume,
                                      const SessionAnchor& anchor);

}  // namespace trading::ta

namespace trading::signals {

// current a > b and previous a <= b; missing when any of the four values is missing.
Series<bool> cross_above(const Series<double>& a, const Series<double>& b);
Series<bool> cross_below(const Series<double>& a, const Series<double>& b);
Series<bool> cross_above(const Series<double>& a, double level);
Series<bool> cross_below(const Series<double>& a, double level);
Series<bool> cross(const Series<double>& a, const Series<double>& b);
inline Series<bool> crossover(const Series<double>& a, const Series<double>& b) { return cross_above(a, b); }
inline Series<bool> crossunder(const Series<double>& a, const Series<double>& b) { return cross_below(a, b); }
Result<Series<bool>> rising(const Series<double>& source, std::int64_t bars = 1);
Result<Series<bool>> falling(const Series<double>& source, std::int64_t bars = 1);
// cond && !cond[1]; missing previous value -> missing.
Series<bool> edge_trigger(const Series<bool>& cond);
inline Series<bool> and_(const Series<bool>& a, const Series<bool>& b) { return a && b; }
inline Series<bool> or_(const Series<bool>& a, const Series<bool>& b) { return a || b; }
inline Series<bool> not_(const Series<bool>& a) { return !a; }

}  // namespace trading::signals
