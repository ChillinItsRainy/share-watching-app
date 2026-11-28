// SPDX-License-Identifier: Apache-2.0
// swa_fx: base currency, minor units, live and historical FX with USD triangulation (design §7).
#pragma once

#include <QHash>
#include <QObject>
#include <QString>

#include <mutex>
#include <optional>

#include "base/types.hpp"
#include "history/history.hpp"
#include "hub/hub.hpp"

namespace swa::store {
class MarketStore;
}

namespace swa::fx {

struct MinorUnit {
    QString major;
    double divisor{1.0};
};
// GBX/GBp -> GBP /100, ZAc -> ZAR /100, ILA -> ILS /100, USX -> USD /100.
std::optional<MinorUnit> minor_unit(const QString& code);
QString major_of(const QString& code);
double major_factor(const QString& code);  // multiply a quoted price to get major units
// Conventional EODHD FOREX pair for a currency's USD leg: "GBPUSD" or "USDJPY".
QString usd_pair(const QString& major);
bool usd_pair_is_direct(const QString& major);  // true for XXXUSD

struct Rate {
    double value{kNaN};
    Millis time{0};
    QString source;  // ws | delayed | eod | demo | identity
    bool stale{false};
    bool valid() const { return std::isfinite(value); }
};

class FxService : public QObject {
    Q_OBJECT
public:
    FxService(hub::DataHub& hub, history::HistoryService& history, market::InstrumentMaster& master,
              store::MarketStore& store, QObject* parent = nullptr);

    QString base_currency() const;
    void set_base_currency(const QString& ccy);
    void set_stale_after(int seconds) { stale_after_ms_ = seconds * 1000LL; }

    // Registers the currencies in use (live demand for their USD legs; daily history loaded).
    void need(const QString& currency);
    void release(const QString& currency);

    // Live mid-rate conversion factor for quoted units `from` to major units `to`.
    Rate live(const QString& from, const QString& to) const;
    // Daily-close conversion factor on the trading date of `t` (or the latest before it).
    Rate historical(const QString& from, const QString& to, Millis t) const;
    double convert_live(double amount, const QString& from, const QString& to) const;

    history::Converter converter();
    history::LiveRate live_rate_fn();

Q_SIGNALS:
    void rates_changed();
    void history_changed();

private:
    Rate usd_leg_live(const QString& major) const;
    QVector<BarRec> usd_leg_daily(const QString& major, Millis from) const;
    InstrumentId pair_instrument(const QString& pair);

    hub::DataHub& hub_;
    history::HistoryService& history_;
    market::InstrumentMaster& master_;
    store::MarketStore& store_;
    QString base_{"USD"};
    qint64 stale_after_ms_{120000};
    mutable std::mutex m_;
    QHash<QString, hub::FxRate> live_;            // pair -> latest
    QHash<QString, int> refs_;                    // major currency -> refs
    std::map<QString, hub::Subscription> subs_;   // pair -> live subscription
    QHash<QString, InstrumentId> pair_ids_;
};

}  // namespace swa::fx
