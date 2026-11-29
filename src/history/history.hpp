// SPDX-License-Identifier: Apache-2.0
// swa_history: read-through history service over the store (coverage, interval derivation,
// adjustments, live merging), the live 1-minute bar builder, quote snapshots and the
// EODHD-shaped LocalApi (design §5.6, §6.3–6.6, §16).
#pragma once

#include <atomic>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <QSet>
#include <QTimer>

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>

#include <trading/data/market_data.hpp>
#include <trading/time/session.hpp>

#include "base/types.hpp"
#include "hub/hub.hpp"
#include "market/market.hpp"

namespace swa::store {
class MarketStore;
struct Coverage;
}  // namespace swa::store

namespace swa::history {

// ---------------------------------------------------------------- pure helpers (unit-tested)
struct Range {
    Millis from{0}, to{0};
    friend bool operator==(const Range&, const Range&) = default;
};
// [from, to) minus the union of `covered`.
QVector<Range> subtract(Range want, QVector<Range> covered);
QVector<Range> split_range(Range r, qint64 max_len);

// Session-anchored intraday aggregation; bars outside every segment are dropped.
QVector<BarRec> aggregate_intraday(const QVector<BarRec>& src, int minutes, const trading::time::SessionCalendar& cal,
                                   bool clock_aligned, const trading::time::TimeZone* zone);
// ISO-week (Mon–Sun) or calendar-month aggregation of daily bars in exchange time.
QVector<BarRec> aggregate_calendar(const QVector<BarRec>& daily, bool weekly, const trading::time::TimeZone* zone);
QVector<BarRec> filter_session(const QVector<BarRec>& src, const trading::time::SessionCalendar& cal);
// Trading time (ms) in [from, to) by the session calendar (0 while the market is closed).
Millis trading_time_between(const trading::time::SessionCalendar& cal, Millis from, Millis to);
void apply_splits(QVector<BarRec>& bars, const QVector<QPair<Millis, double>>& splits);  // (effective time, ratio)
void apply_dividend_adjustment(QVector<BarRec>& bars);

enum class SourceChoice { M1, M5, H1, D1, None };
// Design §6.4 source selection for an interval and lookback.
// `unavailable`: bit (1 << SourceInterval) set for each resolution EODHD has no data for on this symbol
// (e.g. Euronext Brussels shares have no 1-minute data). The choice then falls back along
// 1m -> 5m -> 1h -> 1d; when the chart must show coarser bars than its interval, `notice` says so.
SourceInterval choose_source(Interval iv, qint64 range_days, bool intraday_available, bool& clock_aligned, QString& notice,
                             int unavailable = 0);
inline int source_bit(SourceInterval s) { return 1 << int(s); }
qint64 default_lookback_days(Interval iv);

// ---------------------------------------------------------------- conversion hook
// Converts bars in place from the instrument's quoted currency to `target`; returns false and
// sets `notice` when rates are missing (affected bars are removed, never assumed 1.0).
using Converter = std::function<bool(const Instrument& in, const QString& target, bool intraday, QVector<BarRec>& bars,
                                     QString& notice)>;
using LiveRate = std::function<double(const QString& from_ccy, const QString& to_ccy)>;

// ---------------------------------------------------------------- HistoryService
class HistoryService : public QObject {
    Q_OBJECT
public:
    HistoryService(store::MarketStore& store, market::MarketCalendar& cal, market::InstrumentMaster& master,
                   hub::DataHub& hub, QObject* parent = nullptr);
    ~HistoryService() override;

    void set_provider(market::IHistoryProvider* p);
    market::IHistoryProvider* provider() const { return provider_; }
    void set_intraday_available(bool on) { intraday_available_ = on; }
    bool intraday_available() const { return intraday_available_; }
    void set_converter(Converter c, LiveRate r);
    // Called (from a worker thread) when an open intraday series has a gap in its recent past that
    // EODHD has not published yet: another source may fill [from, to) with 1-minute bars.
    using GapFiller = std::function<void(const Instrument& in, Millis from, Millis to)>;
    void set_gap_filler(GapFiller f) { gap_filler_ = std::move(f); }
    // Free sources come before EODHD calls: from this time on (0 = none) an intraday 1-minute range is
    // asked of the gap filler instead of EODHD. Called from worker threads.
    using FreeWindow = std::function<Millis(const Instrument& in, Millis now)>;
    void set_free_window(FreeWindow f) { free_window_ = std::move(f); }
    // Rebuilds the open series of an instrument from the store (new bars arrived), without fetching.
    void rebuild_instrument(InstrumentId id);
    // Loads the open series of an instrument again (fetching what is missing).
    void reload_instrument(InstrumentId id);
    // EODHD publishes a day's intraday bars hours after it ends (crypto: the previous UTC day is complete
    // by the morning; shares: 2-3 hours after the close). Before the returned time its 1-minute data is
    // taken as published: the start of the UTC day, from 02:00 UTC.
    static Millis eodhd_published_until(Millis now);

    // Opens (or keeps open) a series: returns the current snapshot (possibly empty) and loads
    // the default lookback in the background. Thread-safe.
    BarSeriesPtr open(const SeriesKey& key);
    BarSeriesPtr snapshot(const SeriesKey& key) const;
    void close(const SeriesKey& key);
    void extend_back(const SeriesKey& key);
    void reload(const SeriesKey& key);
    BarSeries::SessionSoFar session_so_far(InstrumentId id) const;
    // Rebuilds every open series of an exchange (its trading calendar changed).
    void reload_exchange(const QString& exchange);
    // Synchronous read of a fully-built series from the store only (no network); worker threads.
    BarSeriesPtr build_now(const SeriesKey& key, Millis from);

    // Chart-interval live events for the NTF provider. Sink runs on the hub publisher's thread.
    using LiveSink = std::function<void(const trading::data::DataEvent&)>;
    int subscribe_live(const SeriesKey& key, LiveSink sink);
    void unsubscribe_live(int id);
    QSet<InstrumentId> open_instruments() const;

    static trading::data::Bar to_ntf(const BarRec& b, bool confirmed);

Q_SIGNALS:
    void series_updated(swa::SeriesKey key, bool revised);  // queued to the GUI thread
    void series_live(swa::SeriesKey key);
    void fetch_failed(swa::SeriesKey key, QString message);

private:
    struct Entry {
        SeriesKey key;
        Millis from{0};
        int refs{0};
        BarSeriesPtr snap;
        bool loading{false};
        bool reload_pending{false};
        Millis last_refresh{0};
        // Live merging state.
        Millis history_cutoff{0};
        QVector<BarRec> live_bars;  // chart-interval live bars (provisional), ascending
        bool live_merge_last{false};
        QMap<Millis, BarRec> bucket_minutes;  // live 1-minute bars of the current bucket
        BarRec bucket_base;                   // history part of the current bucket
        bool bucket_base_valid{false};
    };
    void schedule_load(const SeriesKey& key, int priority);
    void load(const SeriesKey& key, int priority);
    // Where the series' recent gap starts (0 = none worth asking the free sources about).
    Millis recent_gap_start(const Instrument& in, const BarSeriesPtr& s);
    GapFiller gap_filler_;
    FreeWindow free_window_;
    // Free sources' bars on days EODHD has published are replaced by EODHD's own (sources differ slightly).
    // Returns the time up to which EODHD was asked (0 = no request).
    Millis backfill_from_eodhd(const SeriesKey& key, const Instrument& in, int priority);
    // Up to here (a UTC day boundary) EODHD's data has replaced the free sources' bars; 0 = not yet.
    Millis eodhd_backfilled_until(const Instrument& in, Millis now);
    QHash<InstrumentId, Millis> backfill_tried_;  // last attempt per instrument (guarded by m_)
    // Background loads and rebuilds still running: the destructor waits for them (they use `this`).
    std::atomic<int> active_{0};
    template <class F>
    void run_async(F f);
    BarSeriesPtr build(const SeriesKey& key, Millis from, const Instrument& in, QString* notice_out);
    // Resolutions EODHD returned nothing for on this symbol (source_bit mask, remembered 30 days).
    int unavailable_sources(const Instrument& in);
    void on_live_bar(const hub::LiveBar& lb);
    void publish_snapshot(const SeriesKey& key, BarSeriesPtr s, bool revised);
    void refresh_tick();
    void ensure_live_sub(InstrumentId id);

    store::MarketStore& store_;
    market::MarketCalendar& cal_;
    market::InstrumentMaster& master_;
    hub::DataHub& hub_;
    market::IHistoryProvider* provider_{nullptr};
    bool intraday_available_{true};
    Converter converter_;
    LiveRate live_rate_;
    mutable std::recursive_mutex m_;
    QHash<QString, Entry> entries_;  // by key.str()
    std::map<int, std::pair<SeriesKey, LiveSink>> live_sinks_;
    int next_sink_{1};
    std::map<InstrumentId, hub::Subscription> live_subs_;
    QHash<InstrumentId, Instrument> instruments_;
    QHash<InstrumentId, QSet<QString>> splits_fetched_;
    mutable std::mutex session_m_;
    QHash<InstrumentId, BarSeries::SessionSoFar> session_;
    QTimer refresh_;
    std::atomic<quint64> revision_{1};
};

// ---------------------------------------------------------------- live bar builder (design §5.6)
// Builds provisional 1-minute bars from trades, publishes LiveBarTopic and writes completed
// minutes to the store as provisional rows ("distribution to the historical store").
class LiveBarBuilder : public QObject {
    Q_OBJECT
public:
    LiveBarBuilder(hub::DataHub& hub, store::MarketStore& store, QObject* parent = nullptr);
    void track(InstrumentId id);
    void untrack(InstrumentId id);

private:
    void on_trade(const hub::TradeEvent& e);
    hub::DataHub& hub_;
    store::MarketStore& store_;
    std::mutex m_;
    std::map<InstrumentId, hub::Subscription> subs_;
    QHash<InstrumentId, BarRec> current_;
};

// Builds 1-minute bars from EODHD's Live (Delayed) snapshots (design §5.4). A snapshot holds the
// session's open, high, low and volume so far and the latest delayed price with its time, refreshed
// about once a minute. Between two snapshots of a session: open = the earlier price, close = the
// later one, high / low take any new session extreme, volume = the change in session volume
// (none for crypto, whose volume is a rolling 24 hours). The first snapshot of a session gives a
// full bar only within 2 minutes of the open (else a single price). Bars are provisional and
// delayed, written to the store (EODHD's history replaces them) and published like live minutes,
// with the session snapshot itself (today's daily bar, and what a gap can still say).
class DelayedBarBuilder : public QObject {
    Q_OBJECT
public:
    struct Snapshot {
        Millis time{0};
        double open{kNaN}, high{kNaN}, low{kNaN}, close{kNaN}, volume{kNaN};
    };
    DelayedBarBuilder(hub::DataHub& hub, store::MarketStore& store, market::MarketCalendar& calendar, QObject* parent = nullptr);
    // The minute bar made from this snapshot, if any (also stored and published). With make_bars
    // false only the session snapshot is published (a streamed symbol's gap: the stream makes bars).
    std::optional<BarRec> add(InstrumentId id, const QString& exchange, const Snapshot& s, bool make_bars = true);

private:
    hub::DataHub& hub_;
    store::MarketStore& store_;
    market::MarketCalendar& cal_;
    std::mutex m_;
    QHash<InstrumentId, Snapshot> prev_;
    QHash<InstrumentId, BarRec> cur_;
};

// ---------------------------------------------------------------- quotes for panels
class QuoteService : public QObject {
    Q_OBJECT
public:
    QuoteService(hub::DataHub& hub, HistoryService& history, market::MarketCalendar& cal, QObject* parent = nullptr);
    // Starts maintaining snapshots for an instrument (refcounted). Snapshots are published on SnapshotTopic.
    void watch(const Instrument& in);
    void unwatch(InstrumentId id);
    // Delayed REST quote (EODHD /real-time) for an instrument outside the live allocation.
    void apply_delayed(InstrumentId id, double open, double high, double low, double last, double volume,
                       double previous_close, Millis time, int delay_minutes);
    std::optional<hub::QuoteSnapshot> snapshot(InstrumentId id) const;

private:
    struct W {
        Instrument in;
        int refs{0};
        hub::QuoteSnapshot snap;
        hub::Subscription trade;
        SeriesKey daily;
    };
    void refresh_from_daily(InstrumentId id);
    void publish(InstrumentId id);
    hub::DataHub& hub_;
    HistoryService& history_;
    market::MarketCalendar& cal_;
    std::map<InstrumentId, W> w_;
};

// ---------------------------------------------------------------- LocalApi (design §6.6)
class LocalApi {
public:
    LocalApi(store::MarketStore& store, market::MarketCalendar& cal, market::InstrumentMaster& master)
        : store_(store), cal_(cal), master_(master) {}
    QJsonArray eod(const QString& symbol, const QDate& from, const QDate& to, QChar period = 'd') const;
    QJsonArray intraday(const QString& symbol, const QString& interval, qint64 from_s, qint64 to_s) const;
    QJsonObject real_time(const QString& symbol) const;
    QJsonArray exchange_symbol_list(const QString& exchange) const;
    QJsonArray search(const QString& query, int limit = 15) const;
    QJsonArray splits(const QString& symbol, const QDate& from, const QDate& to) const;
    QJsonArray div(const QString& symbol, const QDate& from, const QDate& to) const;
    QJsonObject coverage(const QString& symbol) const;

private:
    std::optional<Instrument> find(const QString& symbol) const;
    store::MarketStore& store_;
    market::MarketCalendar& cal_;
    market::InstrumentMaster& master_;
};

}  // namespace swa::history
