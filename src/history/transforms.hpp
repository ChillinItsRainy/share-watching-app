// SPDX-License-Identifier: Apache-2.0
// Synthetic chart transforms (NTF §9.13; design §11.1): Heikin Ashi (time-aligned), Renko and
// Kagi (not time-aligned: one output bar per brick/segment, timed at its completion).
#pragma once

#include <QVector>

#include "base/types.hpp"

namespace swa::history {

QVector<BarRec> heikin_ashi(const QVector<BarRec>& bars);

struct RenkoOptions {
    double box{0};          // fixed box size; 0 = ATR-based
    int atr_length{14};
    bool use_high_low{false};
};
// Each output bar is a brick: o/c are the brick bounds, h/l the extremes reached while forming,
// t = time the brick started forming, t_end = completion time; v = summed constituent volume.
QVector<BarRec> renko(const QVector<BarRec>& bars, const RenkoOptions& opt, double* box_used = nullptr);

struct KagiOptions {
    double reversal{0};       // fixed reversal amount; 0 = percent
    double reversal_pct{4.0};
};
// Each output bar is a Kagi segment from o to c; status bit 2 (value 4) marks a yang (thick) line.
QVector<BarRec> kagi(const QVector<BarRec>& bars, const KagiOptions& opt);

double atr_of(const QVector<BarRec>& bars, int length);

}  // namespace swa::history
