// SPDX-License-Identifier: Apache-2.0
// Shared value types for the Share Watching App.
#pragma once

#include <QDateTime>
#include <QHash>
#include <QMetaType>
#include <QString>
#include <QVector>

#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <vector>

namespace swa {

using InstrumentId = qint64;  // local integer key (instrument.id)
using Millis = qint64;        // UTC epoch milliseconds

inline constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

// Chart intervals (design §9.2).
enum class Interval : std::uint8_t { M1, M2, M3, M5, M10, M15, M30, M45, H1, H2, H3, H4, D1, W1, MN1 };

QString interval_name(Interval i);          // "1m", ..., "1D", "1W", "1M"
std::optional<Interval> interval_from(const QString& s);
int interval_minutes(Interval i);           // intraday only; D1 = 1440, W1/MN1 = 0
bool interval_intraday(Interval i);
qint64 interval_nominal_ms(Interval i);
QVector<Interval> all_intervals();

// EODHD source intervals.
enum class SourceInterval : std::uint8_t { M1, M5, H1, D1 };
QString source_name(SourceInterval s);  // "1m","5m","1h","1d"
int source_minutes(SourceInterval s);

enum class SessionMode : std::uint8_t { Regular, Extended };
enum class AdjustMode : std::uint8_t { Raw, Split, SplitDividend };
enum class CurrencyMode : std::uint8_t { Actual, Base };

struct Instrument {
    InstrumentId id{0};
    QString code;       // exchange-native code, e.g. "VWRL"
    QString exchange;   // EODHD exchange code, e.g. "LSE"
    QString name;
    QString type;       // "Common Stock", "ETF", "Currency", "Crypto", ...
    QString country;
    QString currency;   // as quoted (may be a minor unit, e.g. GBX)
    QString isin;
    QString figi;
    QString cusip;
    bool synthetic{false};  // demo-mode instrument
    QString symbol() const { return code + "." + exchange; }  // EODHD REST symbol
    bool valid() const { return id != 0; }
};

// One stored bar (store row / chart bar). Volume NaN = missing, never 0.
struct BarRec {
    Millis t{0};       // bar open, UTC ms
    Millis t_end{0};   // exclusive end
    double o{0}, h{0}, l{0}, c{0};
    double v{kNaN};
    double adj_c{kNaN};
    quint8 status{0};  // 0 final, 1 provisional
    bool has_volume() const { return std::isfinite(v); }
};

struct BarSeries {
    InstrumentId instrument{0};
    Interval interval{Interval::D1};
    SessionMode session{SessionMode::Regular};
    AdjustMode adjust{AdjustMode::Raw};
    QString fx;                  // empty = actual quoted currency; else converted to this currency
    QVector<BarRec> bars;        // history (shared, immutable once published)
    QVector<BarRec> tail;        // live provisional bars after history
    bool replace_last{false};    // tail[0] supersedes the last history bar
    int count() const { return bars.size() - (replace_last && !bars.isEmpty() ? 1 : 0) + tail.size(); }
    const BarRec& at(int i) const {
        const int h = bars.size() - (replace_last && !bars.isEmpty() ? 1 : 0);
        return i < h ? bars[i] : tail[i - h];
    }
    bool empty() const { return count() == 0; }
    QVector<QPair<Millis, Millis>> pending;  // ranges being fetched
    bool clock_aligned{false};               // built from clock-aligned 1h bars (P25)
    bool start_of_history{false};
    bool synthetic{false};
    QString source;                          // "1m", "5m", "1h", "1d"
    QString notice;                          // e.g. "not available at this resolution for this range"
    quint64 revision{0};
};
using BarSeriesPtr = std::shared_ptr<const BarSeries>;

struct SeriesKey {
    InstrumentId instrument{0};
    Interval interval{Interval::D1};
    SessionMode session{SessionMode::Regular};
    AdjustMode adjust{AdjustMode::Raw};
    QString fx;  // target currency for base-currency mode; empty = actual
    friend bool operator==(const SeriesKey&, const SeriesKey&) = default;
    QString str() const;
};
inline size_t qHash(const SeriesKey& k, size_t seed = 0) {
    return ::qHash(k.str(), seed);
}

QString format_price(double v, int decimals);
int auto_decimals(double price);

}  // namespace swa

Q_DECLARE_METATYPE(swa::Interval)
Q_DECLARE_METATYPE(swa::SeriesKey)
