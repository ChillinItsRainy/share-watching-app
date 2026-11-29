// SPDX-License-Identifier: Apache-2.0
#include "app/live.hpp"

#include <QCryptographicHash>
#include <QDateTime>
#include <QPointer>
#include <QDebug>
#include <QMetaObject>
#include <QTimeZone>

namespace swa::app {

void EodhdHistoryProvider::fetch(const Instrument& in, SourceInterval iv, Millis from, Millis to, int priority,
                                 std::function<void(market::FetchResult)> done) {
    auto cb = [done](QVector<BarRec> bars, QString error, int status) {
        market::FetchResult r;
        r.bars = std::move(bars);
        r.error = error;
        r.status = status;
        done(std::move(r));
    };
    if (iv == SourceInterval::D1) {
        const QDate a = cal_.trading_date(in.exchange, from);
        const QDate b = cal_.trading_date(in.exchange, to);
        auto* cal = &cal_;
        const QString exch = in.exchange;
        client_.eod(in.symbol(), a, b, priority, [cal, exch](const QDate& d) { return cal->daily_bar_time(exch, d); }, cb);
    } else {
        client_.intraday(in.symbol(), iv, from / 1000, to / 1000, priority, cb);
    }
}

void EodhdHistoryProvider::fetch_splits(const Instrument& in, std::function<void(QVector<QPair<QString, double>>)> done) {
    client_.splits(in.symbol(), [done](QVector<eodhd::SplitDto> sp, QString) {
        QVector<QPair<QString, double>> out;
        for (const auto& s : sp)
            if (s.denominator > 0) out.push_back({s.date, s.numerator / s.denominator});
        done(out);
    });
}

void EodhdSymbolProvider::search(const QString& q, int limit, std::function<void(QVector<Instrument>)> done) {
    client_.search(q, limit, [done](QVector<Instrument> r, QString) { done(r); });
}

void EodhdSymbolProvider::exchange_symbols(const QString& exchange, std::function<void(QVector<Instrument>)> done) {
    client_.exchange_symbols(exchange, [done](QVector<Instrument> r, QString) { done(r); });
}

EodhdLiveProvider::EodhdLiveProvider(hub::DataHub& hub, eodhd::EodhdClient& client, history::QuoteService& quotes,
                                     market::MarketCalendar* cal, QString ws_base, QObject* parent)
    : QObject(parent), hub_(hub), client_(client), quotes_(quotes), ws_(hub, std::move(ws_base)), alloc_(hub), cal_(cal) {
    poll_.setInterval(60000);
    watch_.setInterval(30000);
    connect(&watch_, &QTimer::timeout, this, &EodhdLiveProvider::check_silent);
    if (cal_) watch_.start();
    alloc_.set_websockets_enabled(false);  // until the account is known to allow streaming
    connect(&poll_, &QTimer::timeout, this, &EodhdLiveProvider::poll);
    connect(&ws_, &eodhd::WsManager::status_changed, this, [this](const QString& stream, const QString& state) {
        if (ws_on_) hub_.publish(hub::FeedStatusTopic{0}, hub::FeedStatus{0, state, "EODHD " + stream + " stream", 0});
    });
    connect(&ws_, &eodhd::WsManager::refused, this, [this](const QString& stream, const QString& message) {
        Q_EMIT websocket_refused("the " + stream + " stream refused the key (" + message + ")");
    });
    publish_mode();
}

void EodhdLiveProvider::set_api_key(const QString& key) {
    ws_.set_api_key(key);
    ws_.clear_refusals();
}

void EodhdLiveProvider::set_poll_seconds(int s) {
    poll_.setInterval(std::max(15, s) * 1000);
    publish_mode();
}

void EodhdLiveProvider::set_silence_check(int silence_ms, int interval_ms) {
    silence_ms_ = silence_ms;
    watch_.setInterval(interval_ms);
}

bool EodhdLiveProvider::market_open(const QString& exchange, qint64 now) const {
    if (!cal_ || exchange.isEmpty()) return false;
    // Forex: Sunday 22:00 to Friday 22:00 UTC. Unknown trading hours count as open.
    return cal_->is_open(exchange, now).value_or(true);
}

void EodhdLiveProvider::check_silent() {
    // A streamed symbol that has delivered nothing after `silence_ms_` of open market is polled
    // instead for the rest of the session. Symbols that delivered once stay on the stream (an
    // illiquid stock can be quiet for minutes); the clock only runs while the market is open.
    if (!ws_on_ || !cal_) return;
    const auto seen = ws_.last_seen();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    QStringList fell;
    for (auto it = stream_since_.begin(); it != stream_since_.end(); ++it) {
        if (seen.contains(it.key())) continue;
        if (!market_open(slot_exchange_.value(it.key()), now)) {
            it.value() = now;
            continue;
        }
        if (now - it.value() >= silence_ms_) fell << it.key();
    }
    if (fell.isEmpty()) return;
    for (const auto& s : fell) silent_.insert(s);
    qInfo().noquote() << "Real-time stream delivered nothing for" << fell.join(", ") << "- polling delayed quotes instead";
    alloc_.set_excluded(silent_);
    set_demands(last_instruments_, last_fx_);
    Q_EMIT symbols_fell_back(fell);
}

void EodhdLiveProvider::set_websockets_available(bool on) {
    if (on == ws_on_) return;
    ws_on_ = on;
    alloc_.set_websockets_enabled(on);
    if (on) {
        ws_.clear_refusals();
        silent_.clear();  // a new key or plan gets a fresh chance on the stream
        alloc_.set_excluded({});
        stream_since_.clear();
    }
    set_demands(last_instruments_, last_fx_);  // re-allocate: streams, or everything polled
    publish_mode();
}

void EodhdLiveProvider::set_polling_available(bool on) {
    if (on == polling_on_) return;
    polling_on_ = on;
    set_demands(last_instruments_, last_fx_);
    publish_mode();
}

void EodhdLiveProvider::publish_mode() {
    // The global feed line in the status bar; streams report their own state while in use.
    if (ws_on_) return;
    hub_.publish(hub::FeedStatusTopic{0},
                 polling_on_ ? hub::FeedStatus{0, "delayed", QString("no real-time stream; delayed quotes every %1 s").arg(poll_.interval() / 1000), 15}
                             : hub::FeedStatus{0, "offline", "no real-time or delayed quotes on this EODHD plan; prices come from stored bars", 0});
}

void EodhdLiveProvider::set_demands(const QVector<QPair<Instrument, int>>& instruments, const QVector<QPair<QString, int>>& fx) {
    last_instruments_ = instruments;
    last_fx_ = fx;
    QVector<eodhd::Demand> demands;
    for (const auto& [in, p] : instruments) demands.push_back({in.id, in.symbol(), "trade", p});
    for (const auto& [pair, p] : fx) demands.push_back({0, pair, "fx", p});
    alloc_.update(demands);
    ws_.set_subscriptions(alloc_.live());
    // Silence clocks for the streamed symbols, and each slot's exchange for market hours.
    {
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        QSet<QString> live_slots;
        for (const auto& w : alloc_.live()) {
            const QString slot = eodhd::stream_name(w.stream) + ":" + w.ws_symbol;
            live_slots.insert(slot);
            if (!stream_since_.contains(slot)) stream_since_[slot] = now;
        }
        for (auto it = stream_since_.begin(); it != stream_since_.end();)
            it = live_slots.contains(it.key()) ? std::next(it) : stream_since_.erase(it);
        for (const auto& [in, p] : instruments) {
            eodhd::WsSymbol w;
            if (eodhd::SubscriptionAllocator::ws_mapping({in.id, in.symbol(), "trade", p}, w, false))
                slot_exchange_[eodhd::stream_name(w.stream) + ":" + w.ws_symbol] = in.exchange;
        }
        for (const auto& [pair, p] : fx) slot_exchange_[eodhd::stream_name(eodhd::Stream::Forex) + ":" + pair] = "FOREX";
    }
    delayed_symbols_.clear();
    for (const auto& d : alloc_.delayed()) delayed_symbols_[d.kind == "fx" ? d.symbol + ".FOREX" : d.symbol] = d.instrument;
    if (!polling_on_) {
        poll_.stop();
        for (const auto& d : alloc_.delayed())
            if (d.instrument)
                hub_.publish(hub::FeedStatusTopic{d.instrument},
                             hub::FeedStatus{d.instrument, "offline", "no quotes on this EODHD plan", 0});
        return;
    }
    if (!delayed_symbols_.isEmpty() && !poll_.isActive()) {
        poll_.start();
        QTimer::singleShot(500, this, &EodhdLiveProvider::poll);
    }
    if (delayed_symbols_.isEmpty()) poll_.stop();
}

void EodhdLiveProvider::poll() {
    if (!polling_on_) return;
    QStringList all = delayed_symbols_.keys();
    // Batch through s= (1 call per symbol), at most 20 symbols per request.
    for (int i = 0; i < all.size(); i += 20) {
        const QStringList batch = all.mid(i, 20);
        auto map = delayed_symbols_;
        client_.real_time(batch, eodhd::PanelRefresh, [this, map](QVector<eodhd::RealTimeQuote> qs, QString) {
            for (const auto& q : qs) {
                const InstrumentId id = map.value(q.code, -1);
                if (q.code.endsWith(".FOREX")) {
                    hub::FxRate r;
                    r.pair = q.code.left(q.code.size() - 6);
                    r.mid = q.close;
                    r.bid = r.ask = q.close;
                    r.time = q.time;
                    r.source = "delayed";
                    if (std::isfinite(r.mid)) hub_.publish(hub::FxTopic{r.pair}, r);
                }
                if (id > 0) {
                    const int delay = q.time > 0 ? int((QDateTime::currentMSecsSinceEpoch() - q.time) / 60000) : 15;
                    QMetaObject::invokeMethod(this, [this, id, q, delay] {
                        quotes_.apply_delayed(id, q.open, q.high, q.low, q.close, q.volume, q.previous_close, q.time, delay);
                    });
                }
            }
        });
    }
}

// ================================================================ plan monitor
namespace {
using hub::Availability;
int to_int(Availability a) { return static_cast<int>(a); }
Availability from_int(int v) { return v == 1 ? Availability::Yes : v == 2 ? Availability::No : Availability::Unknown; }
}  // namespace

PlanMonitor::PlanMonitor(hub::DataHub& hub, store::UserStore& user, eodhd::RequestPlanner& planner, EodhdLiveProvider& live,
                         history::HistoryService& history, QObject* parent)
    : QObject(parent), hub_(hub), user_(user), planner_(planner), live_(live), history_(history) {
    probe_ = [this](const QString& key, ProbeDone done) { eodhd::probe_websocket(eodhd::kWsBase, key, this, 10000, std::move(done)); };
    connect(&planner_, &eodhd::RequestPlanner::capability_denied, this, &PlanMonitor::on_denied);
    connect(&planner_, &eodhd::RequestPlanner::capability_confirmed, this, &PlanMonitor::on_confirmed);
    connect(&planner_, &eodhd::RequestPlanner::user_synced, this, &PlanMonitor::on_user_synced);
    connect(&live_, &EodhdLiveProvider::websocket_refused, this, [this](const QString& why) {
        set(&hub::PlanFeatures::realtime, &hub::PlanFeatures::realtime_note, Availability::No, why);
    });
    retry_.setSingleShot(true);
    retry_.setInterval(5 * 60000);  // an inconclusive stream test is repeated
    connect(&retry_, &QTimer::timeout, this, &PlanMonitor::run_probe);
}

void PlanMonitor::start(const QString& api_key) {
    key_ = api_key.trimmed();
    // Only a hash of the key is stored, to tell keys apart.
    key_hash_ = QString::fromLatin1(QCryptographicHash::hash(key_.toUtf8(), QCryptographicHash::Sha256).toHex().left(16));
    refusals_.clear();
    probe_done_ = user_done_ = false;
    load();
    apply();
    run_probe();
}

void PlanMonitor::run_probe() {
    if (key_.isEmpty() || !probe_) return;
    probe_(key_, [this](eodhd::WsProbeResult r, const QString& why) {
        probe_done_ = true;
        if (r == eodhd::WsProbeResult::Available) {
            set(&hub::PlanFeatures::realtime, &hub::PlanFeatures::realtime_note, Availability::Yes, {});
        } else if (r == eodhd::WsProbeResult::Refused) {
            set(&hub::PlanFeatures::realtime, &hub::PlanFeatures::realtime_note, Availability::No, why);
        } else {
            qWarning().noquote() << "Real-time stream test inconclusive:" << why;
            if (f_.realtime == Availability::Unknown) {
                f_.realtime_note = why;
                apply();
            }
            retry_.start();
            Q_EMIT changed();
        }
    });
}

void PlanMonitor::set(Availability hub::PlanFeatures::*f, QString hub::PlanFeatures::*note, Availability v, const QString& why) {
    if (f_.*f == v && (v != Availability::No || f_.*note == why)) return;
    f_.*f = v;
    f_.*note = v == Availability::No ? why : QString();
    qInfo().noquote() << "EODHD plan:" << (f == &hub::PlanFeatures::realtime ? "real-time" : f == &hub::PlanFeatures::intraday ? "intraday"
                                           : f == &hub::PlanFeatures::delayed_quotes ? "delayed quotes" : "end-of-day")
                      << (v == Availability::Yes ? "available" : v == Availability::No ? "not available" : "unknown") << why;
    save();
    apply();
    Q_EMIT changed();
}

void PlanMonitor::on_denied(const QString& what, const QString& path) {
    Availability hub::PlanFeatures::*f = nullptr;
    QString hub::PlanFeatures::*note = nullptr;
    QString label;
    if (what == "intraday") f = &hub::PlanFeatures::intraday, note = &hub::PlanFeatures::intraday_note, label = "intraday prices";
    else if (what == "real-time") f = &hub::PlanFeatures::delayed_quotes, note = &hub::PlanFeatures::delayed_note, label = "delayed quotes";
    else if (what == "eod") f = &hub::PlanFeatures::eod, note = &hub::PlanFeatures::eod_note, label = "end-of-day prices";
    if (!f) return;
    // A refusal can be for one symbol (a market outside the plan) rather than the feature. US
    // symbols are covered by every plan with the feature, so one US refusal settles it.
    const bool us = path.section('/', 1, 1).section('?', 0, 0).endsWith(".US", Qt::CaseInsensitive);
    const int n = ++refusals_[what];
    if (us || n >= 2) set(f, note, Availability::No, "EODHD refused " + label + " requests (HTTP 403): not in this plan");
}

void PlanMonitor::on_confirmed(const QString& what) {
    if (what == "intraday") set(&hub::PlanFeatures::intraday, &hub::PlanFeatures::intraday_note, Availability::Yes, {});
    else if (what == "real-time") set(&hub::PlanFeatures::delayed_quotes, &hub::PlanFeatures::delayed_note, Availability::Yes, {});
    else if (what == "eod") set(&hub::PlanFeatures::eod, &hub::PlanFeatures::eod_note, Availability::Yes, {});
}

void PlanMonitor::on_user_synced() {
    user_done_ = true;
    const auto caps = planner_.capabilities();
    f_.plan = caps.subscription;
    if (caps.feeds_known)
        set(&hub::PlanFeatures::intraday, &hub::PlanFeatures::intraday_note, caps.intraday ? Availability::Yes : Availability::No,
            "the account's data feeds do not include intraday prices");
    save();
    apply();
    Q_EMIT changed();
}

void PlanMonitor::apply() {
    live_.set_websockets_available(f_.realtime == Availability::Yes);  // unknown: poll, which always works
    live_.set_polling_available(f_.delayed_quotes != Availability::No);
    history_.set_intraday_available(f_.intraday != Availability::No);
    f_.poll_seconds = live_.poll_seconds();
    hub_.publish(hub::PlanTopic{}, f_);
}

void PlanMonitor::save() const {
    user_.set_setting("eodhd_plan", QVariantMap{{"key", key_hash_},
                                                {"plan", f_.plan},
                                                {"realtime", to_int(f_.realtime)},
                                                {"intraday", to_int(f_.intraday)},
                                                {"delayed", to_int(f_.delayed_quotes)},
                                                {"eod", to_int(f_.eod)},
                                                {"realtime_note", f_.realtime_note},
                                                {"intraday_note", f_.intraday_note},
                                                {"delayed_note", f_.delayed_note},
                                                {"eod_note", f_.eod_note}});
}

void PlanMonitor::load() {
    f_ = hub::PlanFeatures{};
    const QVariantMap m = user_.setting("eodhd_plan").toMap();
    if (m.value("key").toString() != key_hash_) return;  // another key: start from unknown
    f_.plan = m.value("plan").toString();
    f_.realtime = from_int(m.value("realtime").toInt());
    f_.intraday = from_int(m.value("intraday").toInt());
    f_.delayed_quotes = from_int(m.value("delayed").toInt());
    f_.eod = from_int(m.value("eod").toInt());
    f_.realtime_note = m.value("realtime_note").toString();
    f_.intraday_note = m.value("intraday_note").toString();
    f_.delayed_note = m.value("delayed_note").toString();
    f_.eod_note = m.value("eod_note").toString();
}

LiveCoordinator::LiveCoordinator(hub::DataHub& hub, market::InstrumentMaster& master, history::LiveBarBuilder& builder,
                                 market::ILiveProvider* provider, QObject* parent)
    : QObject(parent), hub_(hub), master_(master), builder_(builder), provider_(provider) {
    debounce_.setSingleShot(true);
    debounce_.setInterval(200);
    connect(&debounce_, &QTimer::timeout, this, &LiveCoordinator::apply);
    hub_.set_demand_listener([this](const QString& kind, const QString& key, int prio) {
        QMetaObject::invokeMethod(this, [this, kind, key, prio] {
            const QString k = kind + "|" + key;
            if (prio == hub::NoDemand) demand_.remove(k);
            else demand_[k] = prio;
            debounce_.start();
        });
    });
    muted_sub_ = hub_.subscribe(hub::LiveMutedTopic{}, this, [this](const QStringList& names) {
        muted_ = names;
        debounce_.start();
    });
}

LiveCoordinator::~LiveCoordinator() { hub_.set_demand_listener(nullptr); }

ExchangeDetailsLoader::ExchangeDetailsLoader(eodhd::EodhdClient& client, store::MarketStore& store, market::MarketCalendar& calendar,
                                             history::HistoryService& history, QObject* parent)
    : QObject(parent), client_(client), store_(store), calendar_(calendar), history_(history) {
    calendar_.set_details_wanted([this](const QString& exchange) {
        QMetaObject::invokeMethod(this, [this, exchange] { fetch(exchange); }, Qt::QueuedConnection);
    });
}

void ExchangeDetailsLoader::fetch(const QString& exchange) {
    const QDate to(QDate::currentDate().year() + 1, 12, 31);
    QPointer<ExchangeDetailsLoader> self(this);
    client_.exchange_calendar(exchange, QDate(2016, 1, 1), to, [self, exchange](QJsonObject cal, QString err) {
        QMetaObject::invokeMethod(self, [self, exchange, cal, err] {
            if (!self) return;
            if (!err.isEmpty() || cal.isEmpty()) {
                qWarning().noquote() << "Exchange details for" << exchange << "unavailable:" << err << "- using built-in hours";
                return;
            }
            store::ExchangeRow row = self->store_.exchange(exchange).value_or(store::ExchangeRow{});
            row.code = exchange;
            row.details = cal;
            row.details_fetched_at = QDateTime::currentMSecsSinceEpoch();
            if (row.timezone.isEmpty()) row.timezone = cal["Timezone"].toString();
            self->store_.upsert_exchange(row);
            self->calendar_.invalidate(exchange);
            qInfo().noquote() << "Exchange details for" << exchange << "(" + cal["source"].toString() + "):" << cal["Open"].toString() << "-"
                              << cal["Close"].toString() << cal["Timezone"].toString() << "| pre-market" << cal["PreMarketOpen"].toString()
                              << "| after-hours to" << cal["AfterHoursClose"].toString() << "|" << cal["Holidays"].toArray().size()
                              << "holidays," << cal["EarlyCloses"].toObject().size() << "early closes";
            self->history_.reload_exchange(exchange);
        });
    });
}

void LiveCoordinator::apply() {
    QHash<InstrumentId, int> inst;
    QHash<QString, int> fx;
    QHash<QString, QStringList> users;  // LiveSymbol name -> who wants it
    QHash<QString, InstrumentId> ids;
    for (auto it = demand_.begin(); it != demand_.end(); ++it) {
        const QString kind = it.key().section('|', 0, 0), key = it.key().section('|', 1);
        if (kind == "fx") {
            auto& p = fx[key];
            p = p == 0 ? it.value() : std::min(p, it.value());
            users["fx:" + key] << hub_.demand_users(kind, key);
        } else {
            const InstrumentId id = key.toLongLong();
            if (id <= 0) continue;
            auto& p = inst[id];
            p = p == 0 ? it.value() : std::min(p, it.value());
            if (auto in = master_.by_id(id)) {
                users[in->symbol()] << hub_.demand_users(kind, key);
                ids[in->symbol()] = id;
            }
        }
    }
    QVector<QPair<Instrument, int>> list;
    QSet<InstrumentId> now, held;
    for (auto it = inst.begin(); it != inst.end(); ++it) {
        if (auto in = master_.by_id(it.key())) {
            if (muted_.contains(in->symbol())) {
                held.insert(it.key());  // switched off: nothing is streamed or polled for it
                continue;
            }
            list.push_back({*in, it.value()});
            now.insert(it.key());
        }
    }
    QVector<QPair<QString, int>> fx_list;
    for (auto it = fx.begin(); it != fx.end(); ++it)
        if (!muted_.contains("fx:" + it.key())) fx_list.push_back({it.key(), it.value()});
    // Switched-off symbols say so wherever their feed state is shown.
    for (auto id : held)
        if (!muted_ids_.contains(id))
            hub_.publish(hub::FeedStatusTopic{id}, hub::FeedStatus{id, "off", "Live updates switched off in the Live symbols panel", 0});
    muted_ids_ = held;
    // The Live symbols panel: everything wanted live, plus switched-off symbols nothing wants now.
    QVector<hub::LiveSymbol> rows;
    for (auto it = users.begin(); it != users.end(); ++it) {
        QStringList u = it.value();
        u.removeDuplicates();
        u.sort(Qt::CaseInsensitive);
        rows.push_back({it.key(), ids.value(it.key()), u, muted_.contains(it.key())});
    }
    for (const QString& m : muted_)
        if (!users.contains(m)) {
            InstrumentId id = 0;
            if (!m.startsWith("fx:"))
                if (auto r = master_.resolve(m)) id = r->id;
            rows.push_back({m, id, {}, true});
        }
    std::sort(rows.begin(), rows.end(), [](const hub::LiveSymbol& a, const hub::LiveSymbol& b) { return a.name < b.name; });
    hub_.publish(hub::LiveSymbolsTopic{}, rows);
    for (auto id : now)
        if (!tracked_.contains(id)) builder_.track(id);
    for (auto id : tracked_)
        if (!now.contains(id)) builder_.untrack(id);
    tracked_ = now;
    if (provider_) provider_->set_demands(list, fx_list);
}

}  // namespace swa::app
