// SPDX-License-Identifier: Apache-2.0
// swa_sources: other free market-data sources that fill the gap between EODHD's published intraday
// history and the live or delayed feed (design section 5.8). Each source is described in full (what it
// covers, what kind of account or key it needs and where to get one) so the user can set it up from the
// Data sources dialog. Keys live only in the OS keychain, like the EODHD key.
#pragma once

#include <QHash>
#include <QObject>
#include <QPair>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVector>

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

#include "base/types.hpp"

class QNetworkAccessManager;

namespace swa::store {
class MarketStore;
class UserStore;
}  // namespace swa::store

namespace swa::sources {

struct Field {
    QString key;    // e.g. "key_id"
    QString label;  // e.g. "API key ID"
    QString hint;   // placeholder text
    bool secret{true};    // hidden when typed, never shown back
    bool optional{false};  // the source works without it
};

struct SourceInfo {
    QString id;      // stable, e.g. "kraken"
    int index{0};    // stored in BarRec::status (kBarAltSourceShift), 1..7, never reused
    QString name;    // e.g. "Kraken"
    QString kind;    // e.g. "Crypto exchange (public data)"
    QString covers;  // what instruments it can fill
    QString data;    // what it returns and how current it is
    QString access;  // account / key / subscription needed
    QString limits;  // published request limits and how the app stays inside them
    QString terms;   // usage terms worth knowing
    QString signup_url;
    QString docs_url;
    QStringList steps;     // how to get the key, in order
    QVector<Field> fields;  // empty: no key needed
    int delay_minutes{0};      // the newest bar it can give is this far behind now
    int max_minutes_back{0};   // how far back it reaches (0 = no practical limit)
    int max_bars{1000};        // 1-minute bars per request
    int min_gap_ms{1000};      // between two requests to this source
    bool default_enabled{true};
};

// A source the report lists that the app does not use (yet): shown in the dialog for reference.
struct PlannedSource {
    QString name, covers, why, url;
};

struct Request {
    QUrl url;
    QList<QPair<QByteArray, QByteArray>> headers;
};

struct Parsed {
    QVector<BarRec> bars;  // ascending, complete 1-minute bars only (t, t_end, o, h, l, c, v)
    QString error;         // empty = fine
    QString next_page;     // more bars to fetch with the same range
    bool unknown_symbol{false};
    bool rejected_key{false};
};

class Source {
public:
    virtual ~Source() = default;
    virtual const SourceInfo& info() const = 0;
    // The source's own symbol for the instrument; empty when the source does not carry it.
    virtual QString map(const Instrument& in) const = 0;
    // 1-minute bars in [from, to) (UTC ms); `page` continues a paged answer.
    virtual Request request(const QString& native, Millis from, Millis to, const QHash<QString, QString>& cred,
                            const QString& page) const = 0;
    // `now`: bars that have not closed yet are dropped.
    virtual Parsed parse(const QString& native, const QByteArray& body, int http_status, Millis now) const = 0;
    // A cheap request that proves the key works.
    virtual Request test_request(const QHash<QString, QString>& cred) const = 0;
};

// Every source the app can use, in order of preference.
std::vector<std::unique_ptr<Source>> make_sources();
QVector<PlannedSource> planned_sources();

enum class State { Off, NeedsKey, Ready };

class SourceManager : public QObject {
    Q_OBJECT
public:
    // `fetch_override` replaces the network (tests): (request, done(status, body)).
    using Fetcher = std::function<void(const Request&, std::function<void(int, QByteArray)>)>;
    SourceManager(store::MarketStore& market, store::UserStore* user, QObject* parent = nullptr, Fetcher fetch_override = {});
    ~SourceManager() override;

    const std::vector<std::unique_ptr<Source>>& sources() const { return sources_; }
    const Source* find(const QString& id) const;

    bool enabled(const QString& id) const;
    void set_enabled(const QString& id, bool on);
    bool suggest(const QString& id) const;  // ask for its key when EODHD has no data for a chart
    void set_suggest(const QString& id, bool on);
    bool has_credential(const QString& id, const QString& field) const;
    bool set_credential(const QString& id, const QString& field, const QString& value);  // empty removes
    QString saved_credential(const QString& id, const QString& field) const;  // for Test with what is saved
    bool configured(const Source& s) const;
    State state(const QString& id) const;
    QString last_error(const QString& id) const;

    // The source that fills this instrument's gaps now, or nullptr.
    const Source* active_for(const Instrument& in) const;
    // A source that could fill this instrument's gaps once it is set up, or nullptr.
    const Source* suggestion(const Instrument& in) const;
    // Every source that carries the instrument (set up or not), in preference order.
    QVector<const Source*> candidates(const Instrument& in) const;

    // Thread-safe. Free sources come before EODHD calls: the time from which the usable free sources
    // reach (now minus the furthest reach, at most three days), or 0 when none can serve the
    // instrument or its last fill failed (EODHD is used then).
    Millis free_from(const Instrument& in, Millis now) const;

    // Asking for a key happens once per source after start-up (then from the chart's gap menu).
    bool prompted(const QString& id) const { return prompted_.contains(id); }
    void set_prompted(const QString& id) { prompted_.insert(id); }
    // Forget throttles, failures and "does not carry" results for an instrument (a manual retry).
    void retry(const Instrument& in);

    // Thread-safe: fill [from, to) of the instrument's stored 1-minute bars from the first usable source.
    // Bars are written as provisional and flagged with the source, so EODHD's own data replaces them.
    void request_fill(const Instrument& in, Millis from, Millis to);
    // Tries a key without saving it; `done` runs on the manager's thread.
    void test(const QString& id, const QHash<QString, QString>& cred, std::function<void(bool, QString)> done);

    // Throttle state is per instrument; tests can move the clock.
    void set_clock(std::function<Millis()> now) { now_ = std::move(now); }

Q_SIGNALS:
    void filled(swa::InstrumentId id, int bars, QString source);
    void fill_failed(swa::InstrumentId id);  // no free source could answer: EODHD is used for a while
    void changed();

private:
    struct Job {
        Instrument in;
        Millis from{0}, to{0};
        int source{-1};
        QString native;
        Millis chunk_from{0};
        QString page;
        int requests{0};
        int written{0};        // by this source
        int total{0};          // by every source of this fill
        bool error{false};     // some source failed to answer
        Millis rest_to{0};     // [from, rest_to) is older than this source reaches: the next sources try it
        Millis first{0}, last{0};
    };
    // Picks the next usable source after job.source for [from, to); finishes the fill when none is left.
    void next_source(Job job);
    void step(std::shared_ptr<Job> job);
    void finish(const Job& job);
    void send(const QString& source_id, const Request& r, std::function<void(int, QByteArray)> done);
    QHash<QString, QString> credentials(const Source& s) const;
    bool usable(const Source& s, const Instrument& in) const;

    store::MarketStore& market_;
    store::UserStore* user_;
    std::vector<std::unique_ptr<Source>> sources_;
    QNetworkAccessManager* nam_{nullptr};
    Fetcher fetch_;
    std::function<Millis()> now_;
    QHash<QString, Millis> next_allowed_;         // source id -> earliest next request
    QHash<InstrumentId, Millis> last_attempt_;    // throttle per instrument
    QHash<InstrumentId, Millis> done_to_;         // filled up to here (per instrument)
    QSet<InstrumentId> busy_;
    mutable std::mutex m_;                        // guards the two below (read from history workers)
    QSet<QString> unsupported_;                   // "source:instrument" the source does not carry
    QHash<InstrumentId, Millis> fail_until_;      // free sources failed: EODHD until then
    QHash<QString, QString> errors_;              // source id -> last error
    QSet<QString> prompted_;                      // sources whose key was asked for this session
};

// Parsers, exposed for tests.
Parsed parse_kraken(const QByteArray& body, int status, Millis now);
Parsed parse_coinbase(const QByteArray& body, int status, Millis now);
Parsed parse_binance(const QByteArray& body, int status, Millis now);
Parsed parse_alpaca(const QByteArray& body, int status, Millis now, const QString& symbol);
Parsed parse_oanda(const QByteArray& body, int status, Millis now, bool invert);
// OANDA names a pair in its own currency order; "!" at the end of the result means prices are inverted.
QString oanda_pair(const QString& base, const QString& quote);

}  // namespace swa::sources
