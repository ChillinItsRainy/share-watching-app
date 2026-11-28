// SPDX-License-Identifier: Apache-2.0
#include "history/history.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QMetaObject>
#include <QPointer>
#include <QTimeZone>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <cmath>

#include "store/stores.hpp"

namespace swa::history {

namespace {
constexpr qint64 kDay = 86400000LL;
constexpr qint64 kFinaliseMs = 27LL * 3600000;  // close + 3 h, conservatively a day + 3 h
Millis now_ms() { return QDateTime::currentMSecsSinceEpoch(); }

BarRec merge(BarRec a, const BarRec& b) {
    a.h = std::max(a.h, b.h);
    a.l = std::min(a.l, b.l);
    a.c = b.c;
    if (std::isfinite(b.v)) a.v = (std::isfinite(a.v) ? a.v : 0) + b.v;
    a.status = std::max(a.status, b.status);
    return a;
}
}  // namespace

// ================================================================ pure helpers
QVector<Range> subtract(Range want, QVector<Range> covered) {
    QVector<Range> out;
    if (want.to <= want.from) return out;
    std::sort(covered.begin(), covered.end(), [](const Range& a, const Range& b) { return a.from < b.from; });
    Millis cur = want.from;
    for (const auto& c : covered) {
        if (c.to <= cur) continue;
        if (c.from >= want.to) break;
        if (c.from > cur) out.push_back({cur, std::min(c.from, want.to)});
        cur = std::max(cur, c.to);
        if (cur >= want.to) break;
    }
    if (cur < want.to) out.push_back({cur, want.to});
    return out;
}

QVector<Range> split_range(Range r, qint64 max_len) {
    QVector<Range> out;
    for (Millis a = r.from; a < r.to; a += max_len) out.push_back({a, std::min(r.to, a + max_len)});
    return out;
}

QVector<BarRec> filter_session(const QVector<BarRec>& src, const trading::time::SessionCalendar& cal) {
    QVector<BarRec> out;
    out.reserve(src.size());
    std::optional<trading::time::SessionInstance> inst;
    for (const auto& b : src) {
        if (!inst || b.t < inst->start || b.t >= inst->end) inst = cal.instance_at(b.t);
        if (inst) out.push_back(b);
    }
    return out;
}

QVector<BarRec> aggregate_intraday(const QVector<BarRec>& src, int minutes, const trading::time::SessionCalendar& cal,
                                   bool clock_aligned, const trading::time::TimeZone* zone) {
    QVector<BarRec> out;
    const qint64 len = qint64(minutes) * 60000;
    std::optional<trading::time::SessionInstance> inst;
    for (const auto& b : src) {
        Millis start, end;
        if (clock_aligned) {
            const std::int64_t local = zone ? zone->utc_to_local(b.t) : b.t;
            const std::int64_t off = local - b.t;
            start = trading::time::floor_div(local, len) * len - off;
            end = start + len;
        } else {
            if (!inst || b.t < inst->start || b.t >= inst->end) inst = cal.instance_at(b.t);
            if (!inst) continue;
            start = inst->start + ((b.t - inst->start) / len) * len;
            end = std::min(start + len, inst->end);
        }
        if (!out.isEmpty() && out.back().t == start) {
            out.back() = merge(out.back(), b);
        } else {
            BarRec n = b;
            n.t = start;
            n.t_end = end;
            out.push_back(n);
        }
    }
    return out;
}

QVector<BarRec> aggregate_calendar(const QVector<BarRec>& daily, bool weekly, const trading::time::TimeZone* zone) {
    QVector<BarRec> out;
    std::int64_t cur_key = std::numeric_limits<std::int64_t>::min();
    for (const auto& b : daily) {
        const std::int64_t day = trading::time::floor_div(zone ? zone->utc_to_local(b.t) : b.t, kDay);
        std::int64_t key;
        if (weekly) {
            key = day - trading::time::weekday_from_days(day);  // Monday
        } else {
            int y;
            unsigned m, d;
            trading::time::civil_from_days(day, y, m, d);
            key = y * 12 + static_cast<int>(m);
        }
        if (!out.isEmpty() && key == cur_key) {
            out.back() = merge(out.back(), b);
            out.back().t_end = b.t_end;
        } else {
            cur_key = key;
            out.push_back(b);
        }
    }
    return out;
}

void apply_splits(QVector<BarRec>& bars, const QVector<QPair<Millis, double>>& splits) {
    for (const auto& [when, ratio] : splits) {
        if (!(ratio > 0) || ratio == 1.0) continue;
        for (auto& b : bars) {
            if (b.t >= when) break;
            b.o /= ratio;
            b.h /= ratio;
            b.l /= ratio;
            b.c /= ratio;
            if (std::isfinite(b.v)) b.v *= ratio;
        }
    }
}

void apply_dividend_adjustment(QVector<BarRec>& bars) {
    for (auto& b : bars) {
        if (!std::isfinite(b.adj_c) || !(b.c > 0)) continue;
        const double r = b.adj_c / b.c;
        b.o *= r;
        b.h *= r;
        b.l *= r;
        b.c = b.adj_c;
    }
}

namespace {
QString resolution_words(SourceInterval s) {
    switch (s) {
        case SourceInterval::M1: return "1-minute";
        case SourceInterval::M5: return "5-minute";
        case SourceInterval::H1: return "hourly";
        default: return "daily";
    }
}
SourceInterval coarser(SourceInterval s) {
    switch (s) {
        case SourceInterval::M1: return SourceInterval::M5;
        case SourceInterval::M5: return SourceInterval::H1;
        default: return SourceInterval::D1;
    }
}
}  // namespace

SourceInterval choose_source(Interval iv, qint64 range_days, bool intraday_available, bool& clock_aligned, QString& notice,
                             int unavailable) {
    clock_aligned = false;
    if (!interval_intraday(iv)) return SourceInterval::D1;
    if (!intraday_available) notice = "Intraday data is not available on this account";
    SourceInterval s = SourceInterval::M1;
    switch (iv) {
        case Interval::M1:
        case Interval::M2:
        case Interval::M3:
            if (range_days > 120 && !(unavailable & source_bit(SourceInterval::M1)))
                notice = "Not available at this resolution for this range (1-minute data is limited to 120 days per request)";
            s = SourceInterval::M1;
            break;
        case Interval::M5:
        case Interval::M10:
        case Interval::M15:
        case Interval::M30:
        case Interval::M45:
            s = range_days <= 120 ? SourceInterval::M1 : SourceInterval::M5;
            break;
        default:
            s = range_days <= 600 ? SourceInterval::M5 : SourceInterval::H1;
    }
    // Fall back to the next coarser resolution EODHD has for this symbol, up to daily.
    while (s != SourceInterval::D1 && (unavailable & source_bit(s))) s = coarser(s);
    if (s == SourceInterval::H1) clock_aligned = true;
    if (s == SourceInterval::D1 || source_minutes(s) > interval_minutes(iv))
        notice = "EODHD has no prices at this resolution for this symbol; showing " + resolution_words(s) + " bars";
    return s;
}

qint64 default_lookback_days(Interval iv) {
    switch (iv) {
        case Interval::M1:
        case Interval::M2:
        case Interval::M3: return 30;
        case Interval::M5:
        case Interval::M10:
        case Interval::M15: return 60;
        case Interval::M30:
        case Interval::M45: return 120;
        case Interval::H1:
        case Interval::H2:
        case Interval::H3:
        case Interval::H4: return 365;
        case Interval::D1: return 3650;
        default: return 9125;
    }
}

// ================================================================ HistoryService
HistoryService::HistoryService(store::MarketStore& store, market::MarketCalendar& cal, market::InstrumentMaster& master,
                               hub::DataHub& hub, QObject* parent)
    : QObject(parent), store_(store), cal_(cal), master_(master), hub_(hub) {
    qRegisterMetaType<swa::SeriesKey>("swa::SeriesKey");
    refresh_.setInterval(60000);
    connect(&refresh_, &QTimer::timeout, this, &HistoryService::refresh_tick);
    refresh_.start();
}

HistoryService::~HistoryService() = default;

void HistoryService::set_provider(market::IHistoryProvider* p) { provider_ = p; }

void HistoryService::set_converter(Converter c, LiveRate r) {
    converter_ = std::move(c);
    live_rate_ = std::move(r);
}

trading::data::Bar HistoryService::to_ntf(const BarRec& b, bool confirmed) {
    trading::data::Bar n;
    n.time_open = b.t;
    n.time_close = b.t_end > b.t ? b.t_end : b.t + 60000;
    n.open = b.o;
    n.high = std::max({b.h, b.o, b.c});
    n.low = std::min({b.l, b.o, b.c});
    n.close = b.c;
    if (std::isfinite(b.v)) n.volume = trading::Value<double>::of(b.v);
    n.confirmed = confirmed;
    return n;
}

BarSeriesPtr HistoryService::snapshot(const SeriesKey& key) const {
    std::lock_guard lock(m_);
    auto it = entries_.find(key.str());
    return it == entries_.end() ? nullptr : it->snap;
}

QSet<InstrumentId> HistoryService::open_instruments() const {
    std::lock_guard lock(m_);
    QSet<InstrumentId> s;
    for (const auto& e : entries_)
        if (e.refs > 0) s.insert(e.key.instrument);
    return s;
}

BarSeriesPtr HistoryService::open(const SeriesKey& key) {
    bool start = false;
    BarSeriesPtr snap;
    {
        std::lock_guard lock(m_);
        auto& e = entries_[key.str()];
        if (e.refs == 0 && !e.snap) {
            e.key = key;
            e.from = now_ms() - default_lookback_days(key.interval) * kDay;
            start = true;
        }
        ++e.refs;
        snap = e.snap;
    }
    if (auto in = master_.by_id(key.instrument)) {
        std::lock_guard lock(m_);
        instruments_[key.instrument] = *in;
    }
    ensure_live_sub(key.instrument);
    if (start) schedule_load(key, 1);
    return snap;
}

void HistoryService::close(const SeriesKey& key) {
    std::lock_guard lock(m_);
    auto it = entries_.find(key.str());
    if (it == entries_.end()) return;
    if (--it->refs <= 0) {
        it->refs = 0;
        // Keep the snapshot cached (shared between windows, P12) but drop live state.
        it->live_bars.clear();
    }
}

void HistoryService::extend_back(const SeriesKey& key) {
    {
        std::lock_guard lock(m_);
        auto it = entries_.find(key.str());
        if (it == entries_.end() || it->loading) return;
        if (it->snap && it->snap->start_of_history) return;
        const qint64 chunk = std::max<qint64>(interval_nominal_ms(key.interval) * 2000, interval_intraday(key.interval) ? 20 * kDay : 365 * kDay);
        it->from -= chunk;
    }
    schedule_load(key, 2);
}

void HistoryService::reload(const SeriesKey& key) { schedule_load(key, 1); }

void HistoryService::schedule_load(const SeriesKey& key, int priority) {
    {
        std::lock_guard lock(m_);
        auto& e = entries_[key.str()];
        e.key = key;
        if (e.loading) {
            e.reload_pending = true;
            return;
        }
        e.loading = true;
    }
    (void)QtConcurrent::run([this, key, priority] { load(key, priority); });
}

void HistoryService::ensure_live_sub(InstrumentId id) {
    std::lock_guard lock(m_);
    if (live_subs_.count(id)) return;
    live_subs_.emplace(id, hub_.subscribe_direct(hub::LiveBarTopic{id}, [this](const hub::LiveBar& lb) { on_live_bar(lb); }));
}

void HistoryService::publish_snapshot(const SeriesKey& key, BarSeriesPtr s, bool revised) {
    {
        std::lock_guard lock(m_);
        auto it = entries_.find(key.str());
        if (it == entries_.end()) return;
        it->snap = s;
        // Live state restarts after a rebuild; minutes after the new cutoff re-merge on the next update.
        it->live_bars.clear();
        it->live_merge_last = false;
        it->bucket_minutes.clear();
        it->bucket_base_valid = false;
        it->history_cutoff = s && !s->bars.isEmpty() ? s->bars.back().t_end : 0;
    }
    QPointer<HistoryService> self(this);
    QMetaObject::invokeMethod(this, [self, key, revised] {
        if (self) Q_EMIT self->series_updated(key, revised);
    }, Qt::QueuedConnection);
}

BarSeriesPtr HistoryService::build_now(const SeriesKey& key, Millis from) {
    auto in = master_.by_id(key.instrument);
    if (!in) return nullptr;
    QString notice;
    return build(key, from, *in, &notice);
}

int HistoryService::unavailable_sources(const Instrument& in) {
    int mask = 0;
    for (const SourceInterval s : {SourceInterval::M1, SourceInterval::M5, SourceInterval::H1})
        if (store_.negative_has("no" + source_name(s) + ":" + in.symbol())) mask |= source_bit(s);
    return mask;
}

BarSeriesPtr HistoryService::build(const SeriesKey& key, Millis from, const Instrument& in, QString* notice_out) {
    auto s = std::make_shared<BarSeries>();
    s->instrument = key.instrument;
    s->interval = key.interval;
    s->session = key.session;
    s->adjust = key.adjust;
    s->fx = key.fx;
    s->synthetic = in.synthetic;
    s->revision = revision_++;
    const qint64 range_days = std::max<qint64>(1, (now_ms() - from) / kDay);
    bool clock = false;
    QString notice;
    const SourceInterval src = choose_source(key.interval, range_days, intraday_available_, clock, notice,
                                             interval_intraday(key.interval) ? unavailable_sources(in) : 0);
    s->source = source_name(src);
    s->clock_aligned = clock;
    // Read a little earlier than `from` so the first aggregated bucket is complete.
    QVector<BarRec> bars = store_.read_bars(in.id, src, from - kDay, std::numeric_limits<Millis>::max());
    const auto sess = cal_.sessions(in.exchange);
    const auto zone = cal_.zone(sess.timezone);
    if (interval_intraday(key.interval)) {
        const auto cal = cal_.calendar(in.exchange, key.session);
        const int minutes = interval_minutes(key.interval);
        if (src == SourceInterval::D1) {
            // Fallback: no intraday prices for this symbol, so the chart shows daily bars as they are.
        } else if (source_minutes(src) > minutes) {
            // Fallback: coarser bars than the chart's interval, shown as they are (never split up).
            if (src != SourceInterval::H1) bars = filter_session(bars, cal);
        } else if (src == SourceInterval::H1) {
            bars = minutes == 60 ? bars : aggregate_intraday(bars, minutes, cal, true, zone.get());
        } else {
            bars = filter_session(bars, cal);
            if (minutes != source_minutes(src)) bars = aggregate_intraday(bars, minutes, cal, false, zone.get());
            else
                for (auto& b : bars) {
                    if (auto inst = cal.instance_at(b.t)) b.t_end = std::min(b.t_end, inst->end);
                }
        }
    } else if (key.interval == Interval::W1 || key.interval == Interval::MN1) {
        bars = aggregate_calendar(bars, key.interval == Interval::W1, zone.get());
    }
    if (key.adjust != AdjustMode::Raw) {
        if (key.adjust == AdjustMode::SplitDividend && !interval_intraday(key.interval)) {
            apply_dividend_adjustment(bars);
        } else {
            QVector<QPair<Millis, double>> sp;
            for (const auto& x : store_.splits(in.id)) {
                const QDate d = QDate::fromString(x.date, Qt::ISODate);
                if (d.isValid()) sp.push_back({cal_.daily_bar_time(in.exchange, d), x.ratio()});
            }
            apply_splits(bars, sp);
        }
    }
    if (!key.fx.isEmpty() && converter_) {
        QString n;
        if (!converter_(in, key.fx, interval_intraday(key.interval), bars, n) && !n.isEmpty())
            notice = notice.isEmpty() ? n : notice + "; " + n;
    }
    // Trim to the requested range (keep the bucket containing `from`).
    auto first = std::lower_bound(bars.begin(), bars.end(), from, [](const BarRec& b, Millis t) { return b.t_end <= t; });
    if (first != bars.begin()) bars.erase(bars.begin(), first);
    s->bars = std::move(bars);
    s->notice = notice;
    if (notice_out) *notice_out = notice;
    return s;
}

void HistoryService::load(const SeriesKey& key, int priority) {
    Millis from;
    {
        std::lock_guard lock(m_);
        from = entries_[key.str()].from;
    }
    auto inopt = master_.by_id(key.instrument);
    if (!inopt) {
        std::lock_guard lock(m_);
        entries_[key.str()].loading = false;
        return;
    }
    const Instrument in = *inopt;
    // Publish what the store already has immediately; a request never blocks the UI.
    auto initial = build(key, from, in, nullptr);
    const Millis now = now_ms();
    QVector<Range> missing;
    SourceInterval src = SourceInterval::D1;
    if (provider_ && provider_->available()) {
        bool clock = false;
        QString notice;
        src = choose_source(key.interval, std::max<qint64>(1, (now - from) / kDay), intraday_available_, clock, notice,
                            interval_intraday(key.interval) ? unavailable_sources(in) : 0);
        // Repair: earlier versions recorded a range as fetched even when the request failed (no
        // connection), leaving coverage with no bars that was never asked for again. Coverage of more
        // than a week with not a single bar is cleared once per session so the range is fetched again.
        bool check_repair = false;
        {
            std::lock_guard lock(m_);
            check_repair = !splits_fetched_[in.id].contains("repair:" + QString::number(int(src)));
            splits_fetched_[in.id].insert("repair:" + QString::number(int(src)));
        }
        if (check_repair && !store_.first_bar(in.id, src)) {
            const auto cov = store_.coverage(in.id, src);
            qint64 span = 0;
            for (const auto& c : cov) span += c.to - c.from;
            if (span > 7 * kDay) {
                qWarning().noquote() << "Chart" << in.symbol() << key.str()
                                     << "- the store says this range was fetched but holds no bars; fetching it again";
                store_.clear_coverage(in.id, src, cov.front().from, cov.back().to);
            }
        }
        QVector<Range> covered;
        for (const auto& c : store_.coverage(in.id, src)) {
            // Provisional coverage of the recent past is refreshed after the refresh interval.
            const bool stale_provisional = c.status == 1 && now - c.fetched_at > 5 * 60000 && c.to > now - kFinaliseMs;
            if (!stale_provisional) covered.push_back({c.from, c.to});
        }
        missing = subtract({from, now}, covered);
        // Without intraday on the account, intraday ranges are never requested (each refusal can
        // still cost calls); the chart shows the notice and whatever the store already has.
        if (src != SourceInterval::D1 && !intraday_available_) missing.clear();
        // Skip a tiny tail gap: re-opening is served from the store (design §20.3).
        const qint64 min_tail = src == SourceInterval::D1 ? 6LL * 3600000 : 5LL * 60000;
        missing.erase(std::remove_if(missing.begin(), missing.end(),
                                     [&](const Range& r) { return r.to >= now - 1000 && r.to - r.from < min_tail && r.from > from; }),
                      missing.end());
        if (key.adjust != AdjustMode::Raw) {
            bool need = false;
            {
                std::lock_guard lock(m_);
                need = !splits_fetched_[in.id].contains("splits");
                splits_fetched_[in.id].insert("splits");
            }
            if (need) {
                provider_->fetch_splits(in, [this, id = in.id](QVector<QPair<QString, double>> sp) {
                    QVector<store::Split> rows;
                    for (const auto& [d, r] : sp) rows.push_back({d, r, 1.0});
                    if (!rows.isEmpty()) store_.write_splits(id, rows);
                });
            }
        }
    }
    auto pending = std::make_shared<std::atomic<int>>(0);
    QVector<Range> segments;
    const qint64 max_len = qint64(provider_ ? provider_->max_range_days(src) : 120) * kDay;
    for (const auto& m : missing)
        for (const auto& seg : split_range(m, max_len)) segments.push_back(seg);
    {
        auto s = std::const_pointer_cast<BarSeries>(initial);
        for (const auto& seg : segments) s->pending.push_back({seg.from, seg.to});
    }
    publish_snapshot(key, initial, false);
    {
        // Diagnostics (design §18): one line per load that fetches, has nothing or cannot fetch.
        const int stored = initial ? int(initial->bars.size()) : 0;
        const bool can_fetch = provider_ && provider_->available();
        if (!can_fetch && stored == 0)
            qInfo().noquote() << "Chart" << in.symbol() << key.str() << "- no bars in the store and no data source"
                              << (provider_ ? "(the data source is unavailable: no API key?)" : "(no data source)");
        else if (can_fetch && src != SourceInterval::D1 && !intraday_available_ && stored == 0)
            qInfo().noquote() << "Chart" << in.symbol() << key.str() << "- intraday is not in the plan, nothing to fetch";
        else if (!segments.isEmpty() || stored == 0)
            qInfo().noquote() << "Chart" << in.symbol() << key.str() << "-" << stored << "bars in the store," << segments.size()
                              << "range(s) to fetch";
    }
    if (segments.isEmpty()) {
        bool again = false;
        {
            std::lock_guard lock(m_);
            auto& e = entries_[key.str()];
            e.loading = false;
            e.last_refresh = now;
            again = e.reload_pending;
            e.reload_pending = false;
        }
        if (again) schedule_load(key, priority);
        return;
    }
    *pending = segments.size();
    auto no_m1 = std::make_shared<std::atomic<bool>>(false);  // an intraday request came back empty: fall back
    auto empty = std::make_shared<std::atomic<bool>>(true);   // every answer so far held no bars
    const Millis shown_last = initial && !initial->bars.isEmpty() ? initial->bars.back().t : 0;
    for (const auto& seg : segments) {
        provider_->fetch(in, src, seg.from, seg.to, priority, [this, key, in, src, seg, pending, from, shown_last, priority, no_m1, empty](market::FetchResult r) {
            const Millis t_now = now_ms();
            bool revised = false;
            // Only a 200 is data. A failed request (status 0 = no connection) records no coverage,
            // so the range is asked for again on the next load.
            // An answer that could not be read (r.error with no bars) is a failure too.
            if (r.status == 200 && (r.error.isEmpty() || !r.bars.isEmpty())) {
                qInfo().noquote() << "Chart" << in.symbol() << key.str() << "-" << r.bars.size() << "bars received"
                                  << (r.error.isEmpty() ? QString() : "(" + r.error + ")");
                for (auto& b : r.bars)
                    if (b.t_end > t_now - kFinaliseMs) b.status = 1;
                store_.write_bars(in.id, src, r.bars);
                const Millis end = std::min(seg.to, t_now);
                const Millis final_end = std::min(end, t_now - kFinaliseMs);
                if (final_end > seg.from) store_.add_coverage(in.id, src, seg.from, final_end, 0);
                if (end > std::max(seg.from, final_end)) store_.add_coverage(in.id, src, std::max(seg.from, final_end), end, 1);
                revised = shown_last > 0 && !r.bars.isEmpty() && r.bars.front().t < shown_last;
                if (!r.bars.isEmpty()) *empty = false;
                // EODHD has no data at some resolutions for some exchanges (Euronext Brussels has no
                // 1-minute data) and answers such requests with an empty list. Several days with not one
                // bar means that: remember it, and the chart is rebuilt from the next coarser
                // resolution (1m -> 5m -> 1h -> 1d).
                if (src != SourceInterval::D1 && r.bars.isEmpty() && seg.to - seg.from >= 5 * kDay) {
                    store_.negative_put("no" + source_name(src) + ":" + in.symbol(), t_now + 30 * kDay);
                    store_.clear_coverage(in.id, src, seg.from, seg.to);
                    *no_m1 = true;
                    qWarning().noquote() << "Chart" << in.symbol() << key.str() << "- EODHD has no" << resolution_words(src)
                                         << "prices for this symbol; trying" << resolution_words(coarser(src)) << "prices";
                }
            } else if (r.status == 404) {
                store_.negative_put("bars:" + in.symbol(), t_now + kDay);
                QPointer<HistoryService> self(this);
                const QString msg = "Unknown symbol " + in.symbol();
                qWarning().noquote() << "Chart" << in.symbol() << "- EODHD does not know this symbol (HTTP 404)";
                QMetaObject::invokeMethod(this, [self, key, msg] { if (self) Q_EMIT self->fetch_failed(key, msg); }, Qt::QueuedConnection);
            } else {
                QPointer<HistoryService> self(this);
                const QString msg = r.status == 401   ? QString("EODHD rejected the API key (HTTP 401)")
                                    : r.status == 402 ? QString("the EODHD daily API limit is reached (HTTP 402)")
                                    : r.status == 403 ? QString("not included in your EODHD plan (HTTP 403)")
                                    : r.status == 0   ? "no connection to EODHD (" + (r.error.isEmpty() ? QString("network error") : r.error) + ")"
                                    : r.error.isEmpty() ? QString("request failed (HTTP %1)").arg(r.status)
                                                        : r.error;
                qWarning().noquote() << "Chart" << in.symbol() << key.str() << "- fetch failed:" << msg;
                QMetaObject::invokeMethod(this, [self, key, msg] { if (self) Q_EMIT self->fetch_failed(key, msg); }, Qt::QueuedConnection);
            }
            if (--*pending == 0) {
                Millis f;
                {
                    std::lock_guard lock(m_);
                    f = entries_[key.str()].from;
                }
                auto snap = build(key, f, in, nullptr);
                {
                    auto s = std::const_pointer_cast<BarSeries>(snap);
                    auto first = store_.first_bar(in.id, src);
                    s->start_of_history = first && first->t > f + 7 * kDay;
                }
                publish_snapshot(key, snap, revised);
                if (!*no_m1 && *empty && snap && snap->bars.isEmpty() && r.status == 200) {
                    // EODHD answered, but with no prices for this symbol at this resolution and range.
                    QPointer<HistoryService> self(this);
                    const QString msg = QString("EODHD returned no %1 prices for %2 in this range").arg(source_name(src), in.symbol());
                    qWarning().noquote() << "Chart" << in.symbol() << key.str() << "-" << msg;
                    QMetaObject::invokeMethod(this, [self, key, msg] { if (self) Q_EMIT self->fetch_failed(key, msg); }, Qt::QueuedConnection);
                }
                bool again = *no_m1;  // load again from the next coarser resolution
                {
                    std::lock_guard lock(m_);
                    auto& e = entries_[key.str()];
                    e.loading = false;
                    e.last_refresh = t_now;
                    again = again || e.reload_pending;
                    e.reload_pending = false;
                }
                if (again) schedule_load(key, priority);
            }
        });
    }
}

void HistoryService::refresh_tick() {
    QVector<SeriesKey> keys;
    {
        std::lock_guard lock(m_);
        const Millis now = now_ms();
        for (const auto& e : entries_)
            if (e.refs > 0 && !e.loading && now - e.last_refresh >= (interval_intraday(e.key.interval) ? 5 * 60000 : 30 * 60000))
                keys.push_back(e.key);
    }
    for (const auto& k : keys) schedule_load(k, 5);
}

int HistoryService::subscribe_live(const SeriesKey& key, LiveSink sink) {
    std::lock_guard lock(m_);
    const int id = next_sink_++;
    live_sinks_[id] = {key, std::move(sink)};
    return id;
}

void HistoryService::unsubscribe_live(int id) {
    std::lock_guard lock(m_);
    live_sinks_.erase(id);
}

void HistoryService::on_live_bar(const hub::LiveBar& lb) {
    Instrument in;
    {
        std::lock_guard lock(m_);
        auto it = instruments_.find(lb.instrument);
        if (it == instruments_.end()) return;
        in = *it;
    }
    std::vector<std::pair<SeriesKey, std::vector<trading::data::DataEvent>>> events;
    QVector<SeriesKey> changed;
    std::lock_guard lock(m_);
    for (auto& e : entries_) {
        if (e.key.instrument != lb.instrument || e.refs <= 0 || !e.snap) continue;
        const BarRec& m = lb.bar;
        const bool intraday = interval_intraday(e.key.interval);
        Millis start, end;
        if (intraday) {
            if (m.t < e.history_cutoff) continue;  // already part of history
            const qint64 len = qint64(interval_minutes(e.key.interval)) * 60000;
            if (e.snap->clock_aligned) {
                const auto z = cal_.zone(cal_.sessions(in.exchange).timezone);
                const std::int64_t local = z->utc_to_local(m.t);
                start = trading::time::floor_div(local, len) * len - (local - m.t);
                end = start + len;
            } else {
                const auto cal = cal_.calendar(in.exchange, e.key.session);
                const auto inst = cal.instance_at(m.t);
                if (!inst) continue;  // outside the selected session
                start = inst->start + ((m.t - inst->start) / len) * len;
                end = std::min(start + len, inst->end);
            }
        } else {
            const QDate td = cal_.trading_date(in.exchange, m.t);
            start = cal_.daily_bar_time(in.exchange, td);
            end = start + kDay;
            if (e.key.interval != Interval::D1 && !e.snap->bars.isEmpty()) {
                const auto& lastb = e.snap->bars.back();
                const qint64 span = e.key.interval == Interval::W1 ? 7 * kDay : 31 * kDay;
                if (m.t >= lastb.t && m.t < lastb.t + span) start = lastb.t;
            }
        }
        double fx = 1.0;
        if (!e.key.fx.isEmpty() && live_rate_) {
            fx = live_rate_(in.currency, e.key.fx);
            if (!std::isfinite(fx)) continue;  // no rate: never assume 1.0
        }
        BarRec mm = m;
        mm.o *= fx;
        mm.h *= fx;
        mm.l *= fx;
        mm.c *= fx;
        mm.status = 1;
        const BarRec* hist_last = e.snap->bars.isEmpty() ? nullptr : &e.snap->bars.back();
        std::vector<trading::data::DataEvent> evs;
        auto& lbs = e.live_bars;
        bool is_new = false;
        if (lbs.isEmpty() || lbs.back().t != start) {
            if (!lbs.isEmpty()) {
                lbs.back().status = 1;
                evs.push_back({trading::data::DataEventType::BarClose, to_ntf(lbs.back(), true)});
            }
            BarRec nb;
            nb.t = start;
            nb.t_end = end;
            nb.status = 1;
            e.bucket_minutes.clear();
            e.bucket_base_valid = false;
            if (lbs.isEmpty() && hist_last && hist_last->t == start) {
                e.live_merge_last = true;
                e.bucket_base = *hist_last;
                e.bucket_base_valid = true;
            }
            lbs.push_back(nb);
            is_new = true;
        }
        e.bucket_minutes[mm.t] = mm;  // the latest version of each minute
        BarRec& cur = lbs.back();
        bool first = true;
        if (e.bucket_base_valid) {
            cur.o = e.bucket_base.o;
            cur.h = e.bucket_base.h;
            cur.l = e.bucket_base.l;
            cur.c = e.bucket_base.c;
            cur.v = e.bucket_base.v;
            first = false;
        }
        const bool add_volume = intraday || !e.bucket_base_valid;  // daily history volume already covers today so far
        for (const auto& x : e.bucket_minutes) {
            if (first) {
                cur.o = x.o;
                cur.h = x.h;
                cur.l = x.l;
                cur.v = x.v;
                first = false;
            } else {
                cur.h = std::max(cur.h, x.h);
                cur.l = std::min(cur.l, x.l);
                if (add_volume && std::isfinite(x.v)) cur.v = (std::isfinite(cur.v) ? cur.v : 0) + x.v;
            }
            cur.c = x.c;
        }
        evs.push_back({is_new ? trading::data::DataEventType::BarOpen : trading::data::DataEventType::BarUpdate, to_ntf(cur, false)});
        auto s = std::make_shared<BarSeries>(*e.snap);
        s->tail = lbs;
        s->replace_last = e.live_merge_last;
        s->revision = revision_++;
        e.snap = s;
        changed.push_back(e.key);
        events.push_back({e.key, std::move(evs)});
    }
    for (auto& [k, evs] : events)
        for (auto& [id, ks] : live_sinks_)
            if (ks.first == k)
                for (const auto& ev : evs) ks.second(ev);
    if (!changed.isEmpty()) {
        QPointer<HistoryService> self(this);
        QMetaObject::invokeMethod(this, [self, changed] {
            if (!self) return;
            for (const auto& k : changed) Q_EMIT self->series_live(k);
        }, Qt::QueuedConnection);
    }
}

// ================================================================ LiveBarBuilder
LiveBarBuilder::LiveBarBuilder(hub::DataHub& hub, store::MarketStore& store, QObject* parent)
    : QObject(parent), hub_(hub), store_(store) {}

void LiveBarBuilder::track(InstrumentId id) {
    std::lock_guard lock(m_);
    if (subs_.count(id)) return;
    subs_.emplace(id, hub_.subscribe_direct(hub::TradeTopic{id}, [this](const hub::TradeEvent& e) { on_trade(e); }));
}

void LiveBarBuilder::untrack(InstrumentId id) {
    std::lock_guard lock(m_);
    subs_.erase(id);
    current_.remove(id);
}

void LiveBarBuilder::on_trade(const hub::TradeEvent& e) {
    if (!std::isfinite(e.price) || e.price <= 0) return;
    const Millis minute = (e.time / 60000) * 60000;
    hub::LiveBar closed;
    bool have_closed = false;
    hub::LiveBar cur;
    {
        std::lock_guard lock(m_);
        auto& b = current_[e.instrument];
        if (b.t != minute) {
            if (b.t != 0 && minute > b.t) {
                closed.instrument = e.instrument;
                closed.bar = b;
                closed.closed = true;
                have_closed = true;
            } else if (b.t != 0 && minute < b.t) {
                return;  // out of order trade for a closed minute
            }
            b = BarRec{};
            b.t = minute;
            b.t_end = minute + 60000;
            b.o = b.h = b.l = b.c = e.price;
            b.v = std::isfinite(e.size) ? e.size : kNaN;
            b.status = 1;
        } else {
            b.h = std::max(b.h, e.price);
            b.l = std::min(b.l, e.price);
            b.c = e.price;
            if (std::isfinite(e.size)) b.v = (std::isfinite(b.v) ? b.v : 0) + e.size;
        }
        cur.instrument = e.instrument;
        cur.bar = b;
    }
    if (have_closed) {
        store_.write_bars(e.instrument, SourceInterval::M1, {closed.bar});
        hub_.publish(hub::LiveBarTopic{e.instrument}, closed);
    }
    hub_.publish(hub::LiveBarTopic{e.instrument}, cur);
}

// ================================================================ QuoteService
QuoteService::QuoteService(hub::DataHub& hub, HistoryService& history, market::MarketCalendar& cal, QObject* parent)
    : QObject(parent), hub_(hub), history_(history), cal_(cal) {
    connect(&history_, &HistoryService::series_updated, this, [this](const SeriesKey& k, bool) {
        auto it = w_.find(k.instrument);
        if (k.interval == Interval::D1 && it != w_.end() && it->second.daily == k) refresh_from_daily(k.instrument);
    });
}

void QuoteService::watch(const Instrument& in) {
    auto& w = w_[in.id];
    if (w.refs++ > 0) return;
    w.in = in;
    w.snap.instrument = in.id;
    w.daily = SeriesKey{in.id, Interval::D1, SessionMode::Regular, AdjustMode::Raw, {}};
    history_.open(w.daily);
    const InstrumentId id = in.id;
    w.trade = hub_.subscribe(hub::TradeTopic{id}, this, [this, id](const hub::TradeEvent& e) {
        auto it = w_.find(id);
        if (it == w_.end()) return;
        auto& s = it->second.snap;
        s.last = e.price;
        s.time = e.time;
        if (!std::isfinite(s.high) || e.price > s.high) s.high = e.price;
        if (!std::isfinite(s.low) || e.price < s.low) s.low = e.price;
        s.live = true;
        s.stale = false;
        s.delay_minutes = 0;
        s.source = e.synthetic ? "demo" : "ws";
        publish(id);
    }, hub::Throttle::latest(100));
    refresh_from_daily(id);
}

void QuoteService::unwatch(InstrumentId id) {
    auto it = w_.find(id);
    if (it == w_.end()) return;
    if (--it->second.refs > 0) return;
    history_.close(it->second.daily);
    w_.erase(it);
}

std::optional<hub::QuoteSnapshot> QuoteService::snapshot(InstrumentId id) const {
    auto it = w_.find(id);
    if (it == w_.end()) return std::nullopt;
    return it->second.snap;
}

void QuoteService::refresh_from_daily(InstrumentId id) {
    auto it = w_.find(id);
    if (it == w_.end()) return;
    auto snap = history_.snapshot(it->second.daily);
    if (!snap || snap->bars.isEmpty()) return;
    const auto& bars = snap->bars;
    const BarRec& last = bars.back();
    auto& s = it->second.snap;
    s.open = last.o;
    s.session_open_time = last.t;
    if (!s.live || !std::isfinite(s.last)) {
        s.last = last.c;
        s.time = last.status == 0 ? last.t_end : QDateTime::currentMSecsSinceEpoch();
        s.source = it->second.in.synthetic ? "demo" : "store";
    }
    if (!std::isfinite(s.high) || last.h > s.high) s.high = last.h;
    if (!std::isfinite(s.low) || last.l < s.low) s.low = last.l;
    s.volume = last.v;
    s.previous_close = bars.size() >= 2 ? bars[bars.size() - 2].c : kNaN;
    publish(id);
}

void QuoteService::apply_delayed(InstrumentId id, double open, double high, double low, double last, double volume,
                                 double previous_close, Millis time, int delay_minutes) {
    auto it = w_.find(id);
    if (it == w_.end()) return;
    auto& s = it->second.snap;
    if (s.live) return;  // a live slot wins over delayed polling
    if (std::isfinite(open)) s.open = open;
    if (std::isfinite(high)) s.high = high;
    if (std::isfinite(low)) s.low = low;
    if (std::isfinite(last)) s.last = last;
    s.volume = volume;
    if (std::isfinite(previous_close)) s.previous_close = previous_close;
    s.time = time;
    s.delay_minutes = delay_minutes;
    s.source = "delayed";
    s.stale = QDateTime::currentMSecsSinceEpoch() - time > 3LL * 3600000;
    publish(id);
}

void QuoteService::publish(InstrumentId id) {
    auto it = w_.find(id);
    if (it == w_.end()) return;
    hub_.publish(hub::SnapshotTopic{id}, it->second.snap);
}

// ================================================================ LocalApi
std::optional<Instrument> LocalApi::find(const QString& symbol) const { return master_.resolve(symbol); }

QJsonArray LocalApi::eod(const QString& symbol, const QDate& from, const QDate& to, QChar period) const {
    QJsonArray out;
    auto in = find(symbol);
    if (!in) return out;
    const Millis a = cal_.daily_bar_time(in->exchange, from);
    const Millis b = cal_.daily_bar_time(in->exchange, to.addDays(1));
    auto bars = store_.read_bars(in->id, SourceInterval::D1, a, b);
    if (period == 'w' || period == 'm') {
        const auto z = cal_.zone(cal_.sessions(in->exchange).timezone);
        bars = aggregate_calendar(bars, period == 'w', z.get());
    }
    for (const auto& x : bars) {
        QJsonObject o;
        o["date"] = cal_.trading_date(in->exchange, x.t).toString(Qt::ISODate);
        o["open"] = x.o;
        o["high"] = x.h;
        o["low"] = x.l;
        o["close"] = x.c;
        o["adjusted_close"] = std::isfinite(x.adj_c) ? QJsonValue(x.adj_c) : QJsonValue(x.c);
        o["volume"] = std::isfinite(x.v) ? QJsonValue(x.v) : QJsonValue();
        out.append(o);
    }
    return out;
}

QJsonArray LocalApi::intraday(const QString& symbol, const QString& interval, qint64 from_s, qint64 to_s) const {
    QJsonArray out;
    auto in = find(symbol);
    if (!in) return out;
    const SourceInterval iv = interval == "5m" ? SourceInterval::M5 : interval == "1h" ? SourceInterval::H1 : SourceInterval::M1;
    const auto z = cal_.zone(cal_.sessions(in->exchange).timezone);
    for (const auto& x : store_.read_bars(in->id, iv, from_s * 1000, to_s * 1000)) {
        QJsonObject o;
        o["timestamp"] = static_cast<qint64>(x.t / 1000);
        o["gmtoffset"] = 0;
        o["datetime"] = QDateTime::fromMSecsSinceEpoch(x.t, QTimeZone::UTC).toString("yyyy-MM-dd HH:mm:ss");
        o["open"] = x.o;
        o["high"] = x.h;
        o["low"] = x.l;
        o["close"] = x.c;
        o["volume"] = std::isfinite(x.v) ? QJsonValue(x.v) : QJsonValue();
        o["provisional"] = x.status == 1;
        out.append(o);
    }
    return out;
}

QJsonObject LocalApi::real_time(const QString& symbol) const {
    QJsonObject o;
    auto in = find(symbol);
    if (!in) return o;
    o["code"] = in->symbol();
    std::optional<BarRec> m1 = store_.last_bar(in->id, SourceInterval::M1);
    std::optional<BarRec> d1 = store_.last_bar(in->id, SourceInterval::D1);
    const BarRec* b = m1 && (!d1 || m1->t > d1->t) ? &*m1 : (d1 ? &*d1 : nullptr);
    if (!b) return o;
    o["timestamp"] = static_cast<qint64>(b->t_end / 1000);
    o["close"] = b->c;
    if (d1) {
        o["open"] = d1->o;
        o["high"] = d1->h;
        o["low"] = d1->l;
        o["volume"] = std::isfinite(d1->v) ? QJsonValue(d1->v) : QJsonValue();
    }
    o["delayed"] = true;
    o["stale"] = QDateTime::currentMSecsSinceEpoch() - b->t_end > 3LL * 3600000;
    return o;
}

QJsonArray LocalApi::exchange_symbol_list(const QString& exchange) const {
    QJsonArray out;
    for (const auto& i : store_.search("*", 100000, store::SearchFilter{exchange, {}})) {
        out.append(QJsonObject{{"Code", i.code}, {"Name", i.name}, {"Country", i.country}, {"Exchange", i.exchange},
                               {"Currency", i.currency}, {"Type", i.type}, {"Isin", i.isin}});
    }
    return out;
}

QJsonArray LocalApi::search(const QString& query, int limit) const {
    QJsonArray out;
    for (const auto& i : store_.search(master_.normalise(query), limit))
        out.append(QJsonObject{{"Code", i.code}, {"Exchange", i.exchange}, {"Name", i.name}, {"Type", i.type},
                               {"Country", i.country}, {"Currency", i.currency}, {"ISIN", i.isin}});
    return out;
}

QJsonArray LocalApi::splits(const QString& symbol, const QDate& from, const QDate& to) const {
    QJsonArray out;
    auto in = find(symbol);
    if (!in) return out;
    for (const auto& s : store_.splits(in->id)) {
        const QDate d = QDate::fromString(s.date, Qt::ISODate);
        if (d < from || d > to) continue;
        out.append(QJsonObject{{"date", s.date}, {"split", QString("%1/%2").arg(s.numerator, 0, 'f', 6).arg(s.denominator, 0, 'f', 6)}});
    }
    return out;
}

QJsonArray LocalApi::div(const QString& symbol, const QDate& from, const QDate& to) const {
    QJsonArray out;
    auto in = find(symbol);
    if (!in) return out;
    for (const auto& d : store_.dividends(in->id)) {
        const QDate x = QDate::fromString(d.ex_date, Qt::ISODate);
        if (x < from || x > to) continue;
        out.append(QJsonObject{{"date", d.ex_date}, {"value", d.value}, {"unadjustedValue", d.unadjusted},
                               {"currency", d.currency}, {"paymentDate", d.payment_date}});
    }
    return out;
}

QJsonObject LocalApi::coverage(const QString& symbol) const {
    QJsonObject o;
    auto in = find(symbol);
    if (!in) return o;
    o["code"] = in->symbol();
    for (auto iv : {SourceInterval::M1, SourceInterval::M5, SourceInterval::H1, SourceInterval::D1}) {
        QJsonArray arr;
        for (const auto& c : store_.coverage(in->id, iv)) {
            arr.append(QJsonObject{{"from", QDateTime::fromMSecsSinceEpoch(c.from, QTimeZone::UTC).toString(Qt::ISODate)},
                                   {"to", QDateTime::fromMSecsSinceEpoch(c.to, QTimeZone::UTC).toString(Qt::ISODate)},
                                   {"status", QString(c.status == 0 ? "final" : "provisional")}});
        }
        QJsonObject x;
        x["ranges"] = arr;
        x["bars"] = static_cast<qint64>(store_.bar_count(in->id, iv));
        o[source_name(iv)] = x;
    }
    return o;
}

}  // namespace swa::history
