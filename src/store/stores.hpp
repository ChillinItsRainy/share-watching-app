// SPDX-License-Identifier: Apache-2.0
// swa_store: market.db (cache, rebuildable) and user.db (user data) (design §6.1, §6.2).
#pragma once

#include <QJsonObject>
#include <QString>
#include <QVariant>
#include <QVector>

#include <memory>
#include <mutex>
#include <optional>

#include "base/types.hpp"
#include "store/db.hpp"

namespace swa::store {

struct Coverage {
    Millis from{0}, to{0};  // [from, to)
    int status{0};          // 0 final, 1 provisional
    Millis fetched_at{0};
};

struct Split {
    QString date;  // YYYY-MM-DD
    double numerator{1}, denominator{1};
    double ratio() const { return denominator != 0 ? numerator / denominator : 1.0; }
};

struct Dividend {
    QString ex_date;
    double value{0}, unadjusted{0};
    QString currency, payment_date;
};

struct ExchangeRow {
    QString code, name, mic, country, currency, timezone;
    QJsonObject details;
    Millis details_fetched_at{0};
};

struct SearchFilter {
    QString exchange;  // empty = any
    QString type;      // empty = any
};

class MarketStore {
public:
    static std::unique_ptr<MarketStore> open(const QString& path, QString* error = nullptr);
    const QString& path() const { return path_; }

    // Instruments ---------------------------------------------------------
    InstrumentId upsert_instrument(const Instrument& in);
    void upsert_instruments(const QVector<Instrument>& list);
    std::optional<Instrument> instrument(InstrumentId id);
    std::optional<Instrument> find(const QString& code, const QString& exchange);
    std::optional<Instrument> find_by_isin(const QString& isin);
    // Wildcard (* ?) on code and name, or FTS5 prefix match on words. Case-insensitive.
    QVector<Instrument> search(const QString& query, int limit, const SearchFilter& filter = {});
    int instrument_count(const QString& exchange = {});
    Millis master_fetched_at(const QString& exchange);
    void set_master_fetched_at(const QString& exchange, Millis t);

    // Exchanges -----------------------------------------------------------
    void upsert_exchange(const ExchangeRow& e);
    std::optional<ExchangeRow> exchange(const QString& code);
    QVector<ExchangeRow> exchanges();

    // Bars ----------------------------------------------------------------
    // Final rows replace provisional ones; provisional rows never replace final ones.
    void write_bars(InstrumentId id, SourceInterval iv, const QVector<BarRec>& bars);
    QVector<BarRec> read_bars(InstrumentId id, SourceInterval iv, Millis from, Millis to, int limit = -1,
                              bool newest_first = false);
    std::optional<BarRec> last_bar(InstrumentId id, SourceInterval iv);
    std::optional<BarRec> first_bar(InstrumentId id, SourceInterval iv);
    // Bars from other free sources (kBarAltSource) in [from, to): first and last bar time, if any.
    std::optional<QPair<Millis, Millis>> alt_bar_span(InstrumentId id, SourceInterval iv, Millis from, Millis to);
    // Removes them (EODHD's own data has replaced that time); returns how many.
    int delete_alt_bars(InstrumentId id, SourceInterval iv, Millis from, Millis to);
    qint64 bar_count(InstrumentId id, SourceInterval iv);

    // Coverage ------------------------------------------------------------
    void add_coverage(InstrumentId id, SourceInterval iv, Millis from, Millis to, int status);
    QVector<Coverage> coverage(InstrumentId id, SourceInterval iv);  // merged, ascending
    void clear_coverage(InstrumentId id, SourceInterval iv, Millis from, Millis to);
    // EODHD's empty intraday rows: slots in which the market was open but nothing traded (design §6.4).
    void write_no_trade(InstrumentId id, SourceInterval iv, const QVector<Millis>& times);
    QVector<Millis> read_no_trade(InstrumentId id, SourceInterval iv, Millis from, Millis to);  // ascending

    // Corporate actions -----------------------------------------------------
    void write_splits(InstrumentId id, const QVector<Split>& s);
    QVector<Split> splits(InstrumentId id);
    void write_dividends(InstrumentId id, const QVector<Dividend>& d);
    QVector<Dividend> dividends(InstrumentId id);

    // Negative cache and API usage ----------------------------------------
    void negative_put(const QString& key, Millis expires_at);
    bool negative_has(const QString& key);
    void add_calls(const QString& day, qint64 calls);
    qint64 counted_calls(const QString& day);
    void set_user_sync(const QString& day, const QJsonObject& user);

    // Maintenance -----------------------------------------------------------
    struct UsageRow {
        InstrumentId id;
        QString symbol;
        qint64 bars;
    };
    QVector<UsageRow> usage();
    void purge_instrument(InstrumentId id);
    void prune(SourceInterval iv, Millis older_than);
    void optimize();
    void vacuum();
    qint64 file_size() const;

private:
    MarketStore() = default;
    std::unique_ptr<Db> db_;
    std::recursive_mutex m_;
    QString path_;
    Instrument row_to_instrument(Stmt& s);
};

// ---------------------------------------------------------------- user.db
struct WatchItem {
    qint64 id{0};
    qint64 list_id{0};
    InstrumentId instrument{0};
    QString symbol;        // CODE.EXCH
    QString display_name;  // override
    int decimals{-1};
    int position{0};
    QJsonObject config;    // alert colour thresholds etc.
};

struct Watchlist {
    qint64 id{0};
    QString name;
    int position{0};
};

struct PortfolioRow {
    qint64 id{0};
    QString name;
    QString base_currency{"GBP"};
    QString method{"fifo"};  // fifo | average
    bool include_fees{true};
    bool show_closed{false};
    bool allow_short{false};
};

struct TxnRow {
    qint64 id{0};
    qint64 portfolio_id{0};
    QString type;      // buy sell income expense deposit withdraw split
    QString subtype;   // dividend interest fee tax other
    InstrumentId instrument{0};
    QString symbol, description, ticker, isin, security_id, security_id_type, currency, exchange;
    Millis date{0};
    double units{0}, price{0}, total{0}, fee{0};
    QString fee_currency;  // legacy: the fee's currency when txn_currency is empty
    // The currency the price, total and fee are in (what was paid or received); empty = the
    // instrument currency (rows saved before this field existed).
    QString txn_currency;
    double fx_rate{kNaN};  // transaction (or cash) currency -> portfolio base, per major unit
    double amount{0};      // income/expense/deposit/withdraw (in `currency`)
    double split_ratio{kNaN};
    QString notes;
};

class UserStore {
public:
    static std::unique_ptr<UserStore> open(const QString& path, QString* error = nullptr);

    QVariant setting(const QString& key, const QVariant& fallback = {});
    void set_setting(const QString& key, const QVariant& value);

    QVector<Watchlist> watchlists();
    qint64 add_watchlist(const QString& name);
    QVector<WatchItem> watch_items(qint64 list_id);
    qint64 add_watch_item(const WatchItem& item);
    void update_watch_item(const WatchItem& item);
    void remove_watch_item(qint64 id);
    void reorder_watch_items(qint64 list_id, const QVector<qint64>& ids);

    QVector<PortfolioRow> portfolios();
    qint64 save_portfolio(const PortfolioRow& p);
    QVector<TxnRow> transactions(qint64 portfolio_id);
    qint64 save_transaction(const TxnRow& t);  // the id, or 0 when it could not be saved
    void delete_transaction(qint64 id);

    // A chart window's saved setup (chart settings and layers) per symbol; symbol "" is the default.
    std::optional<QJsonObject> layout_template(const QString& symbol);
    void save_layout_template(const QString& symbol, const QJsonObject& setup);
    void delete_layout_template(const QString& symbol);

    bool is_trusted(const QString& path, const QString& sha256);
    void trust(const QString& path, const QString& sha256);

    void save_workspace(const QString& name, const QJsonObject& ws);
    std::optional<QJsonObject> workspace(const QString& name);
    QStringList workspace_names();

    void register_script(const QString& id, const QString& dir);
    QVector<QPair<QString, QString>> scripts();
    void unregister_script(const QString& id);

private:
    UserStore() = default;
    std::unique_ptr<Db> db_;
    std::recursive_mutex m_;
};

QString iso_day(Millis utc_ms);  // YYYY-MM-DD (UTC)

}  // namespace swa::store
