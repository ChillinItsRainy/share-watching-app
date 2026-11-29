// SPDX-License-Identifier: Apache-2.0
#include "portfolio/portfolio.hpp"

#include <QDateTime>
#include <QTimeZone>
#include <QTimer>

#include <cmath>

#include "fx/fx.hpp"
#include "history/history.hpp"
#include "hub/hub.hpp"
#include "market/market.hpp"

namespace swa::portfolio {

namespace {
double nz(double v) { return std::isfinite(v) ? v : 0.0; }
}  // namespace

QString validate(const QVector<store::TxnRow>& txns, const store::TxnRow& c, const EngineOptions& opt) {
    static const QSet<QString> types = {"buy", "sell", "income", "expense", "deposit", "withdraw", "split"};
    if (!types.contains(c.type)) return "Unknown transaction type";
    if (c.date > QDateTime::currentMSecsSinceEpoch() + 60000) return "The transaction date cannot be in the future";
    if (c.type == "buy" || c.type == "sell") {
        if (c.symbol.isEmpty()) return "A symbol is required";
        if (!(c.units > 0)) return "Units must be greater than zero";
        if (!(c.price >= 0)) return "Price per unit must be zero or more";
        if (c.fee < 0) return "The trading fee cannot be negative";
        if (c.type == "sell" && !opt.allow_short) {
            double held = 0;
            for (const auto& t : txns) {
                if ((c.id != 0 && t.id == c.id) || t.symbol != c.symbol || t.date > c.date) continue;
                if (t.type == "buy") held += t.units;
                else if (t.type == "sell") held -= t.units;
                else if (t.type == "split" && std::isfinite(t.split_ratio)) held *= t.split_ratio;
            }
            if (c.units > held + 1e-9) return QString("Cannot sell %1 units: only %2 held on that date").arg(c.units).arg(held);
        }
    } else if (c.type == "split") {
        if (!(c.split_ratio > 0)) return "A split needs a positive ratio";
    } else {
        if (!(c.amount > 0)) return "The amount must be greater than zero";
        if (c.currency.isEmpty()) return "A currency is required";
    }
    return {};
}

Valuation compute(const QVector<store::TxnRow>& txns, const EngineOptions& opt, const PriceFn& price, const FxNowFn& fx_now,
                  const FxAtFn& fx_at) {
    Valuation v;
    auto& sum = v.summary;
    sum.base = opt.base;
    QMap<QString, Position> pos;
    auto txn_fx = [&](const store::TxnRow& t, const QString& ccy) {
        if (std::isfinite(t.fx_rate) && t.fx_rate > 0) return t.fx_rate * fx::major_factor(ccy);
        const double r = fx_at(ccy, opt.base, t.date);
        if (!std::isfinite(r)) sum.fx_missing = true;
        return r;
    };
    for (const auto& t : txns) {
        if (t.type == "deposit" || t.type == "withdraw") {
            const QString m = fx::major_of(t.currency);
            sum.cash_by_currency[m] += (t.type == "deposit" ? 1 : -1) * t.amount * fx::major_factor(t.currency);
            continue;
        }
        if (t.type == "income" || t.type == "expense") {
            const QString ccy = t.currency.isEmpty() ? QStringLiteral("USD") : t.currency;
            const QString m = fx::major_of(ccy);
            const double amount_major = t.amount * fx::major_factor(ccy);
            sum.cash_by_currency[m] += (t.type == "income" ? 1 : -1) * amount_major;
            const double r = txn_fx(t, m);
            const double base_amt = std::isfinite(r) ? amount_major * r : 0.0;
            if (t.type == "income") {
                sum.income += base_amt;
                if (!t.symbol.isEmpty()) pos[t.symbol].income_base += base_amt;
            } else {
                sum.expenses += base_amt;
                if (t.subtype == "fee") sum.fees += base_amt;
            }
            continue;
        }
        Position& p = pos[t.symbol];
        if (p.symbol.isEmpty()) {
            p.symbol = t.symbol;
            p.instrument = t.instrument;
            p.description = t.description;
            p.currency = t.currency;
        }
        const QString major = fx::major_of(t.currency);
        const double mf = fx::major_factor(t.currency);
        if (t.type == "split") {
            const double r = t.split_ratio;
            for (auto& lot : p.lots) lot.units *= r;
            p.units *= r;
            continue;
        }
        // Price, total and fee are in the transaction currency (what was paid or received). Rows
        // without one are in the instrument currency, with the fee in its own (legacy) fee currency.
        const QString tccy = t.txn_currency.isEmpty() ? t.currency : t.txn_currency;
        const QString tmajor = fx::major_of(tccy);
        const double tf = fx::major_factor(tccy);
        const double gross_t = t.units * t.price * tf;  // transaction currency, major units
        const double fee_t = t.txn_currency.isEmpty() ? t.fee * fx::major_factor(t.fee_currency.isEmpty() ? t.currency : t.fee_currency)
                                                      : t.fee * tf;
        // Transaction currency (major) -> base; and -> the instrument's major currency for its cost.
        const double rate = txn_fx(t, tccy) / tf;
        double to_inst = 1.0;
        if (tmajor != major) {
            const double r = fx_at(tccy, t.currency, t.date);  // instrument units per transaction unit
            if (std::isfinite(r)) {
                to_inst = r / tf * mf;
            } else {
                to_inst = kNaN;
                sum.fx_missing = true;
            }
        }
        auto in_inst = [&](double x) { return std::isfinite(to_inst) ? x * to_inst : 0.0; };
        if (t.type == "buy") {
            sum.cash_by_currency[tmajor] -= gross_t + fee_t;
            const double cost_t = gross_t + (opt.include_fees ? fee_t : 0.0);
            const double cost_major = in_inst(cost_t);
            Lot lot{t.date, t.units, cost_major, std::isfinite(rate) ? cost_t * rate : 0.0};
            if (std::isfinite(rate)) sum.fees += fee_t * rate;
            if (opt.fifo || p.lots.isEmpty()) {
                p.lots.push_back(lot);
            } else {
                Lot& agg = p.lots.front();  // average cost keeps a single pooled lot
                agg.units += lot.units;
                agg.cost_major += lot.cost_major;
                agg.cost_base += lot.cost_base;
            }
            p.units += t.units;
        } else if (t.type == "sell") {
            sum.cash_by_currency[tmajor] += gross_t - fee_t;
            const double proceeds_t = gross_t - (opt.include_fees ? fee_t : 0.0);
            const double proceeds_base = std::isfinite(rate) ? proceeds_t * rate : 0.0;
            if (std::isfinite(rate)) sum.fees += fee_t * rate;
            double remaining = t.units, matched_base = 0, matched_major = 0;
            while (remaining > 1e-12 && !p.lots.isEmpty()) {
                Lot& lot = p.lots.front();
                const double take = std::min(remaining, lot.units);
                const double frac = lot.units > 0 ? take / lot.units : 0;
                matched_base += lot.cost_base * frac;
                matched_major += lot.cost_major * frac;
                lot.cost_base -= lot.cost_base * frac;
                lot.cost_major -= lot.cost_major * frac;
                lot.units -= take;
                remaining -= take;
                if (lot.units <= 1e-12) p.lots.removeFirst();
            }
            if (remaining > 1e-12) v.warnings << QString("%1: sold %2 units more than held").arg(t.symbol).arg(remaining);
            const double sold = t.units - remaining;
            const double realised = sold > 0 ? proceeds_base * (sold / t.units) - matched_base : 0.0;
            p.realised_base += realised;
            sum.realised += realised;
            p.units -= t.units;
        }
    }
    // Valuation.
    double invested = 0, mv_total = 0;
    for (auto it = pos.begin(); it != pos.end(); ++it) {
        Position p = it.value();
        p.cost_major = 0;
        p.cost_base = 0;
        for (const auto& l : p.lots) {
            p.cost_major += l.cost_major;
            p.cost_base += l.cost_base;
        }
        const double mf = fx::major_factor(p.currency);
        p.avg_cost = p.units > 1e-12 ? p.cost_major / p.units / mf : kNaN;
        if (!p.closed()) {
            QString status;
            auto [last, prev] = price(p, &status);
            p.last = last;
            p.previous_close = prev;
            p.status = status;
            const double rate = fx_now(p.currency, opt.base);  // quoted -> base
            if (!std::isfinite(last)) {
                sum.price_missing = true;
                p.status = status.isEmpty() ? QStringLiteral("no price") : status;
            } else {
                p.market_value_major = p.units * last * mf;
                if (std::isfinite(rate)) {
                    p.market_value_base = p.units * last * rate;
                    p.unrealised_base = p.market_value_base - p.cost_base;
                    p.unrealised_pct = p.cost_base > 0 ? 100.0 * p.unrealised_base / p.cost_base : kNaN;
                    if (std::isfinite(prev)) p.day_change_base = p.units * (last - prev) * rate;
                    mv_total += p.market_value_base;
                    sum.unrealised += p.unrealised_base;
                    sum.day_change += nz(p.day_change_base);
                } else {
                    sum.fx_missing = true;
                    p.status = "FX rate missing";
                }
            }
            invested += p.cost_base;
        }
        v.positions.push_back(p);
    }
    double cash_base = 0;
    for (auto it = sum.cash_by_currency.begin(); it != sum.cash_by_currency.end(); ++it) {
        const double r = fx_now(it.key(), opt.base);
        if (!std::isfinite(r)) {
            if (std::fabs(it.value()) > 1e-9) sum.fx_missing = true;
            continue;
        }
        cash_base += it.value() * r;
    }
    sum.cash = cash_base;
    sum.invested = invested;
    sum.total_value = mv_total + cash_base;
    sum.total_gl = sum.unrealised + sum.realised + sum.income - sum.expenses;
    sum.total_gl_pct = invested > 0 ? 100.0 * sum.total_gl / invested : kNaN;
    for (auto& p : v.positions)
        if (std::isfinite(p.market_value_base) && mv_total > 0) p.weight = 100.0 * p.market_value_base / mv_total;
    return v;
}

// ================================================================ service
PortfolioService::PortfolioService(store::UserStore& user, store::MarketStore& market, market::InstrumentMaster& master,
                                   fx::FxService& fx, history::QuoteService& quotes, hub::DataHub& hub, QObject* parent)
    : QObject(parent), user_(user), market_(market), master_(master), fx_(fx), quotes_(quotes), hub_(hub) {
    connect(&fx_, &fx::FxService::rates_changed, this, [this] {
        static QTimer* t = nullptr;
        if (!t) {
            t = new QTimer(this);
            t->setSingleShot(true);
            t->setInterval(500);
            connect(t, &QTimer::timeout, this, &PortfolioService::recompute);
        }
        if (!t->isActive()) t->start();
    });
    connect(&fx_, &fx::FxService::history_changed, this, &PortfolioService::recompute);
}

void PortfolioService::load() {
    auto ps = user_.portfolios();
    if (ps.isEmpty()) {
        store::PortfolioRow p;
        p.name = "My portfolio";
        p.base_currency = fx_.base_currency();
        p.id = user_.save_portfolio(p);
        if (p.id <= 0) qWarning() << "portfolio: could not create the default portfolio (see the database error above)";
        ps = user_.portfolios();
        if (ps.isEmpty()) return;
    }
    p_ = ps.front();
    txns_ = user_.transactions(p_.id);
    for (auto& t : txns_) {
        if (!t.symbol.isEmpty())
            if (auto in = master_.resolve(t.symbol)) t.instrument = in->id;  // ids are re-resolved (market.db is a cache)
    }
    watch_instruments();
    recompute();
}

void PortfolioService::save_settings(const store::PortfolioRow& p) {
    p_ = p;
    p_.id = user_.save_portfolio(p_);
    fx_.need(p_.base_currency);
    recompute();
}

QString PortfolioService::add(store::TxnRow t) {
    if (p_.id == 0) load();  // there is always a portfolio to add to
    t.portfolio_id = p_.id;
    EngineOptions o{p_.base_currency, p_.method != "average", p_.include_fees, p_.allow_short};
    const QString err = validate(txns_, t, o);
    if (!err.isEmpty()) return err;
    t.id = user_.save_transaction(t);
    if (t.id <= 0) return "The transaction could not be saved (see the log for the database error).";
    txns_ = user_.transactions(p_.id);
    for (auto& x : txns_)
        if (!x.symbol.isEmpty())
            if (auto in = master_.resolve(x.symbol)) x.instrument = in->id;
    watch_instruments();
    recompute();
    return {};
}

QString PortfolioService::update(const store::TxnRow& t) {
    EngineOptions o{p_.base_currency, p_.method != "average", p_.include_fees, p_.allow_short};
    const QString err = validate(txns_, t, o);
    if (!err.isEmpty()) return err;
    if (user_.save_transaction(t) <= 0) return "The transaction could not be saved (see the log for the database error).";
    txns_ = user_.transactions(p_.id);
    watch_instruments();
    recompute();
    return {};
}

void PortfolioService::remove(qint64 id) {
    user_.delete_transaction(id);
    txns_ = user_.transactions(p_.id);
    watch_instruments();
    recompute();
}

void PortfolioService::set_live(bool on) {
    live_ = on;
    watch_instruments();
    recompute();
}

void PortfolioService::watch_instruments() {
    QSet<InstrumentId> want;
    QSet<QString> ccys = {p_.base_currency};
    for (const auto& t : txns_) {
        if (t.instrument) want.insert(t.instrument);
        if (!t.currency.isEmpty()) ccys.insert(fx::major_of(t.currency));
    }
    for (auto id : watched_)
        if (!want.contains(id)) {
            quotes_.unwatch(id);
            subs_.remove(id);
        }
    for (auto id : want) {
        if (watched_.contains(id)) continue;
        if (auto in = master_.by_id(id)) {
            quotes_.watch(*in);
            auto sub = std::make_shared<hub::Subscription>(hub_.subscribe(
                hub::SnapshotTopic{id}, this, [this](const hub::QuoteSnapshot&) {
                    if (live_) recompute();
                },
                hub::Throttle::latest(1000), live_ ? hub::PortfolioDemand : hub::NoDemand));
            subs_[id] = sub;
        }
    }
    watched_ = want;
    for (const auto& c : ccys)
        if (!currencies_.contains(c)) fx_.need(c);
    for (const auto& c : currencies_)
        if (!ccys.contains(c)) fx_.release(c);  // no longer held: its FX rate is not needed
    currencies_ = ccys;
}

void PortfolioService::recompute() {
    EngineOptions o{p_.base_currency, p_.method != "average", p_.include_fees, p_.allow_short};
    auto price = [this](const Position& p, QString* status) -> std::pair<double, double> {
        auto s = quotes_.snapshot(p.instrument);
        if (!s || !std::isfinite(s->last)) {
            // Fall back to the last stored close ("as of").
            if (p.instrument) {
                if (auto b = market_.last_bar(p.instrument, SourceInterval::D1)) {
                    *status = "as of " + QDateTime::fromMSecsSinceEpoch(b->t).date().toString(Qt::ISODate);
                    return {b->c, kNaN};
                }
            }
            *status = "no price";
            return {kNaN, kNaN};
        }
        if (!live_) *status = "as of " + QDateTime::fromMSecsSinceEpoch(s->time).toString("yyyy-MM-dd HH:mm");
        else if (s->source == "ws" || s->source == "demo") *status = s->source == "demo" ? "demo live" : "live";
        else if (s->source == "delayed") *status = QString("delayed %1 min").arg(s->delay_minutes);
        else *status = "as of " + QDateTime::fromMSecsSinceEpoch(s->time).toString("yyyy-MM-dd HH:mm");
        return {s->last, s->previous_close};
    };
    auto fx_now = [this](const QString& from, const QString& to) { return fx_.live(from, to).value; };
    auto fx_at = [this](const QString& from, const QString& to, Millis t) { return fx_.historical(from, to, t).value; };
    val_ = compute(txns_, o, price, fx_now, fx_at);
    Q_EMIT changed();
}

QVector<store::TxnRow> PortfolioService::split_suggestions() {
    QVector<store::TxnRow> out;
    QSet<QString> seen;
    for (const auto& t : txns_) {
        if (t.type != "buy" || !t.instrument || seen.contains(t.symbol)) continue;
        seen.insert(t.symbol);
        for (const auto& s : market_.splits(t.instrument)) {
            const QDate d = QDate::fromString(s.date, Qt::ISODate);
            const Millis when = QDateTime(d, QTime(0, 0), QTimeZone::UTC).toMSecsSinceEpoch();
            if (when <= t.date) continue;
            const bool exists = std::any_of(txns_.begin(), txns_.end(), [&](const store::TxnRow& x) {
                return x.type == "split" && x.symbol == t.symbol && std::fabs(x.date - when) < 86400000;
            });
            if (exists) continue;
            store::TxnRow r;
            r.type = "split";
            r.symbol = t.symbol;
            r.instrument = t.instrument;
            r.description = t.description;
            r.currency = t.currency;
            r.date = when;
            r.split_ratio = s.ratio();
            r.notes = QString("Split %1:%2 from the instrument's corporate actions").arg(s.numerator).arg(s.denominator);
            out.push_back(r);
        }
    }
    return out;
}

}  // namespace swa::portfolio
