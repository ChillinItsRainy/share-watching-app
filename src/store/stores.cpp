// SPDX-License-Identifier: Apache-2.0
#include "store/stores.hpp"

#include <QDateTime>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>

#include <algorithm>

namespace swa::store {

QString iso_day(Millis utc_ms) { return QDateTime::fromMSecsSinceEpoch(utc_ms, QTimeZone::UTC).date().toString(Qt::ISODate); }

namespace {

const std::vector<QString> kMarketMigrations = {
    R"SQL(
CREATE TABLE exchange (code TEXT PRIMARY KEY, name TEXT, operating_mic TEXT, country TEXT,
  currency TEXT, timezone TEXT, details_json TEXT, details_fetched_at INTEGER, master_fetched_at INTEGER);
CREATE TABLE instrument (id INTEGER PRIMARY KEY, code TEXT NOT NULL, exchange TEXT NOT NULL,
  name TEXT, type TEXT, country TEXT, quote_currency TEXT, isin TEXT, figi TEXT, cusip TEXT,
  delisted INTEGER DEFAULT 0, synthetic INTEGER DEFAULT 0, master_fetched_at INTEGER, UNIQUE(code, exchange));
CREATE INDEX instrument_isin ON instrument(isin);
CREATE VIRTUAL TABLE instrument_fts USING fts5(code, name, isin, content='instrument', content_rowid='id');
CREATE TRIGGER instrument_ai AFTER INSERT ON instrument BEGIN
  INSERT INTO instrument_fts(rowid, code, name, isin) VALUES (new.id, new.code, new.name, new.isin); END;
CREATE TRIGGER instrument_ad AFTER DELETE ON instrument BEGIN
  INSERT INTO instrument_fts(instrument_fts, rowid, code, name, isin) VALUES ('delete', old.id, old.code, old.name, old.isin); END;
CREATE TRIGGER instrument_au AFTER UPDATE ON instrument BEGIN
  INSERT INTO instrument_fts(instrument_fts, rowid, code, name, isin) VALUES ('delete', old.id, old.code, old.name, old.isin);
  INSERT INTO instrument_fts(rowid, code, name, isin) VALUES (new.id, new.code, new.name, new.isin); END;
CREATE TABLE bar (instrument_id INTEGER NOT NULL, interval TEXT NOT NULL, t INTEGER NOT NULL,
  o REAL NOT NULL, h REAL NOT NULL, l REAL NOT NULL, c REAL NOT NULL, v REAL, adj_c REAL,
  status INTEGER NOT NULL, PRIMARY KEY (instrument_id, interval, t)) WITHOUT ROWID;
CREATE TABLE coverage (instrument_id INTEGER, interval TEXT, from_t INTEGER, to_t INTEGER,
  status INTEGER, fetched_at INTEGER, PRIMARY KEY (instrument_id, interval, from_t, status));
CREATE TABLE split (instrument_id INTEGER, date TEXT, numerator REAL, denominator REAL,
  PRIMARY KEY (instrument_id, date));
CREATE TABLE dividend (instrument_id INTEGER, ex_date TEXT, value REAL, unadjusted_value REAL,
  currency TEXT, payment_date TEXT, PRIMARY KEY (instrument_id, ex_date));
CREATE TABLE negative_cache (key TEXT PRIMARY KEY, expires_at INTEGER);
CREATE TABLE api_usage (day TEXT PRIMARY KEY, counted_calls INTEGER, last_user_sync INTEGER, user_json TEXT);
)SQL",
    R"SQL(
CREATE TABLE no_trade (instrument_id INTEGER NOT NULL, interval TEXT NOT NULL, t INTEGER NOT NULL,
  PRIMARY KEY (instrument_id, interval, t)) WITHOUT ROWID;
)SQL"};

const std::vector<QString> kUserMigrations = {
    R"SQL(
CREATE TABLE setting (key TEXT PRIMARY KEY, value TEXT);
CREATE TABLE watchlist (id INTEGER PRIMARY KEY, name TEXT NOT NULL, position INTEGER DEFAULT 0);
CREATE TABLE watch_item (id INTEGER PRIMARY KEY, list_id INTEGER NOT NULL REFERENCES watchlist(id) ON DELETE CASCADE,
  instrument_id INTEGER, symbol TEXT NOT NULL, display_name TEXT, decimals INTEGER DEFAULT -1,
  position INTEGER DEFAULT 0, config TEXT);
CREATE TABLE portfolio (id INTEGER PRIMARY KEY, name TEXT, base_currency TEXT, method TEXT,
  include_fees INTEGER, show_closed INTEGER, allow_short INTEGER);
CREATE TABLE txn (id INTEGER PRIMARY KEY, portfolio_id INTEGER NOT NULL REFERENCES portfolio(id) ON DELETE CASCADE,
  type TEXT, subtype TEXT, instrument_id INTEGER, symbol TEXT, description TEXT, ticker TEXT, isin TEXT,
  security_id TEXT, security_id_type TEXT, currency TEXT, exchange TEXT, date INTEGER, units REAL, price REAL,
  total REAL, fee REAL, fee_currency TEXT, fx_rate REAL, amount REAL, split_ratio REAL, notes TEXT);
CREATE TABLE drawing (id INTEGER PRIMARY KEY, symbol TEXT, layer TEXT, data TEXT);
CREATE INDEX drawing_symbol ON drawing(symbol);
CREATE TABLE trusted_plugin (path TEXT, sha256 TEXT, trusted_at INTEGER, PRIMARY KEY (path, sha256));
CREATE TABLE workspace (name TEXT PRIMARY KEY, data TEXT, saved_at INTEGER);
CREATE TABLE script (id TEXT PRIMARY KEY, dir TEXT, created_at INTEGER);
)SQL",
    // v2: drawings belong to the layers of a window (saved in workspaces and setups), and each
    // symbol can have a saved setup ('' = the default setup).
    R"SQL(
DROP TABLE drawing;
CREATE TABLE layout_template (symbol TEXT PRIMARY KEY, data TEXT, saved_at INTEGER);
)SQL",
    // v3: the currency a trade's price and fees are in.
    R"SQL(
ALTER TABLE txn ADD COLUMN txn_currency TEXT;
)SQL"};

Millis now_ms() { return QDateTime::currentMSecsSinceEpoch(); }

QString json_text(const QJsonObject& o) { return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)); }
QJsonObject json_obj(const QString& s) { return QJsonDocument::fromJson(s.toUtf8()).object(); }

}  // namespace

// ================================================================ MarketStore
std::unique_ptr<MarketStore> MarketStore::open(const QString& path, QString* error) {
    std::unique_ptr<MarketStore> s(new MarketStore());
    s->path_ = path;
    s->db_ = Db::open(path, false, error);
    if (!s->db_) return nullptr;
    if (!migrate(*s->db_, kMarketMigrations, error)) return nullptr;
    return s;
}

Instrument MarketStore::row_to_instrument(Stmt& s) {
    Instrument i;
    i.id = s.i64(0);
    i.code = s.text(1);
    i.exchange = s.text(2);
    i.name = s.text(3);
    i.type = s.text(4);
    i.country = s.text(5);
    i.currency = s.text(6);
    i.isin = s.text(7);
    i.figi = s.text(8);
    i.cusip = s.text(9);
    i.synthetic = s.i64(10) != 0;
    return i;
}

static const char* kInstrumentCols = "id, code, exchange, name, type, country, quote_currency, isin, figi, cusip, synthetic";

InstrumentId MarketStore::upsert_instrument(const Instrument& in) {
    std::lock_guard lock(m_);
    auto s = db_->prepare(
        "INSERT INTO instrument (code, exchange, name, type, country, quote_currency, isin, figi, cusip, synthetic, master_fetched_at) "
        "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11) ON CONFLICT(code, exchange) DO UPDATE SET "
        "name = COALESCE(NULLIF(excluded.name, ''), name), type = COALESCE(NULLIF(excluded.type, ''), type), "
        "country = COALESCE(NULLIF(excluded.country, ''), country), "
        "quote_currency = COALESCE(NULLIF(excluded.quote_currency, ''), quote_currency), "
        "isin = COALESCE(NULLIF(excluded.isin, ''), isin), figi = COALESCE(NULLIF(excluded.figi, ''), figi), "
        "cusip = COALESCE(NULLIF(excluded.cusip, ''), cusip), synthetic = excluded.synthetic");
    s.bind(1, in.code).bind(2, in.exchange).bind(3, in.name).bind(4, in.type).bind(5, in.country).bind(6, in.currency);
    s.bind(7, in.isin).bind(8, in.figi).bind(9, in.cusip).bind(10, qint64(in.synthetic ? 1 : 0)).bind(11, now_ms());
    s.run();
    auto q = db_->prepare("SELECT id FROM instrument WHERE code = ?1 AND exchange = ?2");
    q.bind(1, in.code).bind(2, in.exchange);
    return q.step() ? q.i64(0) : 0;
}

void MarketStore::upsert_instruments(const QVector<Instrument>& list) {
    std::lock_guard lock(m_);
    Transaction tx(*db_);
    for (const auto& i : list) upsert_instrument(i);
    tx.commit();
}

std::optional<Instrument> MarketStore::instrument(InstrumentId id) {
    std::lock_guard lock(m_);
    auto s = db_->prepare(QString("SELECT %1 FROM instrument WHERE id = ?1").arg(kInstrumentCols));
    s.bind(1, id);
    if (!s.step()) return std::nullopt;
    return row_to_instrument(s);
}

std::optional<Instrument> MarketStore::find(const QString& code, const QString& exchange) {
    std::lock_guard lock(m_);
    auto s = db_->prepare(QString("SELECT %1 FROM instrument WHERE code = ?1 COLLATE NOCASE AND exchange = ?2 COLLATE NOCASE")
                              .arg(kInstrumentCols));
    s.bind(1, code).bind(2, exchange);
    if (!s.step()) return std::nullopt;
    return row_to_instrument(s);
}

std::optional<Instrument> MarketStore::find_by_isin(const QString& isin) {
    std::lock_guard lock(m_);
    auto s = db_->prepare(QString("SELECT %1 FROM instrument WHERE isin = ?1 LIMIT 1").arg(kInstrumentCols));
    s.bind(1, isin.toUpper());
    if (!s.step()) return std::nullopt;
    return row_to_instrument(s);
}

QVector<Instrument> MarketStore::search(const QString& raw, int limit, const SearchFilter& filter) {
    std::lock_guard lock(m_);
    QVector<Instrument> out;
    const QString q = raw.trimmed();
    if (q.isEmpty()) return out;
    QString where_extra;
    if (!filter.exchange.isEmpty()) where_extra += " AND i.exchange = ?8 COLLATE NOCASE";
    if (!filter.type.isEmpty()) where_extra += " AND i.type = ?9 COLLATE NOCASE";
    auto bind_filters = [&](Stmt& s) {
        if (!filter.exchange.isEmpty()) s.bind(8, filter.exchange);
        if (!filter.type.isEmpty()) s.bind(9, filter.type);
    };
    QSet<InstrumentId> seen;
    auto collect = [&](Stmt& s) {
        while (s.step() && out.size() < limit) {
            auto i = row_to_instrument(s);
            if (seen.contains(i.id)) continue;
            seen.insert(i.id);
            out.push_back(i);
        }
    };
    const QString cols = "i.id, i.code, i.exchange, i.name, i.type, i.country, i.quote_currency, i.isin, i.figi, i.cusip, i.synthetic";
    if (q.contains('*') || q.contains('?')) {
        const QString pat = q.toUpper();
        auto s = db_->prepare(QString("SELECT %1 FROM instrument i WHERE (upper(i.code) GLOB ?1 OR upper(i.code || '.' || i.exchange) GLOB ?1 "
                                      "OR upper(i.name) GLOB ?1 OR upper(i.isin) GLOB ?1)%2 "
                                      "ORDER BY length(i.code), i.code LIMIT ?2")
                                  .arg(cols, where_extra));
        s.bind(1, pat).bind(2, qint64(limit));
        bind_filters(s);
        collect(s);
        return out;
    }
    // Exact symbol / code / ISIN first.
    {
        const int dot = q.lastIndexOf('.');
        auto s = db_->prepare(QString("SELECT %1 FROM instrument i WHERE (i.code = ?1 COLLATE NOCASE OR "
                                      "(i.code = ?2 COLLATE NOCASE AND i.exchange = ?3 COLLATE NOCASE) OR i.isin = ?4)%2 "
                                      "ORDER BY i.exchange LIMIT ?5")
                                  .arg(cols, where_extra));
        s.bind(1, q).bind(2, dot > 0 ? q.left(dot) : q).bind(3, dot > 0 ? q.mid(dot + 1) : QString("\x01"));
        s.bind(4, q.toUpper()).bind(5, qint64(limit));
        bind_filters(s);
        collect(s);
    }
    if (out.size() >= limit) return out;
    // FTS5 prefix match on words.
    QStringList terms;
    static const QRegularExpression splitter("[^\\p{L}\\p{N}]+");
    for (const auto& w : q.split(splitter, Qt::SkipEmptyParts)) terms << ("\"" + QString(w).replace("\"", "") + "\"*");
    if (terms.isEmpty()) return out;
    auto s = db_->prepare(QString("SELECT %1 FROM instrument_fts f JOIN instrument i ON i.id = f.rowid "
                                  "WHERE instrument_fts MATCH ?1%2 ORDER BY rank LIMIT ?2")
                              .arg(cols, where_extra));
    s.bind(1, terms.join(" AND ")).bind(2, qint64(limit));
    bind_filters(s);
    collect(s);
    return out;
}

int MarketStore::instrument_count(const QString& exchange) {
    std::lock_guard lock(m_);
    auto s = exchange.isEmpty() ? db_->prepare("SELECT count(*) FROM instrument")
                                : db_->prepare("SELECT count(*) FROM instrument WHERE exchange = ?1 COLLATE NOCASE");
    if (!exchange.isEmpty()) s.bind(1, exchange);
    return s.step() ? static_cast<int>(s.i64(0)) : 0;
}

Millis MarketStore::master_fetched_at(const QString& exchange) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("SELECT master_fetched_at FROM exchange WHERE code = ?1 COLLATE NOCASE");
    s.bind(1, exchange);
    return s.step() ? s.i64(0) : 0;
}

void MarketStore::set_master_fetched_at(const QString& exchange, Millis t) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("INSERT INTO exchange (code, master_fetched_at) VALUES (?1, ?2) "
                          "ON CONFLICT(code) DO UPDATE SET master_fetched_at = excluded.master_fetched_at");
    s.bind(1, exchange).bind(2, t).run();
}

void MarketStore::upsert_exchange(const ExchangeRow& e) {
    std::lock_guard lock(m_);
    auto s = db_->prepare(
        "INSERT INTO exchange (code, name, operating_mic, country, currency, timezone, details_json, details_fetched_at) "
        "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8) ON CONFLICT(code) DO UPDATE SET "
        "name = COALESCE(NULLIF(excluded.name, ''), name), operating_mic = COALESCE(NULLIF(excluded.operating_mic, ''), operating_mic), "
        "country = COALESCE(NULLIF(excluded.country, ''), country), currency = COALESCE(NULLIF(excluded.currency, ''), currency), "
        "timezone = COALESCE(NULLIF(excluded.timezone, ''), timezone), "
        "details_json = COALESCE(excluded.details_json, details_json), "
        "details_fetched_at = COALESCE(excluded.details_fetched_at, details_fetched_at)");
    s.bind(1, e.code).bind(2, e.name).bind(3, e.mic).bind(4, e.country).bind(5, e.currency).bind(6, e.timezone);
    if (e.details.isEmpty()) s.bind_null(7);
    else s.bind(7, json_text(e.details));
    if (e.details_fetched_at) s.bind(8, e.details_fetched_at);
    else s.bind_null(8);
    s.run();
}

std::optional<ExchangeRow> MarketStore::exchange(const QString& code) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("SELECT code, name, operating_mic, country, currency, timezone, details_json, details_fetched_at "
                          "FROM exchange WHERE code = ?1 COLLATE NOCASE");
    s.bind(1, code);
    if (!s.step()) return std::nullopt;
    ExchangeRow e{s.text(0), s.text(1), s.text(2), s.text(3), s.text(4), s.text(5), json_obj(s.text(6)), s.i64(7)};
    return e;
}

QVector<ExchangeRow> MarketStore::exchanges() {
    std::lock_guard lock(m_);
    QVector<ExchangeRow> out;
    auto s = db_->prepare("SELECT code, name, operating_mic, country, currency, timezone FROM exchange WHERE name IS NOT NULL ORDER BY code");
    while (s.step()) out.push_back(ExchangeRow{s.text(0), s.text(1), s.text(2), s.text(3), s.text(4), s.text(5), {}, 0});
    return out;
}

void MarketStore::write_bars(InstrumentId id, SourceInterval iv, const QVector<BarRec>& bars) {
    if (bars.isEmpty()) return;
    std::lock_guard lock(m_);
    Transaction tx(*db_);
    auto s = db_->prepare(
        "INSERT INTO bar (instrument_id, interval, t, o, h, l, c, v, adj_c, status) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10) "
        "ON CONFLICT(instrument_id, interval, t) DO UPDATE SET o = excluded.o, h = excluded.h, l = excluded.l, c = excluded.c, "
        "v = excluded.v, adj_c = excluded.adj_c, status = excluded.status WHERE excluded.status <= bar.status");
    const QString name = source_name(iv);
    for (const auto& b : bars) {
        s.reset();
        s.bind(1, id).bind(2, name).bind(3, b.t).bind(4, b.o).bind(5, b.h).bind(6, b.l).bind(7, b.c);
        s.bind(8, b.v).bind(9, b.adj_c).bind(10, qint64(b.status));
        s.run();
    }
    tx.commit();
}

void MarketStore::write_no_trade(InstrumentId id, SourceInterval iv, const QVector<Millis>& times) {
    if (times.isEmpty()) return;
    std::lock_guard lock(m_);
    Transaction tx(*db_);
    auto s = db_->prepare("INSERT OR IGNORE INTO no_trade (instrument_id, interval, t) VALUES (?1, ?2, ?3)");
    const QString name = source_name(iv);
    for (const Millis t : times) {
        s.reset();
        s.bind(1, id).bind(2, name).bind(3, t);
        s.run();
    }
    tx.commit();
}

QVector<Millis> MarketStore::read_no_trade(InstrumentId id, SourceInterval iv, Millis from, Millis to) {
    std::lock_guard lock(m_);
    QVector<Millis> out;
    auto s = db_->prepare("SELECT t FROM no_trade WHERE instrument_id = ?1 AND interval = ?2 AND t >= ?3 AND t < ?4 ORDER BY t");
    s.bind(1, id).bind(2, source_name(iv)).bind(3, from).bind(4, to);
    while (s.step()) out.push_back(s.i64(0));
    return out;
}

QVector<BarRec> MarketStore::read_bars(InstrumentId id, SourceInterval iv, Millis from, Millis to, int limit, bool newest_first) {
    std::lock_guard lock(m_);
    QVector<BarRec> out;
    QString sql = "SELECT t, o, h, l, c, v, adj_c, status FROM bar WHERE instrument_id = ?1 AND interval = ?2 AND t >= ?3 AND t < ?4 ORDER BY t";
    if (newest_first) sql += " DESC";
    if (limit > 0) sql += " LIMIT " + QString::number(limit);
    auto s = db_->prepare(sql);
    s.bind(1, id).bind(2, source_name(iv)).bind(3, from).bind(4, to);
    const qint64 dur = iv == SourceInterval::D1 ? 86400000LL : qint64(source_minutes(iv)) * 60000;
    while (s.step()) {
        BarRec b;
        b.t = s.i64(0);
        b.t_end = b.t + dur;
        b.o = s.f64(1);
        b.h = s.f64(2);
        b.l = s.f64(3);
        b.c = s.f64(4);
        b.v = s.f64(5);
        b.adj_c = s.f64(6);
        b.status = static_cast<quint16>(s.i64(7));
        out.push_back(b);
    }
    if (newest_first) std::reverse(out.begin(), out.end());
    return out;
}

std::optional<BarRec> MarketStore::last_bar(InstrumentId id, SourceInterval iv) {
    auto v = read_bars(id, iv, std::numeric_limits<Millis>::min(), std::numeric_limits<Millis>::max(), 1, true);
    if (v.isEmpty()) return std::nullopt;
    return v.front();
}

std::optional<BarRec> MarketStore::first_bar(InstrumentId id, SourceInterval iv) {
    auto v = read_bars(id, iv, std::numeric_limits<Millis>::min(), std::numeric_limits<Millis>::max(), 1, false);
    if (v.isEmpty()) return std::nullopt;
    return v.front();
}

std::optional<QPair<Millis, Millis>> MarketStore::alt_bar_span(InstrumentId id, SourceInterval iv, Millis from, Millis to) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("SELECT min(t), max(t), count(*) FROM bar WHERE instrument_id = ?1 AND interval = ?2 AND t >= ?3 AND t < ?4 "
                          "AND (status & ?5) != 0");
    s.bind(1, id).bind(2, source_name(iv)).bind(3, from).bind(4, to).bind(5, qint64(kBarAltSource));
    if (!s.step() || s.i64(2) == 0) return std::nullopt;
    return qMakePair(Millis(s.i64(0)), Millis(s.i64(1)));
}

int MarketStore::delete_alt_bars(InstrumentId id, SourceInterval iv, Millis from, Millis to) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("DELETE FROM bar WHERE instrument_id = ?1 AND interval = ?2 AND t >= ?3 AND t < ?4 AND (status & ?5) != 0");
    s.bind(1, id).bind(2, source_name(iv)).bind(3, from).bind(4, to).bind(5, qint64(kBarAltSource));
    if (!s.run()) return 0;
    return db_->changes();
}

qint64 MarketStore::bar_count(InstrumentId id, SourceInterval iv) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("SELECT count(*) FROM bar WHERE instrument_id = ?1 AND interval = ?2");
    s.bind(1, id).bind(2, source_name(iv));
    return s.step() ? s.i64(0) : 0;
}

void MarketStore::add_coverage(InstrumentId id, SourceInterval iv, Millis from, Millis to, int status) {
    if (to <= from) return;
    std::lock_guard lock(m_);
    Transaction tx(*db_);
    const QString name = source_name(iv);
    // Merge with overlapping/adjacent rows of the same status.
    auto sel = db_->prepare("SELECT from_t, to_t FROM coverage WHERE instrument_id = ?1 AND interval = ?2 AND status = ?3 "
                            "AND to_t >= ?4 AND from_t <= ?5");
    sel.bind(1, id).bind(2, name).bind(3, qint64(status)).bind(4, from).bind(5, to);
    Millis lo = from, hi = to;
    while (sel.step()) {
        lo = std::min(lo, sel.i64(0));
        hi = std::max(hi, sel.i64(1));
    }
    auto del = db_->prepare("DELETE FROM coverage WHERE instrument_id = ?1 AND interval = ?2 AND status = ?3 AND to_t >= ?4 AND from_t <= ?5");
    del.bind(1, id).bind(2, name).bind(3, qint64(status)).bind(4, from).bind(5, to).run();
    auto ins = db_->prepare("INSERT OR REPLACE INTO coverage (instrument_id, interval, from_t, to_t, status, fetched_at) VALUES (?1, ?2, ?3, ?4, ?5, ?6)");
    ins.bind(1, id).bind(2, name).bind(3, lo).bind(4, hi).bind(5, qint64(status)).bind(6, now_ms()).run();
    if (status == 0) {
        // Final coverage supersedes provisional rows inside [from, to).
        auto sel2 = db_->prepare("SELECT from_t, to_t, fetched_at FROM coverage WHERE instrument_id = ?1 AND interval = ?2 AND status = 1 "
                                 "AND to_t > ?3 AND from_t < ?4");
        sel2.bind(1, id).bind(2, name).bind(3, from).bind(4, to);
        QVector<Coverage> keep;
        while (sel2.step()) {
            const Millis a = sel2.i64(0), b = sel2.i64(1);
            if (a < from) keep.push_back({a, from, 1, sel2.i64(2)});
            if (b > to) keep.push_back({to, b, 1, sel2.i64(2)});
        }
        auto del2 = db_->prepare("DELETE FROM coverage WHERE instrument_id = ?1 AND interval = ?2 AND status = 1 AND to_t > ?3 AND from_t < ?4");
        del2.bind(1, id).bind(2, name).bind(3, from).bind(4, to).run();
        for (const auto& c : keep) {
            auto i2 = db_->prepare("INSERT OR REPLACE INTO coverage (instrument_id, interval, from_t, to_t, status, fetched_at) VALUES (?1, ?2, ?3, ?4, 1, ?5)");
            i2.bind(1, id).bind(2, name).bind(3, c.from).bind(4, c.to).bind(5, c.fetched_at).run();
        }
    }
    tx.commit();
}

QVector<Coverage> MarketStore::coverage(InstrumentId id, SourceInterval iv) {
    std::lock_guard lock(m_);
    QVector<Coverage> out;
    auto s = db_->prepare("SELECT from_t, to_t, status, fetched_at FROM coverage WHERE instrument_id = ?1 AND interval = ?2 ORDER BY from_t");
    s.bind(1, id).bind(2, source_name(iv));
    while (s.step()) out.push_back({s.i64(0), s.i64(1), static_cast<int>(s.i64(2)), s.i64(3)});
    return out;
}

void MarketStore::clear_coverage(InstrumentId id, SourceInterval iv, Millis from, Millis to) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("DELETE FROM coverage WHERE instrument_id = ?1 AND interval = ?2 AND from_t >= ?3 AND to_t <= ?4");
    s.bind(1, id).bind(2, source_name(iv)).bind(3, from).bind(4, to).run();
}

void MarketStore::write_splits(InstrumentId id, const QVector<Split>& sp) {
    std::lock_guard lock(m_);
    Transaction tx(*db_);
    for (const auto& x : sp) {
        auto s = db_->prepare("INSERT OR REPLACE INTO split (instrument_id, date, numerator, denominator) VALUES (?1, ?2, ?3, ?4)");
        s.bind(1, id).bind(2, x.date).bind(3, x.numerator).bind(4, x.denominator).run();
    }
    tx.commit();
}

QVector<Split> MarketStore::splits(InstrumentId id) {
    std::lock_guard lock(m_);
    QVector<Split> out;
    auto s = db_->prepare("SELECT date, numerator, denominator FROM split WHERE instrument_id = ?1 ORDER BY date");
    s.bind(1, id);
    while (s.step()) out.push_back({s.text(0), s.f64(1), s.f64(2)});
    return out;
}

void MarketStore::write_dividends(InstrumentId id, const QVector<Dividend>& dv) {
    std::lock_guard lock(m_);
    Transaction tx(*db_);
    for (const auto& x : dv) {
        auto s = db_->prepare("INSERT OR REPLACE INTO dividend (instrument_id, ex_date, value, unadjusted_value, currency, payment_date) "
                              "VALUES (?1, ?2, ?3, ?4, ?5, ?6)");
        s.bind(1, id).bind(2, x.ex_date).bind(3, x.value).bind(4, x.unadjusted).bind(5, x.currency).bind(6, x.payment_date).run();
    }
    tx.commit();
}

QVector<Dividend> MarketStore::dividends(InstrumentId id) {
    std::lock_guard lock(m_);
    QVector<Dividend> out;
    auto s = db_->prepare("SELECT ex_date, value, unadjusted_value, currency, payment_date FROM dividend WHERE instrument_id = ?1 ORDER BY ex_date");
    s.bind(1, id);
    while (s.step()) out.push_back({s.text(0), s.f64(1), s.f64(2), s.text(3), s.text(4)});
    return out;
}

void MarketStore::negative_put(const QString& key, Millis expires_at) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("INSERT OR REPLACE INTO negative_cache (key, expires_at) VALUES (?1, ?2)");
    s.bind(1, key).bind(2, expires_at).run();
}

bool MarketStore::negative_has(const QString& key) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("SELECT expires_at FROM negative_cache WHERE key = ?1");
    s.bind(1, key);
    return s.step() && s.i64(0) > now_ms();
}

void MarketStore::add_calls(const QString& day, qint64 calls) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("INSERT INTO api_usage (day, counted_calls) VALUES (?1, ?2) "
                          "ON CONFLICT(day) DO UPDATE SET counted_calls = counted_calls + excluded.counted_calls");
    s.bind(1, day).bind(2, calls).run();
}

qint64 MarketStore::counted_calls(const QString& day) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("SELECT counted_calls FROM api_usage WHERE day = ?1");
    s.bind(1, day);
    return s.step() ? s.i64(0) : 0;
}

void MarketStore::set_user_sync(const QString& day, const QJsonObject& user) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("INSERT INTO api_usage (day, counted_calls, last_user_sync, user_json) VALUES (?1, 0, ?2, ?3) "
                          "ON CONFLICT(day) DO UPDATE SET last_user_sync = excluded.last_user_sync, user_json = excluded.user_json, counted_calls = 0");
    s.bind(1, day).bind(2, now_ms()).bind(3, json_text(user)).run();
}

QVector<MarketStore::UsageRow> MarketStore::usage() {
    std::lock_guard lock(m_);
    QVector<UsageRow> out;
    auto s = db_->prepare("SELECT i.id, i.code || '.' || i.exchange, count(b.t) FROM instrument i JOIN bar b ON b.instrument_id = i.id "
                          "GROUP BY i.id ORDER BY 3 DESC");
    while (s.step()) out.push_back({s.i64(0), s.text(1), s.i64(2)});
    return out;
}

void MarketStore::purge_instrument(InstrumentId id) {
    std::lock_guard lock(m_);
    Transaction tx(*db_);
    for (const char* t : {"bar", "coverage", "split", "dividend"}) {
        auto s = db_->prepare(QString("DELETE FROM %1 WHERE instrument_id = ?1").arg(t));
        s.bind(1, id).run();
    }
    tx.commit();
}

void MarketStore::prune(SourceInterval iv, Millis older_than) {
    std::lock_guard lock(m_);
    Transaction tx(*db_);
    auto s = db_->prepare("DELETE FROM bar WHERE interval = ?1 AND t < ?2");
    s.bind(1, source_name(iv)).bind(2, older_than).run();
    auto c = db_->prepare("DELETE FROM coverage WHERE interval = ?1 AND to_t <= ?2");
    c.bind(1, source_name(iv)).bind(2, older_than).run();
    auto q = db_->prepare("DELETE FROM no_trade WHERE interval = ?1 AND t < ?2");
    q.bind(1, source_name(iv)).bind(2, older_than).run();
    auto c2 = db_->prepare("UPDATE coverage SET from_t = ?2 WHERE interval = ?1 AND from_t < ?2");
    c2.bind(1, source_name(iv)).bind(2, older_than).run();
    tx.commit();
}

void MarketStore::optimize() {
    std::lock_guard lock(m_);
    db_->exec("PRAGMA optimize");
}

void MarketStore::vacuum() {
    std::lock_guard lock(m_);
    db_->exec("VACUUM");
}

qint64 MarketStore::file_size() const { return QFileInfo(path_).size() + QFileInfo(path_ + "-wal").size(); }

// ================================================================ UserStore
std::unique_ptr<UserStore> UserStore::open(const QString& path, QString* error) {
    std::unique_ptr<UserStore> s(new UserStore());
    s->db_ = Db::open(path, false, error);
    if (!s->db_) return nullptr;
    if (!migrate(*s->db_, kUserMigrations, error)) return nullptr;
    return s;
}

QVariant UserStore::setting(const QString& key, const QVariant& fallback) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("SELECT value FROM setting WHERE key = ?1");
    s.bind(1, key);
    if (!s.step()) return fallback;
    const auto doc = QJsonDocument::fromJson(s.text(0).toUtf8());
    if (!doc.isArray() || doc.array().isEmpty()) return fallback;
    return doc.array().at(0).toVariant();
}

void UserStore::set_setting(const QString& key, const QVariant& value) {
    std::lock_guard lock(m_);
    QJsonArray a;
    a.append(QJsonValue::fromVariant(value));
    auto s = db_->prepare("INSERT OR REPLACE INTO setting (key, value) VALUES (?1, ?2)");
    s.bind(1, key).bind(2, QString::fromUtf8(QJsonDocument(a).toJson(QJsonDocument::Compact))).run();
}

QVector<Watchlist> UserStore::watchlists() {
    std::lock_guard lock(m_);
    QVector<Watchlist> out;
    auto s = db_->prepare("SELECT id, name, position FROM watchlist ORDER BY position, id");
    while (s.step()) out.push_back({s.i64(0), s.text(1), static_cast<int>(s.i64(2))});
    return out;
}

qint64 UserStore::add_watchlist(const QString& name) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("INSERT INTO watchlist (name, position) VALUES (?1, (SELECT COALESCE(MAX(position), 0) + 1 FROM watchlist))");
    if (!s.bind(1, name).run()) return 0;  // not saved: the caller says so
    return db_->last_insert_id();
}

QVector<WatchItem> UserStore::watch_items(qint64 list_id) {
    std::lock_guard lock(m_);
    QVector<WatchItem> out;
    auto s = db_->prepare("SELECT id, list_id, instrument_id, symbol, display_name, decimals, position, config FROM watch_item "
                          "WHERE list_id = ?1 ORDER BY position, id");
    s.bind(1, list_id);
    while (s.step())
        out.push_back({s.i64(0), s.i64(1), s.i64(2), s.text(3), s.text(4), static_cast<int>(s.i64(5)),
                       static_cast<int>(s.i64(6)), json_obj(s.text(7))});
    return out;
}

qint64 UserStore::add_watch_item(const WatchItem& i) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("INSERT INTO watch_item (list_id, instrument_id, symbol, display_name, decimals, position, config) "
                          "VALUES (?1, ?2, ?3, ?4, ?5, (SELECT COALESCE(MAX(position), 0) + 1 FROM watch_item WHERE list_id = ?1), ?6)");
    s.bind(1, i.list_id).bind(2, i.instrument).bind(3, i.symbol).bind(4, i.display_name).bind(5, qint64(i.decimals)).bind(6, json_text(i.config));
    if (!s.run()) return 0;  // not saved: the caller says so
    return db_->last_insert_id();
}

void UserStore::update_watch_item(const WatchItem& i) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("UPDATE watch_item SET instrument_id = ?2, symbol = ?3, display_name = ?4, decimals = ?5, config = ?6 WHERE id = ?1");
    s.bind(1, i.id).bind(2, i.instrument).bind(3, i.symbol).bind(4, i.display_name).bind(5, qint64(i.decimals)).bind(6, json_text(i.config));
    s.run();
}

void UserStore::remove_watch_item(qint64 id) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("DELETE FROM watch_item WHERE id = ?1");
    s.bind(1, id).run();
}

void UserStore::reorder_watch_items(qint64 list_id, const QVector<qint64>& ids) {
    std::lock_guard lock(m_);
    Transaction tx(*db_);
    for (int k = 0; k < ids.size(); ++k) {
        auto s = db_->prepare("UPDATE watch_item SET position = ?2 WHERE id = ?1 AND list_id = ?3");
        s.bind(1, ids[k]).bind(2, qint64(k)).bind(3, list_id).run();
    }
    tx.commit();
}

QVector<PortfolioRow> UserStore::portfolios() {
    std::lock_guard lock(m_);
    QVector<PortfolioRow> out;
    auto s = db_->prepare("SELECT id, name, base_currency, method, include_fees, show_closed, allow_short FROM portfolio ORDER BY id");
    while (s.step())
        out.push_back({s.i64(0), s.text(1), s.text(2), s.text(3), s.i64(4) != 0, s.i64(5) != 0, s.i64(6) != 0});
    return out;
}

qint64 UserStore::save_portfolio(const PortfolioRow& p) {
    std::lock_guard lock(m_);
    if (p.id == 0) {
        auto s = db_->prepare("INSERT INTO portfolio (name, base_currency, method, include_fees, show_closed, allow_short) VALUES (?1, ?2, ?3, ?4, ?5, ?6)");
        s.bind(1, p.name).bind(2, p.base_currency).bind(3, p.method).bind(4, qint64(p.include_fees)).bind(5, qint64(p.show_closed)).bind(6, qint64(p.allow_short));
        if (!s.run()) return 0;
        return db_->last_insert_id();
    }
    auto s = db_->prepare("UPDATE portfolio SET name = ?2, base_currency = ?3, method = ?4, include_fees = ?5, show_closed = ?6, allow_short = ?7 WHERE id = ?1");
    s.bind(1, p.id).bind(2, p.name).bind(3, p.base_currency).bind(4, p.method).bind(5, qint64(p.include_fees)).bind(6, qint64(p.show_closed)).bind(7, qint64(p.allow_short));
    s.run();
    return p.id;
}

QVector<TxnRow> UserStore::transactions(qint64 portfolio_id) {
    std::lock_guard lock(m_);
    QVector<TxnRow> out;
    auto s = db_->prepare("SELECT id, portfolio_id, type, subtype, instrument_id, symbol, description, ticker, isin, security_id, "
                          "security_id_type, currency, exchange, date, units, price, total, fee, fee_currency, fx_rate, amount, "
                          "split_ratio, notes, txn_currency FROM txn WHERE portfolio_id = ?1 ORDER BY date, id");
    s.bind(1, portfolio_id);
    while (s.step()) {
        TxnRow t;
        t.id = s.i64(0);
        t.portfolio_id = s.i64(1);
        t.type = s.text(2);
        t.subtype = s.text(3);
        t.instrument = s.i64(4);
        t.symbol = s.text(5);
        t.description = s.text(6);
        t.ticker = s.text(7);
        t.isin = s.text(8);
        t.security_id = s.text(9);
        t.security_id_type = s.text(10);
        t.currency = s.text(11);
        t.exchange = s.text(12);
        t.date = s.i64(13);
        t.units = s.f64(14);
        t.price = s.f64(15);
        t.total = s.f64(16);
        t.fee = s.f64(17);
        t.fee_currency = s.text(18);
        t.fx_rate = s.f64(19);
        t.amount = s.f64(20);
        t.split_ratio = s.f64(21);
        t.notes = s.text(22);
        t.txn_currency = s.text(23);
        for (double* d : {&t.units, &t.price, &t.total, &t.fee, &t.amount})
            if (!std::isfinite(*d)) *d = 0;
        out.push_back(t);
    }
    return out;
}

qint64 UserStore::save_transaction(const TxnRow& t) {
    std::lock_guard lock(m_);
    const QString cols = "portfolio_id, type, subtype, instrument_id, symbol, description, ticker, isin, security_id, security_id_type, "
                         "currency, exchange, date, units, price, total, fee, fee_currency, fx_rate, amount, split_ratio, notes, txn_currency";
    Stmt s = t.id == 0
                 ? db_->prepare("INSERT INTO txn (" + cols + ") VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15, ?16, ?17, ?18, ?19, ?20, ?21, ?22, ?24)")
                 : db_->prepare("UPDATE txn SET portfolio_id = ?1, type = ?2, subtype = ?3, instrument_id = ?4, symbol = ?5, description = ?6, "
                                "ticker = ?7, isin = ?8, security_id = ?9, security_id_type = ?10, currency = ?11, exchange = ?12, date = ?13, "
                                "units = ?14, price = ?15, total = ?16, fee = ?17, fee_currency = ?18, fx_rate = ?19, amount = ?20, "
                                "split_ratio = ?21, notes = ?22, txn_currency = ?24 WHERE id = ?23");
    s.bind(1, t.portfolio_id).bind(2, t.type).bind(3, t.subtype).bind(4, t.instrument).bind(5, t.symbol).bind(6, t.description);
    s.bind(7, t.ticker).bind(8, t.isin).bind(9, t.security_id).bind(10, t.security_id_type).bind(11, t.currency).bind(12, t.exchange);
    s.bind(13, t.date).bind(14, t.units).bind(15, t.price).bind(16, t.total).bind(17, t.fee).bind(18, t.fee_currency);
    s.bind(19, t.fx_rate).bind(20, t.amount).bind(21, t.split_ratio).bind(22, t.notes).bind(24, t.txn_currency);
    if (t.id != 0) s.bind(23, t.id);
    if (!s.run()) return 0;  // not saved (e.g. no such portfolio): the caller says so
    return t.id == 0 ? db_->last_insert_id() : t.id;
}

void UserStore::delete_transaction(qint64 id) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("DELETE FROM txn WHERE id = ?1");
    s.bind(1, id).run();
}

std::optional<QJsonObject> UserStore::layout_template(const QString& symbol) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("SELECT data FROM layout_template WHERE symbol = ?1");
    s.bind(1, symbol);
    if (!s.step()) return std::nullopt;
    return json_obj(s.text(0));
}

void UserStore::save_layout_template(const QString& symbol, const QJsonObject& setup) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("INSERT OR REPLACE INTO layout_template (symbol, data, saved_at) VALUES (?1, ?2, ?3)");
    s.bind(1, symbol).bind(2, json_text(setup)).bind(3, now_ms()).run();
}

void UserStore::delete_layout_template(const QString& symbol) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("DELETE FROM layout_template WHERE symbol = ?1");
    s.bind(1, symbol).run();
}

bool UserStore::is_trusted(const QString& path, const QString& sha256) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("SELECT 1 FROM trusted_plugin WHERE path = ?1 AND sha256 = ?2");
    s.bind(1, path).bind(2, sha256);
    return s.step();
}

void UserStore::trust(const QString& path, const QString& sha256) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("INSERT OR REPLACE INTO trusted_plugin (path, sha256, trusted_at) VALUES (?1, ?2, ?3)");
    s.bind(1, path).bind(2, sha256).bind(3, now_ms()).run();
}

void UserStore::save_workspace(const QString& name, const QJsonObject& ws) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("INSERT OR REPLACE INTO workspace (name, data, saved_at) VALUES (?1, ?2, ?3)");
    s.bind(1, name).bind(2, json_text(ws)).bind(3, now_ms()).run();
}

std::optional<QJsonObject> UserStore::workspace(const QString& name) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("SELECT data FROM workspace WHERE name = ?1");
    s.bind(1, name);
    if (!s.step()) return std::nullopt;
    return json_obj(s.text(0));
}

QStringList UserStore::workspace_names() {
    std::lock_guard lock(m_);
    QStringList out;
    auto s = db_->prepare("SELECT name FROM workspace WHERE name NOT LIKE '\\_\\_%' ESCAPE '\\' ORDER BY name");
    while (s.step()) out << s.text(0);
    return out;
}

void UserStore::register_script(const QString& id, const QString& dir) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("INSERT OR REPLACE INTO script (id, dir, created_at) VALUES (?1, ?2, ?3)");
    s.bind(1, id).bind(2, dir).bind(3, now_ms()).run();
}

QVector<QPair<QString, QString>> UserStore::scripts() {
    std::lock_guard lock(m_);
    QVector<QPair<QString, QString>> out;
    auto s = db_->prepare("SELECT id, dir FROM script ORDER BY id");
    while (s.step()) out.push_back({s.text(0), s.text(1)});
    return out;
}

void UserStore::unregister_script(const QString& id) {
    std::lock_guard lock(m_);
    auto s = db_->prepare("DELETE FROM script WHERE id = ?1");
    s.bind(1, id).run();
}

}  // namespace swa::store
