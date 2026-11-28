// SPDX-License-Identifier: Apache-2.0
#include "demo/demo.hpp"

#include <QDateTime>
#include <QRandomGenerator>
#include <QtConcurrent/QtConcurrentRun>

#include <cmath>
#include <random>

namespace swa::demo {

namespace {
constexpr std::int64_t kDayMs = 86400000;
constexpr int kHistoryDays = 760;

std::uint64_t hash_str(const QString& s) {
    std::uint64_t h = 1469598103934665603ULL;
    for (QChar c : s) {
        h ^= c.unicode();
        h *= 1099511628211ULL;
    }
    return h;
}

double ushape(double f) {  // intraday volume profile over the regular session, f in [0, 1]
    return 0.6 + 2.2 * std::pow(2.0 * f - 1.0, 2.0);
}
}  // namespace

QVector<DemoSpec> DemoMarket::specs() {
    return {
        {"DEMO1", "US", "Demo Industries Inc (synthetic)", "Common Stock", "USD", 152.40, 0.28, 0.06, 18000},
        {"DEMO2", "US", "Demo Technologies Inc (synthetic)", "Common Stock", "USD", 418.00, 0.35, 0.10, 9000},
        {"DEMOETF", "US", "Demo Total Market ETF (synthetic)", "ETF", "USD", 265.00, 0.16, 0.07, 22000},
        {"DEMOUK", "LSE", "Demo Holdings plc (synthetic)", "Common Stock", "GBX", 2450.0, 0.22, 0.04, 15000},
        {"DEMOWLD", "LSE", "Demo FTSE All-World UCITS ETF Distributing (synthetic)", "ETF", "GBX", 11240.0, 0.14, 0.07, 6000},
        {"DEMODE", "XETRA", "Demo Werke AG (synthetic)", "Common Stock", "EUR", 88.50, 0.25, 0.05, 12000},
        {"DEMOBTC-USD", "CC", "Demo Coin / US Dollar (synthetic)", "Crypto", "USD", 64250.0, 0.60, 0.15, 40},
        {"GBPUSD", "FOREX", "British Pound / US Dollar (synthetic demo rate)", "Currency", "USD", 1.2710, 0.07, 0.0, 0},
        {"EURUSD", "FOREX", "Euro / US Dollar (synthetic demo rate)", "Currency", "USD", 1.0850, 0.07, 0.0, 0},
        {"USDJPY", "FOREX", "US Dollar / Japanese Yen (synthetic demo rate)", "Currency", "JPY", 151.20, 0.09, 0.0, 0},
    };
}

DemoMarket::DemoMarket(hub::DataHub& hub, market::MarketCalendar& calendar, QObject* parent)
    : QObject(parent), hub_(hub), cal_(calendar) {
    timer_.setInterval(500);
    connect(&timer_, &QTimer::timeout, this, &DemoMarket::tick);
}

QVector<Instrument> DemoMarket::instruments() const {
    QVector<Instrument> out;
    for (const auto& s : specs()) {
        Instrument i;
        i.code = s.code;
        i.exchange = s.exchange;
        i.name = s.name;
        i.type = s.type;
        i.currency = s.currency;
        i.country = s.exchange == "US" ? "USA" : s.exchange == "LSE" ? "UK" : s.exchange == "XETRA" ? "Germany" : "Unknown";
        i.synthetic = true;
        out.push_back(i);
    }
    return out;
}

int DemoMarket::max_range_days(SourceInterval iv) const {
    switch (iv) {
        case SourceInterval::M1: return 120;
        case SourceInterval::M5: return 600;
        default: return 7200;
    }
}

DemoMarket::Model& DemoMarket::model(const QString& symbol) {
    std::lock_guard lock(mu_);
    auto it = models_.find(symbol);
    if (it != models_.end()) return it->second;
    Model m;
    for (const auto& s : specs())
        if (s.code + "." + s.exchange == symbol) m.spec = s;
    if (m.spec.code.isEmpty()) m.spec = specs().front();
    const auto sess = cal_.sessions(m.spec.exchange);
    const auto zone = cal_.zone(sess.timezone);
    const auto& ext = sess.extended.segments.empty() ? sess.regular : sess.extended;
    const std::int64_t today = trading::time::floor_div(zone->utc_to_local(QDateTime::currentMSecsSinceEpoch()), kDayMs);
    double price = m.spec.start_price;
    std::mt19937_64 drift_rng(hash_str(symbol) ^ 0xD1B54A32D192ED03ULL);
    std::normal_distribution<double> nd(0.0, 1.0);
    for (std::int64_t d = today - kHistoryDays; d <= today; ++d) {
        const int wd = trading::time::weekday_from_days(d);
        if (!(ext.day_mask & (1u << wd))) continue;
        Day day;
        day.day = d;
        day.seed = hash_str(symbol) ^ (static_cast<std::uint64_t>(d) * 0x9E3779B97F4A7C15ULL);
        const int ext_start = ext.segments.front().start_minute;
        const int ext_end = ext.segments.back().end_minute;
        day.start = zone->local_to_utc(d * kDayMs + std::int64_t(ext_start) * 60000);
        day.minutes = ext_end - ext_start;
        const int reg_start = sess.regular.segments.front().start_minute;
        const int reg_end = sess.regular.segments.back().end_minute;
        day.reg_start = zone->local_to_utc(d * kDayMs + std::int64_t(reg_start) * 60000);
        day.reg_end = zone->local_to_utc(d * kDayMs + std::int64_t(reg_end) * 60000);
        // Overnight gap.
        price *= std::exp(0.004 * nd(drift_rng) * std::sqrt(m.spec.annual_vol / 0.25));
        day.open = price;
        m.days.push_back(day);
        QVector<BarRec> mins;
        day_minutes(m, m.days.back(), mins);
        Day& dd = m.days.back();
        dd.close = mins.isEmpty() ? price : mins.back().c;
        price = dd.close;
        BarRec dbar;
        bool first = true;
        for (const auto& b : mins) {
            if (b.t < dd.reg_start || b.t >= dd.reg_end) continue;
            if (first) {
                dbar.o = b.o;
                dbar.h = b.h;
                dbar.l = b.l;
                dbar.v = 0;
                first = false;
            }
            dbar.h = std::max(dbar.h, b.h);
            dbar.l = std::min(dbar.l, b.l);
            dbar.c = b.c;
            dbar.v += std::isfinite(b.v) ? b.v : 0;
        }
        if (first) dbar = mins.isEmpty() ? BarRec{} : mins.front();
        dbar.t = cal_.daily_bar_time(m.spec.exchange, QDate::fromJulianDay(d + 2440588));
        dbar.t_end = dbar.t + kDayMs;
        dd.daily = dbar;
    }
    std::lock_guard lock2(mu_);
    return models_.emplace(symbol, std::move(m)).first->second;
}

void DemoMarket::day_minutes(const Model& m, const Day& d, QVector<BarRec>& out) const {
    std::mt19937_64 rng(d.seed);
    std::normal_distribution<double> nd(0.0, 1.0);
    std::uniform_real_distribution<double> ud(0.0, 1.0);
    const bool fx = m.spec.exchange == "FOREX";
    const double per_day = fx || m.spec.exchange == "CC" ? 1440.0 : 390.0;
    const double sigma = m.spec.annual_vol / std::sqrt(252.0 * per_day);
    const double mu = m.spec.drift / (252.0 * per_day);
    double p = d.open;
    const double reg_len = std::max<double>(1.0, (d.reg_end - d.reg_start) / 60000.0);
    out.reserve(out.size() + d.minutes);
    for (int k = 0; k < d.minutes; ++k) {
        BarRec b;
        b.t = d.start + std::int64_t(k) * 60000;
        b.t_end = b.t + 60000;
        const bool regular = b.t >= d.reg_start && b.t < d.reg_end;
        const double s = regular ? sigma : sigma * 0.35;
        b.o = p;
        b.c = p * std::exp(mu + s * nd(rng));
        const double wig = std::fabs(s * nd(rng)) * 0.6;
        b.h = std::max(b.o, b.c) * std::exp(wig);
        b.l = std::min(b.o, b.c) * std::exp(-std::fabs(s * nd(rng)) * 0.6);
        if (m.spec.base_volume > 0) {
            const double f = regular ? (b.t - d.reg_start) / 60000.0 / reg_len : 0.0;
            const double base = regular ? m.spec.base_volume * ushape(f) : m.spec.base_volume * 0.04;
            b.v = std::round(base * std::exp(0.5 * nd(rng)) * (0.5 + ud(rng)));
        } else {
            b.v = kNaN;  // FX has no volume
            (void)ud(rng);
        }
        b.status = 0;
        p = b.c;
        out.push_back(b);
    }
}

QVector<BarRec> DemoMarket::minute_bars(const QString& symbol, Millis from, Millis to, Millis now) {
    Model& m = model(symbol);
    QVector<BarRec> out;
    for (const auto& d : m.days) {
        if (d.start + std::int64_t(d.minutes) * 60000 <= from || d.start >= to || d.start > now) continue;
        QVector<BarRec> mins;
        day_minutes(m, d, mins);
        for (auto& b : mins) {
            if (b.t < from || b.t >= to || b.t_end > now) continue;
            b.status = (now - b.t_end) > 3LL * 3600000 && b.t_end <= d.start + std::int64_t(d.minutes) * 60000 &&
                               (d.start + std::int64_t(d.minutes) * 60000) < now
                           ? 0
                           : 1;
            out.push_back(b);
        }
    }
    return out;
}

QVector<BarRec> DemoMarket::daily_bars(const QString& symbol, Millis from, Millis to, Millis now) {
    Model& m = model(symbol);
    QVector<BarRec> out;
    for (const auto& d : m.days) {
        BarRec b = d.daily;
        if (b.t < from || b.t >= to || d.reg_start > now) continue;
        if (d.reg_end > now) {
            // Today's session in progress: aggregate the completed minutes only (provisional).
            auto mins = minute_bars(symbol, d.reg_start, d.reg_end, now);
            if (mins.isEmpty()) continue;
            b.o = mins.front().o;
            b.h = mins.front().h;
            b.l = mins.front().l;
            b.v = 0;
            for (const auto& x : mins) {
                b.h = std::max(b.h, x.h);
                b.l = std::min(b.l, x.l);
                b.c = x.c;
                b.v += std::isfinite(x.v) ? x.v : 0;
            }
            if (m.spec.base_volume <= 0) b.v = kNaN;
            b.status = 1;
        } else {
            b.status = 0;
            if (m.spec.base_volume <= 0) b.v = kNaN;
        }
        b.adj_c = b.c;
        out.push_back(b);
    }
    return out;
}

double DemoMarket::price_at(const QString& symbol, Millis t) {
    auto bars = minute_bars(symbol, t - 6 * kDayMs, t + 60000, t + 60000);
    return bars.isEmpty() ? kNaN : bars.back().c;
}

void DemoMarket::fetch(const Instrument& in, SourceInterval iv, Millis from, Millis to, int, std::function<void(market::FetchResult)> done) {
    const QString sym = in.symbol();
    (void)QtConcurrent::run([this, sym, iv, from, to, done] {
        const Millis now = QDateTime::currentMSecsSinceEpoch();
        market::FetchResult r;
        if (iv == SourceInterval::D1) {
            r.bars = daily_bars(sym, from, to, now);
        } else {
            auto mins = minute_bars(sym, from, to, now);
            if (iv == SourceInterval::M1) {
                r.bars = mins;
            } else {
                const qint64 len = qint64(source_minutes(iv)) * 60000;
                for (const auto& b : mins) {
                    const Millis bucket = (b.t / len) * len;  // clock-aligned like the vendor's 5m/1h bars
                    if (r.bars.isEmpty() || r.bars.back().t != bucket) {
                        BarRec n = b;
                        n.t = bucket;
                        n.t_end = bucket + len;
                        r.bars.push_back(n);
                    } else {
                        auto& x = r.bars.back();
                        x.h = std::max(x.h, b.h);
                        x.l = std::min(x.l, b.l);
                        x.c = b.c;
                        if (std::isfinite(b.v)) x.v = (std::isfinite(x.v) ? x.v : 0) + b.v;
                        x.status = std::max(x.status, b.status);
                    }
                }
                // Drop the incomplete last bucket.
                if (!r.bars.isEmpty() && r.bars.back().t_end > now) r.bars.removeLast();
            }
        }
        done(std::move(r));
    });
}

void DemoMarket::fetch_splits(const Instrument&, std::function<void(QVector<QPair<QString, double>>)> done) { done({}); }

void DemoMarket::search(const QString& q, int limit, std::function<void(QVector<Instrument>)> done) {
    QVector<Instrument> out;
    for (const auto& i : instruments())
        if (i.code.contains(q, Qt::CaseInsensitive) || i.name.contains(q, Qt::CaseInsensitive)) out.push_back(i);
    if (out.size() > limit) out.resize(limit);
    done(out);
}

void DemoMarket::exchange_symbols(const QString& exchange, std::function<void(QVector<Instrument>)> done) {
    QVector<Instrument> out;
    for (const auto& i : instruments())
        if (i.exchange == exchange) out.push_back(i);
    done(out);
}

void DemoMarket::set_demands(const QVector<QPair<Instrument, int>>& instruments, const QVector<QPair<QString, int>>& fx) {
    QMetaObject::invokeMethod(this, [this, instruments, fx] {
        live_.clear();
        for (const auto& [i, p] : instruments) {
            live_.push_back(i);
            id_to_symbol_[i.id] = i.symbol();
            hub_.publish(hub::FeedStatusTopic{i.id}, hub::FeedStatus{i.id, "demo", "synthetic demo feed", 0});
        }
        live_fx_.clear();
        for (const auto& [pair, p] : fx) live_fx_.push_back(pair);
        if ((!live_.isEmpty() || !live_fx_.isEmpty()) && !timer_.isActive()) timer_.start();
        if (live_.isEmpty() && live_fx_.isEmpty()) timer_.stop();
    });
}

void DemoMarket::tick() {
    const Millis now = QDateTime::currentMSecsSinceEpoch();
    const Millis minute = (now / 60000) * 60000;
    const double f = (now - minute) / 60000.0;
    auto current_bar = [&](const QString& sym) -> std::optional<BarRec> {
        Model& m = model(sym);
        const Day* day = nullptr;
        for (auto it = m.days.rbegin(); it != m.days.rend(); ++it)
            if (now >= it->start && now < it->start + std::int64_t(it->minutes) * 60000) {
                day = &*it;
                break;
            }
        if (!day) return std::nullopt;
        if (!today_cache_.contains(sym) || today_day_.value(sym) != day->day) {
            QVector<BarRec> mins;
            day_minutes(m, *day, mins);
            today_cache_[sym] = mins;
            today_day_[sym] = day->day;
        }
        const auto& mins = today_cache_[sym];
        const int k = static_cast<int>((minute - day->start) / 60000);
        if (k < 0 || k >= mins.size()) return std::nullopt;
        return mins[k];
    };
    auto path = [f](const BarRec& b) {
        const bool up = b.c >= b.o;
        const double first = up ? b.l : b.h, second = up ? b.h : b.l;
        if (f < 0.3) return b.o + (first - b.o) * (f / 0.3);
        if (f < 0.7) return first + (second - first) * ((f - 0.3) / 0.4);
        return second + (b.c - second) * ((f - 0.7) / 0.3);
    };
    for (const auto& in : live_) {
        auto b = current_bar(in.symbol());
        if (!b) continue;
        hub::TradeEvent e;
        e.instrument = in.id;
        e.price = path(*b);
        e.size = std::isfinite(b->v) ? std::max(1.0, std::round(b->v / 120.0 * (0.5 + QRandomGenerator::global()->generateDouble()))) : kNaN;
        e.time = now;
        e.market_status = "open";
        e.synthetic = true;
        hub_.publish(hub::TradeTopic{in.id}, e);
    }
    for (const auto& pair : live_fx_) {
        auto b = current_bar(pair + ".FOREX");
        if (!b) continue;
        hub::FxRate r;
        r.pair = pair;
        r.mid = path(*b);
        r.bid = r.mid * (1 - 0.00005);
        r.ask = r.mid * (1 + 0.00005);
        r.time = now;
        r.source = "demo";
        hub_.publish(hub::FxTopic{pair}, r);
    }
}

}  // namespace swa::demo
