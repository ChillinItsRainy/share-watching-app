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
    quint16 status{0};  // kBar* bits; 0 = final
    bool has_volume() const { return std::isfinite(v); }
};

// BarRec::status bits (design §6.4).
constexpr quint16 kBarProvisional = 1;  // may still change (recent, or built from the live feed)
constexpr quint16 kBarNoTrade = 2;      // EODHD's empty row: market open, nothing traded (no prices; never a chart bar)
constexpr quint16 kBarKagiYang = 4;     // Kagi transform: a yang (thick) segment
constexpr quint16 kBarMissing = 8;      // placeholder: market open, but no data from EODHD
constexpr quint16 kBarPending = 16;     // placeholder: market open, not yet published by EODHD
constexpr quint16 kBarAuction = 32;     // closing auction, stamped just after the regular close
constexpr quint16 kBarExtended = 64;    // pre-market or after-hours
constexpr quint16 kBarIncomplete = 128; // built from fewer source bars than the market was open for
constexpr quint16 kBarDelayed = 256;    // built from EODHD's Live (Delayed) snapshots, 15-20 min behind for stocks
constexpr quint16 kBarAltSource = 512;  // filled from another free source (Data sources) until EODHD publishes its own
constexpr int kBarAltSourceShift = 10;  // bits 10-12: which source (SourceInfo::index, 1..7)
inline int alt_source_index(quint16 status) { return (status & kBarAltSource) ? (status >> kBarAltSourceShift) & 0x7 : 0; }
inline quint16 alt_source_status(int index) { return quint16(kBarAltSource | ((index & 0x7) << kBarAltSourceShift)); }
// Display name of an alternative source by its index (e.g. "Kraken"); empty if unknown.
QString alt_source_name(int index);
inline bool is_placeholder(const BarRec& b) { return (b.status & (kBarMissing | kBarPending)) != 0; }
inline bool is_provisional(const BarRec& b) { return (b.status & kBarProvisional) != 0; }
// The last bar with prices, skipping placeholders (nth = 1 gives the one before it); nullptr if none.
inline const BarRec* last_real(const QVector<BarRec>& bars, int nth = 0) {
    for (int i = bars.size() - 1; i >= 0; --i)
        if (!is_placeholder(bars[i]) && nth-- == 0) return &bars[i];
    return nullptr;
}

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
    int outside_hours{0};                    // source bars outside trading hours, not shown
    // The latest Live (Delayed) snapshot of the session so far, for what a gap can still say.
    struct SessionSoFar {
        bool valid{false};
        double open{kNaN}, high{kNaN}, low{kNaN}, last{kNaN};
        Millis time{0};  // the snapshot's quote time
    } session_so_far;
    int missing_slots{0}, pending_slots{0};  // placeholders among `bars`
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
