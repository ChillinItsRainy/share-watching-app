// SPDX-License-Identifier: Apache-2.0
// swa_portfolio: transactions -> positions (FIFO / average cost), cash ledgers and valuation in the
// portfolio's base currency (design §17).
#pragma once

#include <QHash>
#include <QMap>
#include <QObject>
#include <QString>
#include <QVector>

#include <functional>

#include "base/types.hpp"
#include "store/stores.hpp"

namespace swa::fx {
class FxService;
}
namespace swa::history {
class QuoteService;
}
namespace swa::market {
class InstrumentMaster;
}
namespace swa::hub {
class DataHub;
}

namespace swa::portfolio {

struct Lot {
    Millis date{0};
    double units{0};
    double cost_major{0};  // remaining cost in the instrument's major currency (incl. fees when configured)
    double cost_base{0};   // remaining cost in the portfolio base currency
};

struct Position {
    QString symbol;
    InstrumentId instrument{0};
    QString description;
    QString currency;  // as quoted (e.g. GBX)
    double units{0};
    double cost_major{0};
    double cost_base{0};
    double avg_cost{kNaN};  // per unit, quoted units
    double realised_base{0};
    double income_base{0};
    QVector<Lot> lots;
    // valuation
    double last{kNaN};  // quoted units
    double previous_close{kNaN};
    double market_value_major{kNaN};
    double market_value_base{kNaN};
    double unrealised_base{kNaN};
    double unrealised_pct{kNaN};
    double day_change_base{kNaN};
    double weight{kNaN};
    QString status;  // live / delayed / as of ... / no price / fx missing
    bool closed() const { return std::fabs(units) < 1e-12; }
};

struct Summary {
    QString base;
    double total_value{0}, cash{0}, invested{0}, total_gl{0}, total_gl_pct{kNaN}, unrealised{0}, realised{0}, income{0},
        expenses{0}, fees{0}, day_change{0};
    bool fx_missing{false};
    bool price_missing{false};
    QMap<QString, double> cash_by_currency;  // major currency -> amount
};

struct Valuation {
    QVector<Position> positions;
    Summary summary;
    QStringList warnings;
};

using PriceFn = std::function<std::pair<double, double>(const Position&, QString* status)>;  // (last, previous close) quoted
using FxNowFn = std::function<double(const QString& from, const QString& to)>;           // quoted/major -> base factor
using FxAtFn = std::function<double(const QString& from, const QString& to, Millis t)>;

struct EngineOptions {
    QString base{"GBP"};
    bool fifo{true};
    bool include_fees{true};
    bool allow_short{false};
};

// Pure computation (unit-tested). Transactions must be date-ordered.
Valuation compute(const QVector<store::TxnRow>& txns, const EngineOptions& opt, const PriceFn& price, const FxNowFn& fx_now,
                  const FxAtFn& fx_at);
// Validates a transaction against the current holdings (sell beyond units without allow_short, etc.).
QString validate(const QVector<store::TxnRow>& txns, const store::TxnRow& candidate, const EngineOptions& opt);

class PortfolioService : public QObject {
    Q_OBJECT
public:
    PortfolioService(store::UserStore& user, store::MarketStore& market, market::InstrumentMaster& master,
                     fx::FxService& fx, history::QuoteService& quotes, hub::DataHub& hub, QObject* parent = nullptr);
    void load();
    const store::PortfolioRow& portfolio() const { return p_; }
    void save_settings(const store::PortfolioRow& p);
    const QVector<store::TxnRow>& transactions() const { return txns_; }
    QString add(store::TxnRow t);  // returns an error message or empty
    QString update(const store::TxnRow& t);
    void remove(qint64 id);
    const Valuation& valuation() const { return val_; }
    void set_live(bool on);
    bool live() const { return live_; }
    void recompute();
    // Splits in the store after a holding's purchase that have no system Split transaction yet.
    QVector<store::TxnRow> split_suggestions();

Q_SIGNALS:
    void changed();

private:
    void watch_instruments();
    store::UserStore& user_;
    store::MarketStore& market_;
    market::InstrumentMaster& master_;
    fx::FxService& fx_;
    history::QuoteService& quotes_;
    hub::DataHub& hub_;
    store::PortfolioRow p_;
    QVector<store::TxnRow> txns_;
    Valuation val_;
    bool live_{true};
    QSet<InstrumentId> watched_;
    QSet<QString> currencies_;
    QHash<InstrumentId, std::shared_ptr<void>> subs_;
};

}  // namespace swa::portfolio
