// SPDX-License-Identifier: Apache-2.0
// swa_market: provider interfaces, exchange calendars, instrument master/search, quote snapshots.
#pragma once

#include <QHash>
#include <QJsonObject>
#include <QSet>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QVector>

#include <functional>
#include <memory>
#include <mutex>
#include <optional>

#include <trading/data/market_data.hpp>
#include <trading/time/session.hpp>

#include "base/types.hpp"
#include "hub/hub.hpp"

namespace swa::store {
class MarketStore;
}

namespace swa::market {

// ---------------------------------------------------------------- provider interfaces (design §5.7)
struct FetchResult {
    QVector<BarRec> bars;
    QString error;
    int status{200};
};

class IHistoryProvider {
public:
    virtual ~IHistoryProvider() = default;
    virtual QString id() const = 0;  // "eodhd" | "demo"
    virtual bool available() const = 0;
    virtual bool supports(SourceInterval iv) const = 0;
    virtual int max_range_days(SourceInterval iv) const = 0;
    // Fetches [from, to). The callback may run on any thread.
    virtual void fetch(const Instrument& in, SourceInterval iv, Millis from, Millis to, int priority,
                       std::function<void(FetchResult)> done) = 0;
    virtual void fetch_splits(const Instrument& in, std::function<void(QVector<QPair<QString, double>>)> done) = 0;
};

class ISymbolProvider {
public:
    virtual ~ISymbolProvider() = default;
    virtual bool available() const = 0;
    virtual void search(const QString& q, int limit, std::function<void(QVector<Instrument>)> done) = 0;
    virtual void exchange_symbols(const QString& exchange, std::function<void(QVector<Instrument>)> done) = 0;
};

// Live demand sink implemented by the EODHD live stack and by the demo feed.
class ILiveProvider {
public:
    virtual ~ILiveProvider() = default;
    virtual void set_demands(const QVector<QPair<Instrument, int>>& instruments, const QVector<QPair<QString, int>>& fx_pairs) = 0;
    // Symbols whose charts have a gap EODHD has not published, with the smallest chart interval in
    // minutes: a delayed snapshot of the session so far once per bar (design §5.4).
    virtual void set_gap_fill(const QVector<QPair<Instrument, int>>& instruments) { (void)instruments; }
};

// ---------------------------------------------------------------- calendars
struct ExchangeSessions {
    QString timezone{"UTC"};
    trading::time::SessionSpec regular;
    trading::time::SessionSpec extended;
    bool all_day{false};
    // False where the sessions are a placeholder (indices, money market, commodities, an exchange
    // with no details yet): the app then never claims the market is open or closed.
    bool hours_known{true};
};

class MarketCalendar {
public:
    MarketCalendar(store::MarketStore& store, QString tzdata_dir);
    ExchangeSessions sessions(const QString& exchange) const;
    std::shared_ptr<const trading::time::TimeZone> zone(const QString& name) const;
    trading::time::SessionCalendar calendar(const QString& exchange, SessionMode mode) const;
    // When the market actually trades, for "market closed" badges, gaps in the data and silent
    // streams. Same as calendar() except: FOREX trades Sunday 22:00 to Friday 22:00 UTC (its bars
    // keep UTC days, so calendar() lists it as always open), and it is invalid where the trading
    // hours are not known (ExchangeSessions::hours_known).
    trading::time::SessionCalendar open_calendar(const QString& exchange, SessionMode mode = SessionMode::Regular) const;
    // Whether the market is open at t; nullopt where the trading hours are not known.
    std::optional<bool> is_open(const QString& exchange, Millis t, SessionMode mode = SessionMode::Regular) const;
    // Daily bar time: the trading date's regular-session open in exchange time, as UTC (design §6.2).
    Millis daily_bar_time(const QString& exchange, const QDate& date) const;
    QDate trading_date(const QString& exchange, Millis t) const;
    trading::data::SymbolInfo symbol_info(const Instrument& in) const;
    const trading::time::TzDatabase& tzdb() const { return tzdb_; }
    void invalidate(const QString& exchange);
    // Exchange details (the normalised form ExchangeDetailsLoader stores, design §6.4) -> sessions:
    // regular hours with any lunch break, pre-market and after-hours (extended session), working days,
    // holidays and early closes. Missing parts keep the built-in values.
    static ExchangeSessions from_details(const QString& exchange, const QJsonObject& details);
    // Called (from any thread) for an exchange whose details are missing or over 30 days old, at most
    // once per exchange and session; the app fetches them and calls invalidate().
    void set_details_wanted(std::function<void(const QString& exchange)> f) { details_wanted_ = std::move(f); }
    // Built-in only: forex and crypto, and placeholders whose hours EODHD does not publish.
    static bool builtin_only(const QString& exchange);

private:
    store::MarketStore& store_;
    trading::time::TzDatabase tzdb_;
    mutable std::mutex m_;
    mutable QHash<QString, ExchangeSessions> cache_;
    mutable QSet<QString> asked_;
    std::function<void(const QString&)> details_wanted_;
};

ExchangeSessions builtin_sessions(const QString& exchange);

// ---------------------------------------------------------------- instrument master and search
class InstrumentMaster : public QObject {
    Q_OBJECT
public:
    InstrumentMaster(store::MarketStore& store, QString aliases_json_path, QObject* parent = nullptr);
    void set_symbol_provider(ISymbolProvider* p) { provider_ = p; }

    // Applies the versioned suffix-alias table (VWRL.L -> VWRL.LSE). Unknown suffixes stay literal.
    QString normalise(const QString& user_symbol) const;
    std::optional<Instrument> resolve(const QString& user_symbol);
    std::optional<Instrument> by_id(InstrumentId id);
    InstrumentId ensure(const Instrument& in);
    // Local search (wildcards, FTS5 prefix). Remote fallback when fewer than 5 local results.
    // `done` runs on the GUI thread; it may be called twice (local, then merged remote results).
    void search(const QString& query, int limit, const QString& exchange_filter, const QString& type_filter,
                std::function<void(QVector<Instrument>, bool final)> done);
    void ensure_exchange_master(const QString& exchange);
    QHash<QString, QString> aliases() const { return aliases_; }

Q_SIGNALS:
    void master_updated(QString exchange);

private:
    store::MarketStore& store_;
    ISymbolProvider* provider_{nullptr};
    QHash<QString, QString> aliases_;
    QSet<QString> fetching_;
};

bool valid_isin(const QString& isin);  // ISO 6166 check digit
bool valid_sedol(const QString& s);
bool valid_cusip(const QString& s);

}  // namespace swa::market
