// SPDX-License-Identifier: Apache-2.0
#include "market/market.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMetaObject>
#include <QPointer>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>

#include "store/stores.hpp"

namespace swa::market {

namespace {

trading::time::SessionSpec spec(const QString& zone, std::initializer_list<std::pair<int, int>> segs, std::uint8_t days = 0x1F) {
    trading::time::SessionSpec s;
    s.zone = zone.toStdString();
    for (auto [a, b] : segs) s.segments.push_back({a, b});
    s.day_mask = days;
    return s;
}

int hm(int h, int m) { return h * 60 + m; }

int parse_hms(const QString& s) {  // "09:30:00" -> minutes
    const auto p = s.split(':');
    if (p.size() < 2) return -1;
    bool a = false, b = false;
    const int h = p[0].toInt(&a), m = p[1].toInt(&b);
    if (!a || !b) return -1;
    return h * 60 + m;
}

}  // namespace

ExchangeSessions builtin_sessions(const QString& exch) {
    ExchangeSessions s;
    const QString e = exch.toUpper();
    auto set = [&](const QString& tz, int o, int c, int po = -1, int pc = -1) {
        s.timezone = tz;
        s.regular = spec(tz, {{o, c}});
        s.extended = po >= 0 ? spec(tz, {{po, pc}}) : s.regular;
    };
    if (e == "US" || e == "NASDAQ" || e == "NYSE" || e == "BATS" || e == "AMEX" || e == "NYSE ARCA") set("America/New_York", hm(9, 30), hm(16, 0), hm(4, 0), hm(20, 0));
    else if (e == "LSE" || e == "IL") set("Europe/London", hm(8, 0), hm(16, 30));
    else if (e == "XETRA" || e == "F" || e == "BE" || e == "DU" || e == "HM" || e == "MU" || e == "STU") set("Europe/Berlin", hm(9, 0), hm(17, 30));
    else if (e == "PA") set("Europe/Paris", hm(9, 0), hm(17, 30));
    else if (e == "AS") set("Europe/Amsterdam", hm(9, 0), hm(17, 30));
    else if (e == "BR") set("Europe/Brussels", hm(9, 0), hm(17, 30));
    else if (e == "MC") set("Europe/Madrid", hm(9, 0), hm(17, 30));
    else if (e == "MI") set("Europe/Rome", hm(9, 0), hm(17, 30));
    else if (e == "SW") set("Europe/Zurich", hm(9, 0), hm(17, 30));
    else if (e == "VI") set("Europe/Vienna", hm(9, 0), hm(17, 30));
    else if (e == "LS") set("Europe/Lisbon", hm(8, 0), hm(16, 30));
    else if (e == "IR") set("Europe/Dublin", hm(8, 0), hm(16, 30));
    else if (e == "CO") set("Europe/Copenhagen", hm(9, 0), hm(17, 0));
    else if (e == "ST") set("Europe/Stockholm", hm(9, 0), hm(17, 30));
    else if (e == "HE") set("Europe/Helsinki", hm(10, 0), hm(18, 30));
    else if (e == "OL") set("Europe/Oslo", hm(9, 0), hm(16, 20));
    else if (e == "TO" || e == "V" || e == "NEO") set("America/Toronto", hm(9, 30), hm(16, 0));
    else if (e == "AU") set("Australia/Sydney", hm(10, 0), hm(16, 0));
    else if (e == "NZ") set("Pacific/Auckland", hm(10, 0), hm(16, 45));
    else if (e == "HK") {
        s.timezone = "Asia/Hong_Kong";
        s.regular = spec(s.timezone, {{hm(9, 30), hm(12, 0)}, {hm(13, 0), hm(16, 0)}});
        s.extended = s.regular;
    } else if (e == "TSE" || e == "JP") {
        s.timezone = "Asia/Tokyo";
        s.regular = spec(s.timezone, {{hm(9, 0), hm(11, 30)}, {hm(12, 30), hm(15, 30)}});
        s.extended = s.regular;
    } else if (e == "KO" || e == "KQ") set("Asia/Seoul", hm(9, 0), hm(15, 30));
    else if (e == "SHG" || e == "SHE") {
        s.timezone = "Asia/Shanghai";
        s.regular = spec(s.timezone, {{hm(9, 30), hm(11, 30)}, {hm(13, 0), hm(15, 0)}});
        s.extended = s.regular;
    } else if (e == "NSE" || e == "BSE") set("Asia/Kolkata", hm(9, 15), hm(15, 30));
    else if (e == "JSE") set("Africa/Johannesburg", hm(9, 0), hm(17, 0));
    else if (e == "SA") set("America/Sao_Paulo", hm(10, 0), hm(17, 0));
    else if (e == "FOREX" || e == "CC" || e == "MONEY" || e == "INDX" || e == "COMM") {
        s.timezone = "UTC";
        s.all_day = true;
        s.regular = spec("UTC", {{0, 1440}}, 0x7F);
        s.extended = s.regular;
        s.hours_known = e == "CC" || e == "FOREX";  // crypto trades around the clock; FOREX: open_calendar()
    } else {
        // Unknown exchange: assume a UTC business day until exchange details arrive.
        s.timezone = "UTC";
        s.regular = spec("UTC", {{0, 1440}}, 0x1F);
        s.extended = s.regular;
        s.hours_known = false;
    }
    return s;
}

MarketCalendar::MarketCalendar(store::MarketStore& store, QString tzdata_dir) : store_(store), tzdb_(tzdata_dir.toStdString()) {}

bool MarketCalendar::builtin_only(const QString& exchange) {
    const QString e = exchange.toUpper();
    return e == "FOREX" || e == "CC" || e == "MONEY" || e == "INDX" || e == "COMM";
}

ExchangeSessions MarketCalendar::from_details(const QString& exchange, const QJsonObject& in) {
    ExchangeSessions s = builtin_sessions(exchange);
    // The normalised form keeps the hours at the top level; a raw v1 answer has them in TradingHours.
    const QJsonObject th = in.contains("TradingHours") ? in["TradingHours"].toObject() : in;
    const QString tz = in["Timezone"].toString();
    const int open = parse_hms(th["Open"].toString());
    const int close = parse_hms(th["Close"].toString());
    if (tz.isEmpty() || open < 0 || close <= open) return s;
    const QString e = exchange.toUpper();
    s.hours_known = !(e == "INDX" || e == "MONEY" || e == "COMM");
    s.timezone = tz;
    std::uint8_t days = 0;
    static const char* names[] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};
    for (const auto& w : th["WorkingDays"].toString().split(',', Qt::SkipEmptyParts))
        for (int k = 0; k < 7; ++k)
            if (w.trimmed().startsWith(names[k], Qt::CaseInsensitive)) days |= std::uint8_t(1u << k);
    if (!days) days = 0x1F;
    // Regular session, split by a lunch break when there is one.
    const int lunch_a = parse_hms(th["LunchBreakStart"].toString()), lunch_b = parse_hms(th["LunchBreakEnd"].toString());
    if (lunch_a > open && lunch_b > lunch_a && lunch_b < close) s.regular = spec(tz, {{open, lunch_a}, {lunch_b, close}}, days);
    else s.regular = spec(tz, {{open, close}}, days);
    // Extended session: pre-market to the end of after-hours (v2 details).
    const int pre = parse_hms(th["PreMarketOpen"].toString());
    const int post = std::max(parse_hms(th["AfterHoursClose"].toString()), parse_hms(th["PostMarketClose"].toString()));
    if (pre >= 0 && pre <= open && post >= close && post > pre) s.extended = spec(tz, {{pre, post}}, days);
    else if (e != "US") s.extended = s.regular;
    // Holidays and early closes. On an early-close day the extended session ends after the usual
    // after-hours length (US: 13:00 close, after-hours to 17:00).
    std::vector<std::int64_t> closed;
    for (const auto& v : in["Holidays"].toArray()) {
        const QDate d = QDate::fromString(v.toString(), Qt::ISODate);
        if (d.isValid()) closed.push_back(trading::time::days_from_civil(d.year(), unsigned(d.month()), unsigned(d.day())));
    }
    std::vector<std::pair<std::int64_t, int>> early, early_ext;
    const auto ec = in["EarlyCloses"].toObject();
    for (auto it = ec.begin(); it != ec.end(); ++it) {
        const QDate d = QDate::fromString(it.key(), Qt::ISODate);
        const int m = parse_hms(it.value().toString());
        if (!d.isValid() || m <= 0) continue;
        const std::int64_t day = trading::time::days_from_civil(d.year(), unsigned(d.month()), unsigned(d.day()));
        early.push_back({day, m});
        early_ext.push_back({day, std::min(1440, m + std::max(0, post - close))});
    }
    std::sort(closed.begin(), closed.end());
    closed.erase(std::unique(closed.begin(), closed.end()), closed.end());
    std::sort(early.begin(), early.end());
    std::sort(early_ext.begin(), early_ext.end());
    s.regular.closed_days = closed;
    s.regular.early_closes = early;
    s.extended.closed_days = closed;
    s.extended.early_closes = s.extended.segments == s.regular.segments ? early : early_ext;
    return s;
}

ExchangeSessions MarketCalendar::sessions(const QString& exchange) const {
    {
        std::lock_guard lock(m_);
        auto it = cache_.find(exchange.toUpper());
        if (it != cache_.end()) return *it;
    }
    ExchangeSessions s = builtin_sessions(exchange);
    const auto row = store_.exchange(exchange);
    if (row && !row->details.isEmpty()) s = from_details(exchange, row->details);
    // Ask for details that are missing or over 30 days old (holidays move on), once per session.
    const bool stale = !row || row->details.isEmpty() || QDateTime::currentMSecsSinceEpoch() - row->details_fetched_at > 30LL * 86400000;
    bool ask = false;
    {
        std::lock_guard lock(m_);
        cache_[exchange.toUpper()] = s;
        if (stale && !builtin_only(exchange) && !exchange.isEmpty() && !asked_.contains(exchange.toUpper())) {
            asked_.insert(exchange.toUpper());
            ask = true;
        }
    }
    if (ask && details_wanted_) details_wanted_(exchange.toUpper());
    return s;
}

void MarketCalendar::invalidate(const QString& exchange) {
    std::lock_guard lock(m_);
    cache_.remove(exchange.toUpper());
}

std::shared_ptr<const trading::time::TimeZone> MarketCalendar::zone(const QString& name) const {
    auto z = tzdb_.get(name.toStdString());
    return z ? z.value() : trading::time::TimeZone::utc();
}

trading::time::SessionCalendar MarketCalendar::calendar(const QString& exchange, SessionMode mode) const {
    const auto s = sessions(exchange);
    return trading::time::SessionCalendar(zone(s.timezone), mode == SessionMode::Extended ? s.extended : s.regular);
}

trading::time::SessionCalendar MarketCalendar::open_calendar(const QString& exchange, SessionMode mode) const {
    if (exchange.toUpper() == "FOREX") {
        // Sunday 22:00 to Friday 22:00 UTC is Monday to Friday, all day, at UTC+2 ("Etc/GMT-2").
        return trading::time::SessionCalendar(zone("Etc/GMT-2"), spec("Etc/GMT-2", {{0, 1440}}, 0x1F));
    }
    if (!sessions(exchange).hours_known) return {};
    return calendar(exchange, mode);
}

std::optional<bool> MarketCalendar::is_open(const QString& exchange, Millis t, SessionMode mode) const {
    const auto cal = open_calendar(exchange, mode);
    if (!cal.valid()) return std::nullopt;
    return cal.instance_at(t).has_value();
}

Millis MarketCalendar::daily_bar_time(const QString& exchange, const QDate& date) const {
    const auto s = sessions(exchange);
    const auto z = zone(s.timezone);
    const int open_min = s.regular.segments.empty() ? 0 : s.regular.segments.front().start_minute;
    const std::int64_t day = trading::time::days_from_civil(date.year(), static_cast<unsigned>(date.month()),
                                                            static_cast<unsigned>(date.day()));
    return z->local_to_utc(day * 86400000LL + std::int64_t(open_min) * 60000);
}

QDate MarketCalendar::trading_date(const QString& exchange, Millis t) const {
    const auto s = sessions(exchange);
    const auto z = zone(s.timezone);
    const std::int64_t day = trading::time::floor_div(z->utc_to_local(t), 86400000);
    int y;
    unsigned m, d;
    trading::time::civil_from_days(day, y, m, d);
    return QDate(y, static_cast<int>(m), static_cast<int>(d));
}

trading::data::SymbolInfo MarketCalendar::symbol_info(const Instrument& in) const {
    trading::data::SymbolInfo si;
    si.provider_id = "swa.store";
    si.canonical_symbol = in.symbol().toStdString();
    si.ticker = in.code.toStdString();
    si.exchange = in.exchange.toStdString();
    si.description = in.name.toStdString();
    si.type = in.type.toStdString();
    si.currency = in.currency.toStdString();
    const auto s = sessions(in.exchange);
    si.timezone = s.timezone.toStdString();
    si.session_regular = s.regular;
    si.session_extended = s.extended;
    si.min_tick = 0.0001;
    si.price_precision = 2;
    if (in.exchange == "FOREX") si.price_precision = 5;
    return si;
}

// ================================================================ InstrumentMaster
InstrumentMaster::InstrumentMaster(store::MarketStore& store, QString aliases_json_path, QObject* parent)
    : QObject(parent), store_(store) {
    QFile f(aliases_json_path);
    if (f.open(QIODevice::ReadOnly)) {
        const auto o = QJsonDocument::fromJson(f.readAll()).object()["aliases"].toObject();
        for (auto it = o.begin(); it != o.end(); ++it) aliases_[it.key().toUpper()] = it.value().toString().toUpper();
    }
    if (aliases_.isEmpty()) aliases_ = {{".L", "LSE"}, {".DE", "XETRA"}, {".PA", "PA"}, {".AS", "AS"}, {".TO", "TO"}};
}

QString InstrumentMaster::normalise(const QString& user_symbol) const {
    QString s = user_symbol.trimmed().toUpper();
    const int dot = s.lastIndexOf('.');
    if (dot <= 0) return s;
    const QString suffix = s.mid(dot);
    auto it = aliases_.find(suffix);
    if (it != aliases_.end()) return s.left(dot) + "." + *it;
    return s;
}

std::optional<Instrument> InstrumentMaster::resolve(const QString& user_symbol) {
    const QString s = normalise(user_symbol);
    const int dot = s.lastIndexOf('.');
    if (dot > 0) {
        if (auto i = store_.find(s.left(dot), s.mid(dot + 1))) return i;
    }
    if (auto i = store_.find_by_isin(s)) return i;
    auto hits = store_.search(s, 1);
    if (!hits.isEmpty() && (hits.front().code.compare(dot > 0 ? s.left(dot) : s, Qt::CaseInsensitive) == 0)) return hits.front();
    return std::nullopt;
}

std::optional<Instrument> InstrumentMaster::by_id(InstrumentId id) { return store_.instrument(id); }

InstrumentId InstrumentMaster::ensure(const Instrument& in) { return store_.upsert_instrument(in); }

void InstrumentMaster::search(const QString& query, int limit, const QString& exchange_filter, const QString& type_filter,
                              std::function<void(QVector<Instrument>, bool)> done) {
    QPointer<InstrumentMaster> self(this);
    const QString q = normalise(query);
    store::SearchFilter f{exchange_filter, type_filter};
    auto* store = &store_;
    auto* provider = provider_;
    (void)QtConcurrent::run([self, q, query, limit, f, store, provider, done] {
        auto local = store->search(q, limit, f);
        if (q != query.trimmed().toUpper()) {
            for (const auto& i : store->search(query, limit, f))
                if (std::none_of(local.begin(), local.end(), [&](const Instrument& x) { return x.id == i.id; })) local.push_back(i);
        }
        const bool want_remote = provider && provider->available() && local.size() < 5 && query.trimmed().size() >= 2 &&
                                 !query.contains('*') && !query.contains('?');
        QMetaObject::invokeMethod(qApp, [self, local, done, want_remote] {
            if (self) done(local, !want_remote);
        });
        if (!want_remote) return;
        QString remote_q = query.trimmed();
        const int dot = remote_q.lastIndexOf('.');
        if (dot > 0) remote_q = remote_q.left(dot);
        provider->search(remote_q, limit, [self, local, done, store, f, limit](QVector<Instrument> remote) {
            QVector<Instrument> merged = local;
            QVector<Instrument> fresh;
            for (auto r : remote) {
                if (!f.exchange.isEmpty() && r.exchange.compare(f.exchange, Qt::CaseInsensitive) != 0) continue;
                if (!f.type.isEmpty() && r.type.compare(f.type, Qt::CaseInsensitive) != 0) continue;
                r.id = store->upsert_instrument(r);
                if (std::none_of(merged.begin(), merged.end(), [&](const Instrument& x) { return x.id == r.id; })) merged.push_back(r);
                if (merged.size() >= limit) break;
            }
            QMetaObject::invokeMethod(qApp, [self, merged, done] {
                if (self) done(merged, true);
            });
        });
    });
}

void InstrumentMaster::ensure_exchange_master(const QString& exchange) {
    if (!provider_ || !provider_->available() || fetching_.contains(exchange)) return;
    const Millis week = 7LL * 86400000;
    if (QDateTime::currentMSecsSinceEpoch() - store_.master_fetched_at(exchange) < week && store_.instrument_count(exchange) > 0) return;
    fetching_.insert(exchange);
    QPointer<InstrumentMaster> self(this);
    auto* store = &store_;
    provider_->exchange_symbols(exchange, [self, store, exchange](QVector<Instrument> list) {
        if (!list.isEmpty()) {
            store->upsert_instruments(list);
            store->set_master_fetched_at(exchange, QDateTime::currentMSecsSinceEpoch());
        }
        QMetaObject::invokeMethod(qApp, [self, exchange] {
            if (!self) return;
            self->fetching_.remove(exchange);
            Q_EMIT self->master_updated(exchange);
        });
    });
}

// ================================================================ identifier validation
bool valid_isin(const QString& raw) {
    const QString isin = raw.trimmed().toUpper();
    if (isin.size() != 12 || !isin[0].isLetter() || !isin[1].isLetter() || !isin[11].isDigit()) return false;
    QString digits;
    for (int i = 0; i < 11; ++i) {
        const QChar c = isin[i];
        if (c.isDigit()) digits += c;
        else if (c >= 'A' && c <= 'Z') digits += QString::number(c.unicode() - 'A' + 10);
        else return false;
    }
    int sum = 0;
    bool dbl = true;  // from the rightmost digit of the expanded string
    for (int i = digits.size() - 1; i >= 0; --i) {
        int d = digits[i].digitValue();
        if (dbl) {
            d *= 2;
            if (d > 9) d -= 9;
        }
        sum += d;
        dbl = !dbl;
    }
    return (10 - sum % 10) % 10 == isin[11].digitValue();
}

bool valid_sedol(const QString& raw) {
    const QString s = raw.trimmed().toUpper();
    if (s.size() != 7) return false;
    static const int w[] = {1, 3, 1, 7, 3, 9};
    int sum = 0;
    for (int i = 0; i < 6; ++i) {
        const QChar c = s[i];
        int v;
        if (c.isDigit()) v = c.digitValue();
        else if (c >= 'B' && c <= 'Z' && QString("AEIOU").indexOf(c) < 0) v = c.unicode() - 'A' + 10;
        else return false;
        sum += v * w[i];
    }
    return s[6].isDigit() && (10 - sum % 10) % 10 == s[6].digitValue();
}

bool valid_cusip(const QString& raw) {
    const QString s = raw.trimmed().toUpper();
    if (s.size() != 9 || !s[8].isDigit()) return false;
    int sum = 0;
    for (int i = 0; i < 8; ++i) {
        const QChar c = s[i];
        int v;
        if (c.isDigit()) v = c.digitValue();
        else if (c >= 'A' && c <= 'Z') v = c.unicode() - 'A' + 10;
        else if (c == '*') v = 36;
        else if (c == '@') v = 37;
        else if (c == '#') v = 38;
        else return false;
        if (i % 2 == 1) v *= 2;
        sum += v / 10 + v % 10;
    }
    return (10 - sum % 10) % 10 == s[8].digitValue();
}

}  // namespace swa::market
