// SPDX-License-Identifier: Apache-2.0
// swa_demo: offline demo mode (design §18). Synthetic, deterministic instruments and a synthetic
// live feed. Demo data lives in its own market database and is always labelled synthetic (P5).
#pragma once

#include <QHash>
#include <QObject>
#include <QTimer>
#include <QVector>

#include <map>
#include <mutex>

#include "base/types.hpp"
#include "hub/hub.hpp"
#include "market/market.hpp"

namespace swa::demo {

struct DemoSpec {
    QString code, exchange, name, type, currency;
    double start_price;
    double annual_vol;
    double drift;
    double base_volume;
};

class DemoMarket final : public QObject,
                         public market::IHistoryProvider,
                         public market::ISymbolProvider,
                         public market::ILiveProvider {
    Q_OBJECT
public:
    DemoMarket(hub::DataHub& hub, market::MarketCalendar& calendar, QObject* parent = nullptr);
    static QVector<DemoSpec> specs();
    QVector<Instrument> instruments() const;

    // IHistoryProvider
    QString id() const override { return "demo"; }
    bool available() const override { return true; }
    bool supports(SourceInterval) const override { return true; }
    int max_range_days(SourceInterval iv) const override;
    void fetch(const Instrument& in, SourceInterval iv, Millis from, Millis to, int priority,
               std::function<void(market::FetchResult)> done) override;
    void fetch_splits(const Instrument& in, std::function<void(QVector<QPair<QString, double>>)> done) override;
    // ISymbolProvider
    void search(const QString& q, int limit, std::function<void(QVector<Instrument>)> done) override;
    void exchange_symbols(const QString& exchange, std::function<void(QVector<Instrument>)> done) override;
    // ILiveProvider
    void set_demands(const QVector<QPair<Instrument, int>>& instruments, const QVector<QPair<QString, int>>& fx) override;

    // Deterministic generation (exposed for tests).
    QVector<BarRec> minute_bars(const QString& symbol, Millis from, Millis to, Millis now);
    QVector<BarRec> daily_bars(const QString& symbol, Millis from, Millis to, Millis now);
    double price_at(const QString& symbol, Millis t);

private:
    struct Day {
        std::int64_t day{0};    // local civil day
        double open{0};         // first (extended) minute open
        double close{0};        // last minute close
        Millis start{0};        // first minute (UTC)
        int minutes{0};
        Millis reg_start{0}, reg_end{0};
        std::uint64_t seed{0};
        BarRec daily;           // regular-session aggregate
    };
    struct Model {
        DemoSpec spec;
        std::vector<Day> days;
    };
    Model& model(const QString& symbol);
    void day_minutes(const Model& m, const Day& d, QVector<BarRec>& out) const;
    void tick();

    hub::DataHub& hub_;
    market::MarketCalendar& cal_;
    std::recursive_mutex mu_;
    std::map<QString, Model> models_;
    QTimer timer_;
    QVector<Instrument> live_;
    QVector<QString> live_fx_;
    QHash<InstrumentId, QString> id_to_symbol_;
    QHash<QString, QVector<BarRec>> today_cache_;
    QHash<QString, std::int64_t> today_day_;
};

}  // namespace swa::demo
