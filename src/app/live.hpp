// SPDX-License-Identifier: Apache-2.0
// swa_app: provider adapters and live-demand coordination (composition layer).
#pragma once

#include <QHash>
#include <QObject>
#include <QSet>
#include <QTimer>

#include "eodhd/eodhd.hpp"
#include "history/history.hpp"
#include "hub/hub.hpp"
#include "market/market.hpp"
#include "store/stores.hpp"

namespace swa::app {

class EodhdHistoryProvider final : public market::IHistoryProvider {
public:
    EodhdHistoryProvider(eodhd::EodhdClient& client, market::MarketCalendar& cal) : client_(client), cal_(cal) {}
    QString id() const override { return "eodhd"; }
    bool available() const override { return client_.planner().has_key(); }
    bool supports(SourceInterval) const override { return true; }
    int max_range_days(SourceInterval iv) const override { return eodhd::EodhdClient::max_range_days(iv); }
    void fetch(const Instrument& in, SourceInterval iv, Millis from, Millis to, int priority,
               std::function<void(market::FetchResult)> done) override;
    void fetch_splits(const Instrument& in, std::function<void(QVector<QPair<QString, double>>)> done) override;

private:
    eodhd::EodhdClient& client_;
    market::MarketCalendar& cal_;
};

class EodhdSymbolProvider final : public market::ISymbolProvider {
public:
    explicit EodhdSymbolProvider(eodhd::EodhdClient& client) : client_(client) {}
    bool available() const override { return client_.planner().has_key(); }
    void search(const QString& q, int limit, std::function<void(QVector<Instrument>)> done) override;
    void exchange_symbols(const QString& exchange, std::function<void(QVector<Instrument>)> done) override;

private:
    eodhd::EodhdClient& client_;
};

// WebSocket slots for the highest-priority demands; the rest are polled through /real-time.
// Without real-time streaming on the account every demand is polled; without delayed quotes
// nothing is polled either (prices then come from stored bars only).
class EodhdLiveProvider final : public QObject, public market::ILiveProvider {
    Q_OBJECT
public:
    // With a calendar, streamed symbols that deliver nothing while their market is open fall
    // back to polling (an authorised stream may still carry only some symbols, as with test keys).
    EodhdLiveProvider(hub::DataHub& hub, eodhd::EodhdClient& client, history::QuoteService& quotes,
                      market::MarketCalendar* cal = nullptr, QString ws_base = eodhd::kWsBase, QObject* parent = nullptr);
    // How long a streamed symbol may stay silent while its market is open (default 3 minutes),
    // and how often that is checked (default 30 s).
    void set_silence_check(int silence_ms, int interval_ms);
    QSet<QString> silent_symbols() const { return silent_; }  // "stream:symbol", polled instead
    void set_api_key(const QString& key);
    void set_slots(int n) { alloc_.set_slots(n); }
    // At least 60 s: the Live (Delayed) API refreshes about once a minute, so polling faster only
    // spends calls (1 per symbol).
    void set_poll_seconds(int s);
    int poll_seconds() const { return period_s_; }
    // When a symbol is next due a poll after `t`: 1 s after the next boundary of its period. Delayed
    // symbols use the polling period (aligned to the clock: each minute at :01). Gap snapshots use the
    // chart interval, anchored to the trading session like the chart's bars (US hourly bars end at :30).
    static qint64 next_poll_time(const market::MarketCalendar* cal, const QString& rest_symbol, qint64 period_ms, bool session_anchored,
                                 qint64 t);
    // Whether one bulk request (ex=US, 100 calls) is cheaper than single quotes for this many US symbols.
    static bool use_us_bulk(int us_symbols) { return us_symbols > eodhd::EodhdClient::kUsBulkCost; }
    // Builds delayed 1-minute bars from each polled snapshot (charts, indicators and triggers).
    void set_delayed_builder(history::DelayedBarBuilder* b) { delayed_builder_ = b; }
    // The symbols polled by the last poll (for tests): closed markets are skipped.
    QStringList last_polled() const { return last_polled_; }
    // Whether a delayed symbol is due a poll: while its market trades and for 20 minutes after it closes
    // (delayed prices still arrive); always when its hours are not known.
    static bool should_poll(const market::MarketCalendar* cal, const QString& rest_symbol, qint64 now);
    // Whether real-time streams may be used; re-allocates the current demands.
    void set_websockets_available(bool on);
    void set_polling_available(bool on);
    void set_demands(const QVector<QPair<Instrument, int>>& instruments, const QVector<QPair<QString, int>>& fx) override;
    // Charts with an unpublished gap: a snapshot of the session so far every 5 minutes, even when the
    // symbol streams (1 call each time; the stream, not the snapshot, makes the bars).
    void set_gap_fill(const QVector<QPair<Instrument, int>>& instruments) override;
    void shutdown() { ws_.shutdown(); }

Q_SIGNALS:
    void websocket_refused(QString reason);
    void symbols_fell_back(QStringList slots);  // moved from the stream to polling

private:
    void poll();
    void publish_mode();
    void check_silent();
    bool market_open(const QString& exchange, qint64 now) const;
    market::MarketCalendar* cal_{nullptr};
    QTimer watch_;
    int silence_ms_{180000};
    QHash<QString, qint64> stream_since_;    // slot -> when its silence clock (re)started
    QHash<QString, QString> slot_exchange_;  // slot -> exchange, for market hours
    QSet<QString> silent_;
    hub::DataHub& hub_;
    eodhd::EodhdClient& client_;
    history::QuoteService& quotes_;
    eodhd::WsManager ws_;
    eodhd::SubscriptionAllocator alloc_;
    QTimer poll_;
    QHash<QString, InstrumentId> delayed_symbols_;  // REST symbol -> instrument (0 for FX pairs)
    history::DelayedBarBuilder* delayed_builder_{nullptr};
    struct Gap {
        InstrumentId id{0};
        int minutes{1};
    };
    QHash<QString, Gap> gap_symbols_;  // REST symbol -> instrument and chart interval
    QHash<QString, qint64> due_;       // REST symbol -> when it is next due a poll
    int period_s_{60};
    void reschedule();
    QStringList last_polled_;
    QVector<QPair<Instrument, int>> last_instruments_;
    QVector<QPair<QString, int>> last_fx_;
    bool ws_on_{false};  // off until the account is known to allow streaming
    bool polling_on_{true};
};

// What the EODHD account allows (design §5.1), learnt at no API cost and kept per key:
//   real-time streaming   a WebSocket test at every start; a refusal from a live stream
//   intraday, delayed quotes, end-of-day prices
//                         the account's feed list (intraday), the first answer from each
//                         endpoint (allowed), and refusals (403): the first one for a US symbol,
//                         which every plan with the feature covers, or a second one for any symbol
// It applies the result (streams or polling, intraday requests on or off) and publishes it on
// hub::PlanTopic for the UI to lock out what the plan lacks.
class PlanMonitor : public QObject {
    Q_OBJECT
public:
    using ProbeDone = std::function<void(eodhd::WsProbeResult, QString)>;
    using Probe = std::function<void(const QString& key, ProbeDone done)>;
    PlanMonitor(hub::DataHub& hub, store::UserStore& user, eodhd::RequestPlanner& planner, EodhdLiveProvider& live,
                history::HistoryService& history, QObject* parent = nullptr);
    void set_probe(Probe p) { probe_ = std::move(p); }  // tests replace the network test
    // Loads what is known for this key, applies it and tests the real-time stream.
    void start(const QString& api_key);
    const hub::PlanFeatures& features() const { return f_; }
    // The WebSocket test has finished and the account was read (or could not be).
    bool settled() const { return probe_done_ && user_done_; }

Q_SIGNALS:
    void changed();

private:
    void set(hub::Availability hub::PlanFeatures::*f, QString hub::PlanFeatures::*note, hub::Availability v, const QString& why);
    void on_denied(const QString& what, const QString& path);
    void on_confirmed(const QString& what);
    void on_user_synced();
    void run_probe();
    void apply();
    void save() const;
    void load();
    hub::DataHub& hub_;
    store::UserStore& user_;
    eodhd::RequestPlanner& planner_;
    EodhdLiveProvider& live_;
    history::HistoryService& history_;
    Probe probe_;
    QString key_, key_hash_;
    hub::PlanFeatures f_;
    QHash<QString, int> refusals_;
    QTimer retry_;
    bool probe_done_{false}, user_done_{false};
};

// Fetches each exchange's trading calendar (hours, pre/after-hours, holidays, early closes) when the
// market calendar first needs it, at most every 30 days, stores it with the exchange and rebuilds
// the open charts of that exchange (design §6.4).
class ExchangeDetailsLoader : public QObject {
    Q_OBJECT
public:
    ExchangeDetailsLoader(eodhd::EodhdClient& client, store::MarketStore& store, market::MarketCalendar& calendar,
                          history::HistoryService& history, QObject* parent = nullptr);
    void fetch(const QString& exchange);

private:
    eodhd::EodhdClient& client_;
    store::MarketStore& store_;
    market::MarketCalendar& calendar_;
    history::HistoryService& history_;
};

// Turns hub subscription demand into provider demand (design §4.4: subscriptions drive demand).
// Symbols switched off in the Live symbols panel (hub::LiveMutedTopic) are left out: no stream slot,
// no polling. Publishes hub::LiveSymbolsTopic, every symbol wanted live and who wants it.
class LiveCoordinator : public QObject {
    Q_OBJECT
public:
    LiveCoordinator(hub::DataHub& hub, market::InstrumentMaster& master, history::LiveBarBuilder& builder,
                    market::ILiveProvider* provider, QObject* parent = nullptr);
    ~LiveCoordinator() override;  // stops listening: services destroyed later still drop demands
    void set_provider(market::ILiveProvider* p) { provider_ = p; }

private:
    void apply();
    hub::DataHub& hub_;
    market::InstrumentMaster& master_;
    history::LiveBarBuilder& builder_;
    market::ILiveProvider* provider_;
    QHash<QString, int> demand_;  // kind|key -> best priority
    QSet<InstrumentId> tracked_;
    QStringList muted_;               // LiveSymbol names switched off
    QSet<InstrumentId> muted_ids_;    // instruments currently held back because they are switched off
    hub::Subscription muted_sub_;
    QTimer debounce_;
};

}  // namespace swa::app
