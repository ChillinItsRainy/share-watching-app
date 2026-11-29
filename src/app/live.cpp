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
    poll_.setSingleShot(true);  // armed for the next symbol due (reschedule())
    poll_.setTimerType(Qt::PreciseTimer);  // a coarse timer may fire up to 5% early, before the bar is there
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
    period_s_ = std::max(60, s);
    for (auto it = due_.begin(); it != due_.end(); ++it)
        if (!gap_symbols_.contains(it.key()))
            it.value() = next_poll_time(cal_, it.key(), qint64(period_s_) * 1000, false, QDateTime::currentMSecsSinceEpoch());
    reschedule();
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
                 polling_on_ ? hub::FeedStatus{0, "delayed", QString("no real-time stream; delayed quotes every %1 s").arg(period_s_), 15}
                             : hub::FeedStatus{0, "offline", "no real-time or delayed quotes on this EODHD plan; prices come from stored bars", 0});
}

void EodhdLiveProvider::set_demands(const QVector<QPair<Instrument, int>>& instruments, const QVector<QPair<QString, int>>& fx) {
    last_instruments_ = instruments;
    last_fx_ = fx;
    QVector<eodhd::Demand> demands;
    QVector<QPair<Instrument, int>> delayed_only;  // never given a stream slot
    for (const auto& [in, p] : instruments) {
        if (p == hub::DelayedDemand) delayed_only.push_back({in, p});
        else demands.push_back({in.id, in.symbol(), "trade", p});
    }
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
    for (const auto& [in, p] : delayed_only) {
        delayed_symbols_[in.symbol()] = in.id;
        if (polling_on_)
            hub_.publish(hub::FeedStatusTopic{in.id},
                         hub::FeedStatus{in.id, "delayed", "EODHD Live (Delayed) quotes, polled every minute", in.exchange == "FOREX" ? 1 : 15});
    }
    if (!polling_on_) {
        poll_.stop();
        for (const auto& d : alloc_.delayed())
            if (d.instrument)
                hub_.publish(hub::FeedStatusTopic{d.instrument},
                             hub::FeedStatus{d.instrument, "offline", "no quotes on this EODHD plan", 0});
        return;
    }
    // A symbol new to polling is due now; one no longer polled is forgotten.
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (auto it = delayed_symbols_.begin(); it != delayed_symbols_.end(); ++it)
        if (!due_.contains(it.key())) due_[it.key()] = now;
    for (auto it = due_.begin(); it != due_.end();)
        it = delayed_symbols_.contains(it.key()) || gap_symbols_.contains(it.key()) ? std::next(it) : due_.erase(it);
    reschedule();
}

void EodhdLiveProvider::set_gap_fill(const QVector<QPair<Instrument, int>>& instruments) {
    QHash<QString, Gap> next;
    for (const auto& [in, minutes] : instruments) next[in.symbol()] = {in.id, std::max(1, minutes)};
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (auto it = next.begin(); it != next.end(); ++it)
        if (!gap_symbols_.contains(it.key()) && !due_.contains(it.key())) due_[it.key()] = now;  // a new gap: its snapshot now
    gap_symbols_ = next;
    for (auto it = due_.begin(); it != due_.end();)
        it = delayed_symbols_.contains(it.key()) || gap_symbols_.contains(it.key()) ? std::next(it) : due_.erase(it);
    if (polling_on_) reschedule();
}

qint64 EodhdLiveProvider::next_poll_time(const market::MarketCalendar* cal, const QString& rest_symbol, qint64 period_ms,
                                         bool session_anchored, qint64 t) {
    const qint64 p = std::max<qint64>(60000, period_ms);
    qint64 boundary = (t / p + 1) * p;  // clock-aligned
    if (session_anchored && cal) {
        const auto grid = cal->calendar(rest_symbol.section('.', -1), SessionMode::Regular);
        if (const auto inst = grid.valid() ? grid.instance_at(t) : std::nullopt) {
            boundary = inst->start + ((t - inst->start) / p + 1) * p;
            if (boundary > inst->end) boundary = inst->end;  // the session's last (shorter) bar ends at the close
        }
    }
    return boundary + 1000;  // 1 s after the bar should be there
}

void EodhdLiveProvider::reschedule() {
    if (!polling_on_ || due_.isEmpty()) {
        poll_.stop();
        return;
    }
    qint64 next = std::numeric_limits<qint64>::max();
    for (const qint64 d : due_) next = std::min(next, d);
    poll_.start(int(std::clamp<qint64>(next - QDateTime::currentMSecsSinceEpoch(), 0, 24LL * 3600000)));
}

bool EodhdLiveProvider::should_poll(const market::MarketCalendar* cal, const QString& rest_symbol, qint64 now) {
    if (!cal) return true;
    const QString exchange = rest_symbol.section('.', -1);
    const auto open_now = cal->is_open(exchange, now);
    if (!open_now.has_value()) return true;  // hours not known
    return *open_now || cal->is_open(exchange, now - 20 * 60000).value_or(true);
}

void EodhdLiveProvider::poll() {
    if (!polling_on_) return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    // Due symbols: delayed ones every period (each minute at :01 by default); gap snapshots once per
    // chart bar, 1 s after it should be there. Closed markets are skipped (and cost nothing).
    QStringList due;
    QSet<QString> summary_only;
    QHash<QString, InstrumentId> ids;
    for (auto it = due_.begin(); it != due_.end(); ++it) {
        if (it.value() > now + 20) continue;  // not due yet (the timer fires on time, to the millisecond)
        const QString& sym = it.key();
        const bool delayed = delayed_symbols_.contains(sym);
        const auto gap = gap_symbols_.value(sym);
        it.value() = delayed ? next_poll_time(cal_, sym, qint64(period_s_) * 1000, false, now)
                             : next_poll_time(cal_, sym, qint64(gap.minutes) * 60000, true, now);
        if (!should_poll(cal_, sym, now)) continue;
        due << sym;
        ids[sym] = delayed ? delayed_symbols_.value(sym) : gap.id;
        if (!delayed) summary_only.insert(sym);
    }
    due.sort();
    last_polled_ = due;
    reschedule();
    if (due.isEmpty()) return;
    auto handle = [this, ids, summary_only](QVector<eodhd::RealTimeQuote> qs, QString) {
        for (const auto& q : qs) {
            if (!ids.contains(q.code)) continue;  // a bulk answer holds every US share
            const InstrumentId id = ids.value(q.code, -1);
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
                const bool summary = summary_only.contains(q.code);
                QMetaObject::invokeMethod(this, [this, id, q, delay, summary] {
                    // A streamed symbol's gap snapshot only describes the session: its quotes come from the stream.
                    if (!summary) quotes_.apply_delayed(id, q.open, q.high, q.low, q.close, q.volume, q.previous_close, q.time, delay);
                    // The same snapshot extends charts, indicators and triggers with delayed bars.
                    if (delayed_builder_)
                        delayed_builder_->add(id, q.code.section('.', -1), {q.time, q.open, q.high, q.low, q.close, q.volume}, !summary);
                });
            }
        }
    };
    // EODHD charges 1 call per symbol however they are grouped (s= saves requests, not calls); the
    // US bulk quote costs 100 calls for every US share, so it is used only when it is cheaper.
    QStringList singles;
    QStringList us;
    for (const auto& sym : due) (sym.endsWith(".US") ? us : singles) << sym;
    if (use_us_bulk(us.size())) client_.real_time_us_bulk(eodhd::PanelRefresh, handle);
    else singles += us;
    singles.sort();
    for (int i = 0; i < singles.size(); i += 20) client_.real_time(singles.mid(i, 20), eodhd::PanelRefresh, handle);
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
    QHash<InstrumentId, int> gap;  // instrument -> chart interval in minutes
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
        } else if (kind == hub::GapTopic::kind) {
            // A chart's gap snapshots, once per bar: the smallest interval wins. Not a live-feed demand.
            const InstrumentId id = key.section(':', 0, 0).toLongLong();
            const int minutes = std::max(1, key.section(':', 1).toInt());
            if (id > 0) gap[id] = gap.contains(id) ? std::min(gap[id], minutes) : minutes;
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
            // Switched to Delayed in Live symbols: no stream slot, the delayed feed instead.
            const bool delayed = muted_.contains(in->symbol());
            if (delayed) held.insert(it.key());
            list.push_back({*in, delayed ? int(hub::DelayedDemand) : it.value()});
            now.insert(it.key());
        }
    }
    QVector<QPair<QString, int>> fx_list;
    for (auto it = fx.begin(); it != fx.end(); ++it)
        if (!muted_.contains("fx:" + it.key())) fx_list.push_back({it.key(), it.value()});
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
    QVector<QPair<Instrument, int>> gap_list;
    for (auto it = gap.begin(); it != gap.end(); ++it)
        if (auto in = master_.by_id(it.key())) gap_list.push_back({*in, it.value()});
    if (provider_) provider_->set_gap_fill(gap_list);
}

}  // namespace swa::app
