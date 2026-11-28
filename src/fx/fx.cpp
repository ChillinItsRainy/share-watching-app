// SPDX-License-Identifier: Apache-2.0
#include "fx/fx.hpp"

#include <QDateTime>
#include <QLocale>

#include <cmath>

#include "store/stores.hpp"

namespace swa::fx {

std::optional<MinorUnit> minor_unit(const QString& code) {
    if (code == "GBX" || code == "GBp" || code == "GBx") return MinorUnit{"GBP", 100.0};
    if (code == "ZAc" || code == "ZAC") return MinorUnit{"ZAR", 100.0};
    if (code == "ILA" || code == "ILa") return MinorUnit{"ILS", 100.0};
    if (code == "USX" || code == "USc") return MinorUnit{"USD", 100.0};
    return std::nullopt;
}

QString major_of(const QString& code) {
    if (auto m = minor_unit(code)) return m->major;
    return code.toUpper();
}

double major_factor(const QString& code) {
    if (auto m = minor_unit(code)) return 1.0 / m->divisor;
    return 1.0;
}

bool usd_pair_is_direct(const QString& major) {
    static const QSet<QString> direct = {"EUR", "GBP", "AUD", "NZD", "XAU", "XAG"};
    return direct.contains(major);
}

QString usd_pair(const QString& major) { return usd_pair_is_direct(major) ? major + "USD" : "USD" + major; }

FxService::FxService(hub::DataHub& hub, history::HistoryService& history, market::InstrumentMaster& master,
                     store::MarketStore& store, QObject* parent)
    : QObject(parent), hub_(hub), history_(history), master_(master), store_(store) {
    const QString loc = QLocale::system().currencySymbol(QLocale::CurrencyIsoCode);
    if (loc.size() == 3) base_ = loc;
    connect(&history_, &history::HistoryService::series_updated, this, [this](const SeriesKey& k, bool) {
        std::lock_guard lock(m_);
        for (auto id : pair_ids_)
            if (id == k.instrument) {
                QMetaObject::invokeMethod(this, [this] { Q_EMIT history_changed(); }, Qt::QueuedConnection);
                break;
            }
    });
}

QString FxService::base_currency() const {
    std::lock_guard lock(m_);
    return base_;
}

void FxService::set_base_currency(const QString& ccy) {
    {
        std::lock_guard lock(m_);
        base_ = major_of(ccy);
    }
    need(ccy);
    Q_EMIT rates_changed();
}

InstrumentId FxService::pair_instrument(const QString& pair) {
    {
        std::lock_guard lock(m_);
        auto it = pair_ids_.find(pair);
        if (it != pair_ids_.end()) return *it;
    }
    Instrument in;
    in.code = pair;
    in.exchange = "FOREX";
    in.type = "Currency";
    in.currency = pair.right(3);
    in.name = pair.left(3) + "/" + pair.right(3);
    InstrumentId id = 0;
    if (auto existing = master_.resolve(pair + ".FOREX")) id = existing->id;
    else id = master_.ensure(in);
    std::lock_guard lock(m_);
    pair_ids_[pair] = id;
    return id;
}

void FxService::need(const QString& currency) {
    const QString major = major_of(currency);
    if (major.isEmpty() || major == "USD") return;
    bool first = false;
    {
        std::lock_guard lock(m_);
        first = refs_[major]++ == 0;
    }
    if (!first) return;
    const QString pair = usd_pair(major);
    const InstrumentId id = pair_instrument(pair);
    history_.open(SeriesKey{id, Interval::D1, SessionMode::Regular, AdjustMode::Raw, {}});
    auto sub = hub_.subscribe(hub::FxTopic{pair}, this, [this](const hub::FxRate& r) {
        {
            std::lock_guard lock(m_);
            live_[r.pair] = r;
        }
        Q_EMIT rates_changed();
    }, hub::Throttle::latest(250), hub::FxDemand);
    std::lock_guard lock(m_);
    subs_.emplace(pair, std::move(sub));
}

void FxService::release(const QString& currency) {
    const QString major = major_of(currency);
    std::lock_guard lock(m_);
    auto it = refs_.find(major);
    if (it == refs_.end()) return;
    if (--*it <= 0) {
        refs_.erase(it);
        subs_.erase(usd_pair(major));
    }
}

Rate FxService::usd_leg_live(const QString& major) const {
    if (major == "USD") return Rate{1.0, QDateTime::currentMSecsSinceEpoch(), "identity", false};
    const QString pair = usd_pair(major);
    std::lock_guard lock(m_);
    auto it = live_.find(pair);
    Rate r;
    if (it != live_.end() && std::isfinite(it->mid) && it->mid > 0) {
        r.value = usd_pair_is_direct(major) ? it->mid : 1.0 / it->mid;
        r.time = it->time;
        r.source = it->source;
        r.stale = QDateTime::currentMSecsSinceEpoch() - it->time > stale_after_ms_;
        return r;
    }
    // Fall back to the last stored daily close (labelled "eod").
    auto pid = pair_ids_.find(pair);
    if (pid == pair_ids_.end()) return r;
    auto last = store_.last_bar(*pid, SourceInterval::D1);
    if (!last || !(last->c > 0)) return r;
    r.value = usd_pair_is_direct(major) ? last->c : 1.0 / last->c;
    r.time = last->t;
    r.source = "eod";
    r.stale = true;
    return r;
}

Rate FxService::live(const QString& from, const QString& to) const {
    const QString a = major_of(from), b = major_of(to);
    const double unit = major_factor(from) / major_factor(to);
    if (a == b) return Rate{unit, QDateTime::currentMSecsSinceEpoch(), "identity", false};
    const Rate ra = usd_leg_live(a), rb = usd_leg_live(b);
    if (!ra.valid() || !rb.valid()) return Rate{};
    Rate r;
    r.value = unit * ra.value / rb.value;
    r.time = std::min(ra.time, rb.time);
    r.source = ra.source == "identity" ? rb.source : ra.source;
    r.stale = ra.stale || rb.stale;
    return r;
}

double FxService::convert_live(double amount, const QString& from, const QString& to) const {
    const Rate r = live(from, to);
    return r.valid() ? amount * r.value : kNaN;
}

QVector<BarRec> FxService::usd_leg_daily(const QString& major, Millis from) const {
    InstrumentId id = 0;
    {
        std::lock_guard lock(m_);
        auto it = pair_ids_.find(usd_pair(major));
        if (it == pair_ids_.end()) return {};
        id = *it;
    }
    return store_.read_bars(id, SourceInterval::D1, from, std::numeric_limits<Millis>::max());
}

Rate FxService::historical(const QString& from, const QString& to, Millis t) const {
    const QString a = major_of(from), b = major_of(to);
    const double unit = major_factor(from) / major_factor(to);
    if (a == b) return Rate{unit, t, "identity", false};
    auto leg = [&](const QString& m) -> double {
        if (m == "USD") return 1.0;
        auto bars = usd_leg_daily(m, t - 10LL * 86400000);
        double v = kNaN;
        for (const auto& x : bars) {
            if (x.t > t) break;
            v = x.c;
        }
        if (!(v > 0)) return kNaN;
        return usd_pair_is_direct(m) ? v : 1.0 / v;
    };
    const double ra = leg(a), rb = leg(b);
    if (!std::isfinite(ra) || !std::isfinite(rb)) return Rate{};
    return Rate{unit * ra / rb, t, "eod", false};
}

history::Converter FxService::converter() {
    return [this](const Instrument& in, const QString& target, bool intraday, QVector<BarRec>& bars, QString& notice) {
        const QString a = major_of(in.currency), b = major_of(target);
        const double unit = major_factor(in.currency) / major_factor(target);
        if (a == b) {
            if (unit != 1.0)
                for (auto& x : bars) {
                    x.o *= unit;
                    x.h *= unit;
                    x.l *= unit;
                    x.c *= unit;
                }
            return true;
        }
        if (bars.isEmpty()) return true;
        need(a);
        need(b);
        const Millis from = bars.front().t - 10LL * 86400000;
        auto load = [&](const QString& m) {
            QVector<QPair<Millis, double>> v;
            if (m == "USD") return v;
            for (const auto& x : usd_leg_daily(m, from)) v.push_back({x.t, usd_pair_is_direct(m) ? x.c : 1.0 / x.c});
            return v;
        };
        const auto la = load(a), lb = load(b);
        auto at = [](const QVector<QPair<Millis, double>>& v, Millis t, bool usd, int& idx) -> double {
            if (usd) return 1.0;
            while (idx + 1 < v.size() && v[idx + 1].first <= t) ++idx;
            if (idx < 0 || idx >= v.size() || v[idx].first > t) return kNaN;
            return v[idx].second;
        };
        int ia = la.isEmpty() ? -1 : 0, ib = lb.isEmpty() ? -1 : 0;
        QVector<BarRec> out;
        out.reserve(bars.size());
        int missing = 0;
        for (auto x : bars) {
            // Daily and above: the FX close at the bar's close; intraday: the previous daily close (approx.).
            const Millis when = intraday ? x.t - 1 : x.t_end - 1;
            const double r = at(la, when, a == "USD", ia) / at(lb, when, b == "USD", ib);
            if (!std::isfinite(r)) {
                ++missing;
                continue;
            }
            const double f = unit * r;
            x.o *= f;
            x.h *= f;
            x.l *= f;
            x.c *= f;
            out.push_back(x);
        }
        bars = std::move(out);
        if (missing) notice = QString("%1 bars without a conversion rate are omitted").arg(missing);
        if (intraday) notice = notice.isEmpty() ? "approx. (daily FX)" : notice + "; approx. (daily FX)";
        return missing == 0;
    };
}

history::LiveRate FxService::live_rate_fn() {
    return [this](const QString& from, const QString& to) { return live(from, to).value; };
}

}  // namespace swa::fx
