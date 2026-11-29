// SPDX-License-Identifier: Apache-2.0
// swa_hub: typed in-process publish/subscribe (design §4.4). Topics are C++ types, never strings.
#pragma once

#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QVector>

#include <any>
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include "base/types.hpp"

namespace swa::hub {

// ---------------------------------------------------------------- payloads
struct TradeEvent {
    InstrumentId instrument{0};
    double price{kNaN};
    double size{kNaN};
    QString market_status;  // open | closed | extended-hours
    Millis time{0};
    bool synthetic{false};
};
struct QuoteEvent {
    InstrumentId instrument{0};
    double bid{kNaN}, bid_size{kNaN}, ask{kNaN}, ask_size{kNaN};
    Millis time{0};
};
struct LiveBar {
    InstrumentId instrument{0};
    BarRec bar;          // 1-minute, provisional
    bool closed{false};  // minute completed
    // A Live (Delayed) session snapshot instead of a minute: bar holds the session's open, high, low,
    // last price and volume so far (it sets today's daily bar; intraday charts keep it as a summary).
    bool session{false};
};
struct FxRate {
    QString pair;  // e.g. "GBPUSD"
    double bid{kNaN}, ask{kNaN}, mid{kNaN};
    Millis time{0};
    QString source;  // "ws", "delayed", "eod", "demo"
};
struct QuoteSnapshot {
    InstrumentId instrument{0};
    double open{kNaN}, high{kNaN}, low{kNaN}, last{kNaN}, volume{kNaN}, previous_close{kNaN};
    Millis time{0};
    Millis session_open_time{0};
    int delay_minutes{0};
    bool live{false};
    bool stale{false};
    QString source;  // "ws", "delayed", "store", "demo"
};
struct FeedStatus {
    InstrumentId instrument{0};  // 0 = global feed status
    QString state;               // live | delayed | offline | demo | connecting
    QString message;
    int delay_minutes{0};
};
struct ApiBudget {
    qint64 daily_limit{0}, extra{0}, used{0}, remaining{0}, reserve{0};
    int queued{0};
    bool exhausted{false};
    bool demo{false};
    QString message;
};
// What the market-data account allows (design §5.1). Learnt without spending API calls: the
// account's data-feed list, a short WebSocket test, and refusals of requests made anyway.
// Unknown until established; the app then behaves as if the feature were missing where that is
// safe (no real-time stream: quotes are polled).
enum class Availability : std::uint8_t { Unknown, Yes, No };
struct PlanFeatures {
    bool demo{false};
    QString plan;                                       // subscription as the account reports it
    Availability realtime{Availability::Unknown};       // WebSocket streaming
    Availability intraday{Availability::Unknown};       // intraday bars (1m / 5m / 1h)
    Availability delayed_quotes{Availability::Unknown}; // delayed quote snapshots (REST)
    Availability eod{Availability::Unknown};            // end-of-day bars
    QString realtime_note, intraday_note, delayed_note, eod_note;  // why, when not available
    int poll_seconds{60};
    bool has(Availability PlanFeatures::*f) const { return demo || this->*f == Availability::Yes; }
    bool lacks(Availability PlanFeatures::*f) const { return !demo && this->*f == Availability::No; }
};

// ---------------------------------------------------------------- topics
struct TradeTopic {
    using Payload = TradeEvent;
    InstrumentId instrument{0};
    static constexpr const char* kind = "trade";
    QString key() const { return QString::number(instrument); }
};
struct QuoteTopic {
    using Payload = QuoteEvent;
    InstrumentId instrument{0};
    static constexpr const char* kind = "quote";
    QString key() const { return QString::number(instrument); }
};
struct LiveBarTopic {
    using Payload = LiveBar;
    InstrumentId instrument{0};
    static constexpr const char* kind = "livebar";
    QString key() const { return QString::number(instrument); }
};
struct FxTopic {
    using Payload = FxRate;
    QString pair;
    static constexpr const char* kind = "fx";
    QString key() const { return pair; }
};
struct SnapshotTopic {
    using Payload = QuoteSnapshot;
    InstrumentId instrument{0};
    static constexpr const char* kind = "snapshot";
    QString key() const { return QString::number(instrument); }
};
// A chart's request for gap snapshots: once per bar of `minutes`, 1 s after each bar should be complete.
struct GapTopic {
    using Payload = QuoteSnapshot;
    InstrumentId instrument{0};
    int minutes{1};
    static constexpr const char* kind = "gap";
    QString key() const { return QString::number(instrument) + ":" + QString::number(minutes); }
};
struct FeedStatusTopic {
    using Payload = FeedStatus;
    InstrumentId instrument{0};
    static constexpr const char* kind = "feed";
    QString key() const { return QString::number(instrument); }
};
struct PlanTopic {
    using Payload = PlanFeatures;
    static constexpr const char* kind = "plan";
    QString key() const { return {}; }
};
struct BudgetTopic {
    using Payload = ApiBudget;
    static constexpr const char* kind = "budget";
    QString key() const { return {}; }
};

// A symbol something wants live, as the Live symbols panel lists it (design §5.3).
struct LiveSymbol {
    QString name;               // CODE.EXCH, or "fx:PAIR" for a currency pair used for conversion
    InstrumentId instrument{0};  // 0 for a currency pair
    QStringList users;           // who wants it live: "Chart: AAPL.US - 5m", "Watchlist", "Portfolio", ...
    bool muted{false};           // switched off in the Live symbols panel
};
struct LiveSymbolsTopic {
    using Payload = QVector<LiveSymbol>;
    static constexpr const char* kind = "livesymbols";
    QString key() const { return {}; }
};
// Symbols switched off in the Live symbols panel (LiveSymbol::name values). Nothing receives live
// updates for them: they get no stream slot and are not polled.
struct LiveMutedTopic {
    using Payload = QStringList;
    static constexpr const char* kind = "livemuted";
    QString key() const { return {}; }
};

class Throttle {
public:
    static Throttle none() { return Throttle{0}; }
    static Throttle latest(int ms) { return Throttle{ms}; }
    int ms{0};
};

// Live-data demand priorities (design §5.3).
enum DemandPriority : int { NoDemand = 0, ChartDemand = 1, FxDemand = 2, WatchlistDemand = 3, PortfolioDemand = 4,
                            // Delayed only: polled through EODHD's Live (Delayed) API, never given a stream slot
                            // (a chart window with Live off, or a symbol switched to Delayed in Live symbols).
                            DelayedDemand = 5,
                            // A chart with a gap EODHD has not published yet: a Live (Delayed) snapshot of the
                            // session so far once per chart bar, even when the symbol streams (subscribed on
                            // GapTopic, so it never changes the symbol's stream priority).
                            GapFillDemand = 6 };

namespace detail {
struct Sub {
    QPointer<QObject> context;
    bool direct{false};
    int throttle_ms{0};
    int priority{0};
    std::function<void(const std::any&)> fn;
    std::mutex m;
    std::any pending;
    bool scheduled{false};
    qint64 last_delivery{0};
    std::atomic<bool> alive{true};
    std::atomic<int> in_flight{0};
    QString kind, key;
};
}  // namespace detail

class DataHub;

class Subscription {
public:
    Subscription() = default;
    Subscription(DataHub* hub, std::shared_ptr<detail::Sub> s) : hub_(hub), s_(std::move(s)) {}
    Subscription(Subscription&& o) noexcept : hub_(o.hub_), s_(std::move(o.s_)) { o.hub_ = nullptr; }
    Subscription& operator=(Subscription&& o) noexcept;
    Subscription(const Subscription&) = delete;
    Subscription& operator=(const Subscription&) = delete;
    ~Subscription() { reset(); }
    void reset();
    bool active() const { return s_ != nullptr; }

private:
    DataHub* hub_{nullptr};
    std::shared_ptr<detail::Sub> s_;
};

using DemandListener = std::function<void(const QString& kind, const QString& key, int best_priority)>;

class DataHub : public QObject {
    Q_OBJECT
public:
    explicit DataHub(QObject* parent = nullptr);
    ~DataHub() override;

    // Delivery runs on `context`'s thread. With a throttle, at most one payload per interval is
    // delivered, always the newest. A late subscriber receives the last value immediately.
    template <class Topic, class Fn>
    Subscription subscribe(const Topic& t, QObject* context, Fn&& fn, Throttle throttle = Throttle::none(),
                           int demand_priority = NoDemand) {
        auto s = std::make_shared<detail::Sub>();
        s->context = context;
        s->throttle_ms = throttle.ms;
        s->priority = demand_priority;
        s->fn = [f = std::forward<Fn>(fn)](const std::any& a) { f(std::any_cast<const typename Topic::Payload&>(a)); };
        s->kind = Topic::kind;
        s->key = t.key();
        add(s);
        return Subscription(this, s);
    }
    // Delivery runs synchronously on the publisher's thread (for engine providers and builders).
    template <class Topic, class Fn>
    Subscription subscribe_direct(const Topic& t, Fn&& fn, int demand_priority = NoDemand) {
        auto s = std::make_shared<detail::Sub>();
        s->direct = true;
        s->priority = demand_priority;
        s->fn = [f = std::forward<Fn>(fn)](const std::any& a) { f(std::any_cast<const typename Topic::Payload&>(a)); };
        s->kind = Topic::kind;
        s->key = t.key();
        add(s, false);
        return Subscription(this, s);
    }
    template <class Topic>
    void publish(const Topic& t, typename Topic::Payload payload) {
        dispatch(Topic::kind, t.key(), std::any(std::move(payload)));
    }
    template <class Topic>
    std::optional<typename Topic::Payload> last(const Topic& t) const {
        auto a = last_any(Topic::kind, t.key());
        if (!a.has_value()) return std::nullopt;
        return std::any_cast<typename Topic::Payload>(a);
    }

    void set_demand_listener(DemandListener l);
    int demand_priority(const QString& kind, const QString& key) const;
    // Who holds live demand on a topic: each demanding subscriber's "swaLiveUser" property (set on
    // the subscriber's context object, e.g. "Watchlist"), else its class name.
    QStringList demand_users(const QString& kind, const QString& key) const;

private:
    friend class Subscription;
    struct Entry {
        std::any last;
        std::vector<std::shared_ptr<detail::Sub>> subs;
    };
    void add(const std::shared_ptr<detail::Sub>& s, bool replay_last = true);
    void remove(const std::shared_ptr<detail::Sub>& s);
    void dispatch(const QString& kind, const QString& key, std::any payload);
    std::any last_any(const QString& kind, const QString& key) const;
    void deliver(const std::shared_ptr<detail::Sub>& s, const std::any& payload);
    void notify_demand(const QString& kind, const QString& key);

    mutable std::mutex m_;
    std::map<QString, Entry> entries_;  // kind + '\x1f' + key
    DemandListener demand_;
};

}  // namespace swa::hub

Q_DECLARE_METATYPE(swa::hub::ApiBudget)
