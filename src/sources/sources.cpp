// SPDX-License-Identifier: Apache-2.0
#include "sources/sources.hpp"

#include <QDateTime>
#include <QDebug>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QTimeZone>
#include <QTimer>
#include <QUrlQuery>

#include <algorithm>
#include <cmath>

#include "base/base.hpp"
#include "store/stores.hpp"

namespace swa::sources {
namespace {

constexpr qint64 kMinute = 60000;

Millis now_ms() { return QDateTime::currentMSecsSinceEpoch(); }

QString rfc3339(Millis t) { return QDateTime::fromMSecsSinceEpoch(t, QTimeZone::UTC).toString(Qt::ISODate); }

Millis parse_time(const QString& s) {
    // "2026-11-27T10:00:00Z" or with fractional seconds ("...:00.000000000Z").
    QString x = s.left(19);
    if (x.size() < 19) return 0;
    const QDateTime d = QDateTime::fromString(x, "yyyy-MM-ddTHH:mm:ss");
    if (!d.isValid()) return 0;
    return QDateTime(d.date(), d.time(), QTimeZone::UTC).toMSecsSinceEpoch();
}

double num(const QJsonValue& v) {
    if (v.isString()) {
        bool ok = false;
        const double d = v.toString().toDouble(&ok);
        return ok ? d : kNaN;
    }
    return v.isDouble() ? v.toDouble() : kNaN;
}

BarRec minute_bar(Millis t, double o, double h, double l, double c, double v) {
    BarRec b;
    b.t = t;
    b.t_end = t + kMinute;
    b.o = o;
    b.h = h;
    b.l = l;
    b.c = c;
    b.v = v;
    return b;
}

bool sane(const BarRec& b) {
    return std::isfinite(b.o) && std::isfinite(b.h) && std::isfinite(b.l) && std::isfinite(b.c) && b.h >= b.l && b.o > 0 && b.c > 0;
}

void finish_bars(Parsed& p, Millis now) {
    std::sort(p.bars.begin(), p.bars.end(), [](const BarRec& a, const BarRec& b) { return a.t < b.t; });
    p.bars.erase(std::remove_if(p.bars.begin(), p.bars.end(), [&](const BarRec& b) { return b.t_end > now || !sane(b); }),
                 p.bars.end());
    p.bars.erase(std::unique(p.bars.begin(), p.bars.end(), [](const BarRec& a, const BarRec& b) { return a.t == b.t; }),
                 p.bars.end());
}

QString http_error(int status, const QByteArray& body) {
    if (status == 0) return "no connection";
    QString msg = QString::fromUtf8(body.left(200)).simplified();
    const auto doc = QJsonDocument::fromJson(body);
    if (doc.isObject()) {
        const auto o = doc.object();
        for (const char* k : {"message", "msg", "errorMessage", "error"})
            if (o.value(k).isString()) {
                msg = o.value(k).toString();
                break;
            }
    }
    return QString("HTTP %1%2").arg(status).arg(msg.isEmpty() ? QString() : ": " + msg.left(160));
}

// Crypto: EODHD's "BTC-USD.CC" -> {"BTC", "USD"}.
bool crypto_pair(const Instrument& in, QString& base, QString& quote) {
    if (in.synthetic || in.exchange.compare("CC", Qt::CaseInsensitive) != 0) return false;
    const auto parts = in.code.toUpper().split('-');
    if (parts.size() != 2 || parts[0].isEmpty() || parts[1].isEmpty()) return false;
    base = parts[0];
    quote = parts[1];
    return true;
}

// ---------------------------------------------------------------- Kraken
class Kraken final : public Source {
public:
    Kraken() {
        i_.id = "kraken";
        i_.index = 1;
        i_.name = "Kraken";
        i_.kind = "Crypto exchange (public market data)";
        i_.covers = "Crypto pairs traded on Kraken, e.g. BTC-USD, ETH-USD, ETH-GBP, BTC-EUR.";
        i_.data = "1-minute candles with no delay, for the last 12 hours (720 candles). Prices and volume are Kraken's own "
                  "trades, so they can differ slightly from EODHD's aggregated crypto prices.";
        i_.access = "Public: no account or key needed.";
        i_.limits = "Kraken asks for no more than about one OHLC request per second; the app sends at most one a second "
                    "and only when a chart has a gap.";
        i_.terms = "Public market data under Kraken's terms of service.";
        i_.signup_url = "https://www.kraken.com/";
        i_.docs_url = "https://docs.kraken.com/api/docs/rest-api/get-ohlc-data";
        i_.max_minutes_back = 720;
        i_.max_bars = 720;
        i_.min_gap_ms = 1100;
        i_.default_enabled = true;
    }
    const SourceInfo& info() const override { return i_; }
    QString map(const Instrument& in) const override {
        QString b, q;
        if (!crypto_pair(in, b, q)) return {};
        auto k = [](QString c) { return c == "BTC" ? QString("XBT") : c == "DOGE" ? QString("XDG") : c; };
        return k(b) + k(q);
    }
    Request request(const QString& native, Millis from, Millis, const QHash<QString, QString>&, const QString&) const override {
        QUrl u("https://api.kraken.com/0/public/OHLC");
        QUrlQuery q;
        q.addQueryItem("pair", native);
        q.addQueryItem("interval", "1");
        q.addQueryItem("since", QString::number(from / 1000 - 60));
        u.setQuery(q);
        return {u, {}};
    }
    Parsed parse(const QString&, const QByteArray& body, int status, Millis now) const override { return parse_kraken(body, status, now); }
    Request test_request(const QHash<QString, QString>&) const override {
        return {QUrl("https://api.kraken.com/0/public/Time"), {}};
    }

private:
    SourceInfo i_;
};

// ---------------------------------------------------------------- Coinbase
class Coinbase final : public Source {
public:
    Coinbase() {
        i_.id = "coinbase";
        i_.index = 2;
        i_.name = "Coinbase";
        i_.kind = "Crypto exchange (public market data)";
        i_.covers = "Crypto products listed on Coinbase, e.g. BTC-USD, ETH-GBP, SOL-EUR.";
        i_.data = "1-minute candles with no delay, reaching back months. Prices and volume are Coinbase's own trades.";
        i_.access = "Public: no account or key needed (Advanced Trade public candles endpoint).";
        i_.limits = "No daily quota is published for the public endpoint; the app sends at most 2 requests a second, "
                    "300 candles each, and only when a chart has a gap.";
        i_.terms = "Public market data under Coinbase's terms of service.";
        i_.signup_url = "https://www.coinbase.com/developer-platform/products/advanced-trade-api";
        i_.docs_url = "https://docs.cdp.coinbase.com/api-reference/advanced-trade-api/rest-api/public/get-public-product-candles";
        i_.max_bars = 300;
        i_.min_gap_ms = 500;
        i_.default_enabled = true;
    }
    const SourceInfo& info() const override { return i_; }
    QString map(const Instrument& in) const override {
        QString b, q;
        if (!crypto_pair(in, b, q)) return {};
        return b + "-" + q;
    }
    Request request(const QString& native, Millis from, Millis to, const QHash<QString, QString>&, const QString&) const override {
        QUrl u("https://api.coinbase.com/api/v3/brokerage/market/products/" + native + "/candles");
        QUrlQuery q;
        q.addQueryItem("start", QString::number(from / 1000));
        q.addQueryItem("end", QString::number(to / 1000));
        q.addQueryItem("granularity", "ONE_MINUTE");
        u.setQuery(q);
        return {u, {}};
    }
    Parsed parse(const QString&, const QByteArray& body, int status, Millis now) const override { return parse_coinbase(body, status, now); }
    Request test_request(const QHash<QString, QString>&) const override {
        return {QUrl("https://api.coinbase.com/api/v3/brokerage/market/products/BTC-USD"), {}};
    }

private:
    SourceInfo i_;
};

// ---------------------------------------------------------------- Binance
class Binance final : public Source {
public:
    Binance() {
        i_.id = "binance";
        i_.index = 3;
        i_.name = "Binance";
        i_.kind = "Crypto exchange (public market data)";
        i_.covers = "Crypto pairs on Binance Spot. USD pairs use Binance's USDT market (a stablecoin, not US dollars), "
                    "so it is off by default.";
        i_.data = "1-minute candles with no delay, 1,000 per request, reaching back years.";
        i_.access = "Public: no account or key needed (market-data-only host data-api.binance.vision).";
        i_.limits = "Weight-based per-IP limits far above what the app uses; at most 2 requests a second, only for gaps.";
        i_.terms = "Public market data under Binance's terms of use; availability depends on your country.";
        i_.signup_url = "https://www.binance.com/";
        i_.docs_url = "https://developers.binance.com/en/docs/products/spot/rest-api";
        i_.max_bars = 1000;
        i_.min_gap_ms = 500;
        i_.default_enabled = false;
    }
    const SourceInfo& info() const override { return i_; }
    QString map(const Instrument& in) const override {
        QString b, q;
        if (!crypto_pair(in, b, q)) return {};
        return b + (q == "USD" ? QString("USDT") : q);
    }
    Request request(const QString& native, Millis from, Millis to, const QHash<QString, QString>&, const QString&) const override {
        QUrl u("https://data-api.binance.vision/api/v3/klines");
        QUrlQuery q;
        q.addQueryItem("symbol", native);
        q.addQueryItem("interval", "1m");
        q.addQueryItem("startTime", QString::number(from));
        q.addQueryItem("endTime", QString::number(to - 1));
        q.addQueryItem("limit", "1000");
        u.setQuery(q);
        return {u, {}};
    }
    Parsed parse(const QString&, const QByteArray& body, int status, Millis now) const override { return parse_binance(body, status, now); }
    Request test_request(const QHash<QString, QString>&) const override {
        return {QUrl("https://data-api.binance.vision/api/v3/time"), {}};
    }

private:
    SourceInfo i_;
};

// ---------------------------------------------------------------- Alpaca
class Alpaca final : public Source {
public:
    Alpaca() {
        i_.id = "alpaca";
        i_.index = 4;
        i_.name = "Alpaca";
        i_.kind = "US market-data API (free Basic plan)";
        i_.covers = "US shares and ETFs (EODHD exchange US), all US venues (consolidated SIP).";
        i_.data = "1-minute SIP bars up to 15 minutes ago (the free plan's limit), including pre-market and after-hours. "
                  "The last 15 minutes come from EODHD's delayed quotes and the live stream as before.";
        i_.access = "A free Alpaca account and its API key pair (Key ID and Secret Key). No funding or subscription is needed: "
                    "the free Basic market-data plan comes with every account, and a paper-trading key works.";
        i_.limits = "200 requests a minute on the free plan; the app asks only for gaps, up to 10,000 bars per request.";
        i_.terms = "Alpaca's market-data terms apply: for your own use and display, not for redistribution.";
        i_.signup_url = "https://app.alpaca.markets/signup";
        i_.docs_url = "https://docs.alpaca.markets/us/reference/stockbars";
        i_.steps = {"Create a free account at alpaca.markets (no deposit needed).",
                    "In the dashboard, switch to Paper Trading and open the API Keys panel.",
                    "Choose Generate New Keys and copy the Key ID and the Secret Key (the secret is shown only once).",
                    "Paste both here and choose Test, then Save."};
        i_.fields = {{"key_id", "API key ID", "e.g. PK...", false}, {"secret", "Secret key", "shown once by Alpaca", true}};
        i_.delay_minutes = 15;
        i_.max_bars = 10000;
        i_.min_gap_ms = 350;
        i_.default_enabled = true;
    }
    const SourceInfo& info() const override { return i_; }
    QString map(const Instrument& in) const override {
        if (in.synthetic || in.exchange.compare("US", Qt::CaseInsensitive) != 0 || in.code.isEmpty()) return {};
        return in.code.toUpper().replace('-', '.');
    }
    Request request(const QString& native, Millis from, Millis to, const QHash<QString, QString>& cred, const QString& page) const override {
        QUrl u("https://data.alpaca.markets/v2/stocks/bars");
        QUrlQuery q;
        q.addQueryItem("symbols", native);
        q.addQueryItem("timeframe", "1Min");
        q.addQueryItem("start", rfc3339(from));
        q.addQueryItem("end", rfc3339(to));
        q.addQueryItem("limit", "10000");
        q.addQueryItem("adjustment", "raw");
        q.addQueryItem("feed", "sip");
        q.addQueryItem("sort", "asc");
        if (!page.isEmpty()) q.addQueryItem("page_token", page);
        u.setQuery(q);
        return {u, headers(cred)};
    }
    Parsed parse(const QString& native, const QByteArray& body, int status, Millis now) const override {
        return parse_alpaca(body, status, now, native);
    }
    Request test_request(const QHash<QString, QString>& cred) const override {
        const Millis now = now_ms();
        return request("AAPL", now - 10LL * 86400000, now - 86400000, cred, {});
    }

private:
    static QList<QPair<QByteArray, QByteArray>> headers(const QHash<QString, QString>& cred) {
        return {{"APCA-API-KEY-ID", cred.value("key_id").toUtf8()}, {"APCA-API-SECRET-KEY", cred.value("secret").toUtf8()}};
    }
    SourceInfo i_;
};

// ---------------------------------------------------------------- OANDA
class Oanda final : public Source {
public:
    Oanda() {
        i_.id = "oanda";
        i_.index = 5;
        i_.name = "OANDA";
        i_.kind = "FX broker API (free demo account)";
        i_.covers = "Forex pairs OANDA trades (EODHD exchange FOREX), e.g. EURUSD, GBPUSD, GBPEUR, USDJPY.";
        i_.data = "1-minute mid-price candles with no delay. These are OANDA's broker prices, not an interbank tape; "
                  "OANDA's volume is a tick count, so it is not shown.";
        i_.access = "A free OANDA demo (practice) account and its personal access token. No deposit or subscription is needed.";
        i_.limits = "OANDA allows far more than the app needs (about 100 requests a second); the app asks only for gaps, "
                    "up to 4,000 candles per request.";
        i_.terms = "OANDA's API terms apply: for your own use, not for redistribution.";
        i_.signup_url = "https://www.oanda.com/demo-account/";
        i_.docs_url = "https://developer.oanda.com/rest-live-v20/instrument-ep/";
        i_.steps = {"Open a free demo (practice) account at oanda.com.",
                    "Sign in to the account's Hub and open Tools > API (Manage API Access).",
                    "Generate a personal access token and copy it.",
                    "Paste it here and choose Test, then Save. Leave the account type as practice unless the token is "
                    "for a live account."};
        i_.fields = {{"token", "Personal access token", "from Manage API Access", true},
                     {"account_type", "Account type", "practice (default) or live", false, true}};
        i_.max_bars = 4000;
        i_.min_gap_ms = 250;
        i_.default_enabled = true;
    }
    const SourceInfo& info() const override { return i_; }
    QString map(const Instrument& in) const override {
        if (in.synthetic || in.exchange.compare("FOREX", Qt::CaseInsensitive) != 0) return {};
        const QString c = in.code.toUpper();
        if (c.size() != 6) return {};
        return oanda_pair(c.left(3), c.mid(3));
    }
    Request request(const QString& native, Millis from, Millis to, const QHash<QString, QString>& cred, const QString&) const override {
        QString pair = native;
        pair.remove('!');
        QUrl u(host(cred) + "/v3/instruments/" + pair + "/candles");
        QUrlQuery q;
        q.addQueryItem("granularity", "M1");
        q.addQueryItem("price", "M");
        q.addQueryItem("from", rfc3339(from));
        q.addQueryItem("to", rfc3339(to));
        u.setQuery(q);
        return {u, {{"Authorization", "Bearer " + cred.value("token").toUtf8()}}};
    }
    Parsed parse(const QString& native, const QByteArray& body, int status, Millis now) const override {
        return parse_oanda(body, status, now, native.endsWith('!'));
    }
    Request test_request(const QHash<QString, QString>& cred) const override {
        return {QUrl(host(cred) + "/v3/accounts"), {{"Authorization", "Bearer " + cred.value("token").toUtf8()}}};
    }

private:
    static QString host(const QHash<QString, QString>& cred) {
        return cred.value("account_type").trimmed().compare("live", Qt::CaseInsensitive) == 0 ? "https://api-fxtrade.oanda.com"
                                                                                             : "https://api-fxpractice.oanda.com";
    }
    SourceInfo i_;
};

}  // namespace

// ---------------------------------------------------------------- parsers
Parsed parse_kraken(const QByteArray& body, int status, Millis now) {
    Parsed p;
    const auto doc = QJsonDocument::fromJson(body);
    const auto o = doc.object();
    const auto errs = o.value("error").toArray();
    if (!errs.isEmpty()) {
        QStringList e;
        for (const auto& x : errs) e << x.toString();
        p.error = e.join("; ");
        p.unknown_symbol = p.error.contains("Unknown asset pair", Qt::CaseInsensitive);
        return p;
    }
    if (status != 200 || !doc.isObject()) {
        p.error = http_error(status, body);
        return p;
    }
    const auto res = o.value("result").toObject();
    for (auto it = res.begin(); it != res.end(); ++it) {
        if (it.key() == "last" || !it.value().isArray()) continue;
        for (const auto& rv : it.value().toArray()) {
            const auto r = rv.toArray();
            if (r.size() < 7) continue;
            p.bars.push_back(minute_bar(Millis(r[0].toDouble()) * 1000, num(r[1]), num(r[2]), num(r[3]), num(r[4]), num(r[6])));
        }
        break;
    }
    finish_bars(p, now);
    return p;
}

Parsed parse_coinbase(const QByteArray& body, int status, Millis now) {
    Parsed p;
    if (status != 200) {
        p.error = http_error(status, body);
        p.unknown_symbol = status == 404 || (status == 400 && body.contains("NOT_FOUND"));
        return p;
    }
    for (const auto& cv : QJsonDocument::fromJson(body).object().value("candles").toArray()) {
        const auto c = cv.toObject();
        p.bars.push_back(minute_bar(Millis(num(c.value("start"))) * 1000, num(c.value("open")), num(c.value("high")),
                                    num(c.value("low")), num(c.value("close")), num(c.value("volume"))));
    }
    finish_bars(p, now);
    return p;
}

Parsed parse_binance(const QByteArray& body, int status, Millis now) {
    Parsed p;
    if (status != 200) {
        p.error = http_error(status, body);
        p.unknown_symbol = status == 400 && body.contains("-1121");
        return p;
    }
    for (const auto& rv : QJsonDocument::fromJson(body).array()) {
        const auto r = rv.toArray();
        if (r.size() < 6) continue;
        p.bars.push_back(minute_bar(Millis(r[0].toDouble()), num(r[1]), num(r[2]), num(r[3]), num(r[4]), num(r[5])));
    }
    finish_bars(p, now);
    return p;
}

Parsed parse_alpaca(const QByteArray& body, int status, Millis now, const QString& symbol) {
    Parsed p;
    if (status != 200) {
        p.error = http_error(status, body);
        p.rejected_key = status == 401 || (status == 403 && !body.contains("subscription"));
        p.unknown_symbol = (status == 400 || status == 422) && body.contains("symbol");
        return p;
    }
    const auto o = QJsonDocument::fromJson(body).object();
    for (const auto& bv : o.value("bars").toObject().value(symbol).toArray()) {
        const auto b = bv.toObject();
        p.bars.push_back(minute_bar(parse_time(b.value("t").toString()), num(b.value("o")), num(b.value("h")), num(b.value("l")),
                                    num(b.value("c")), num(b.value("v"))));
    }
    p.next_page = o.value("next_page_token").toString();
    finish_bars(p, now);
    return p;
}

Parsed parse_oanda(const QByteArray& body, int status, Millis now, bool invert) {
    Parsed p;
    if (status != 200) {
        p.error = http_error(status, body);
        p.rejected_key = status == 401 || status == 403;
        p.unknown_symbol = status == 400 && body.contains("instrument");
        return p;
    }
    for (const auto& cv : QJsonDocument::fromJson(body).object().value("candles").toArray()) {
        const auto c = cv.toObject();
        if (!c.value("complete").toBool()) continue;
        const auto m = c.value("mid").toObject();
        double o = num(m.value("o")), h = num(m.value("h")), l = num(m.value("l")), cl = num(m.value("c"));
        if (invert) {
            if (!(o > 0 && h > 0 && l > 0 && cl > 0)) continue;
            const double nh = 1.0 / l, nl = 1.0 / h;
            o = 1.0 / o;
            cl = 1.0 / cl;
            h = nh;
            l = nl;
        }
        p.bars.push_back(minute_bar(parse_time(c.value("time").toString()), o, h, l, cl, kNaN));
    }
    finish_bars(p, now);
    return p;
}

QString oanda_pair(const QString& base, const QString& quote) {
    // OANDA's instrument names put the higher-ranked currency first (EUR_GBP, GBP_USD, USD_JPY, SGD_CHF...).
    static const QStringList rank = {"EUR", "GBP", "AUD", "NZD", "USD", "CAD", "SGD", "CHF", "HKD"};
    auto r = [&](const QString& c) {
        if (c == "JPY") return 1000;
        const int i = int(rank.indexOf(c));
        return i >= 0 ? i : 100;
    };
    if (r(base) <= r(quote)) return base + "_" + quote;
    return quote + "_" + base + "!";
}

std::vector<std::unique_ptr<Source>> make_sources() {
    std::vector<std::unique_ptr<Source>> v;
    v.push_back(std::make_unique<Kraken>());
    v.push_back(std::make_unique<Coinbase>());
    v.push_back(std::make_unique<Binance>());
    v.push_back(std::make_unique<Alpaca>());
    v.push_back(std::make_unique<Oanda>());
    return v;
}

QVector<PlannedSource> planned_sources() {
    const QString files = "Free 15-minute delayed trade files published every minute. Not used yet: the files list trades "
                          "per venue, which the app would have to download and build into bars, and the provider sets no "
                          "request quota to plan against.";
    return {
        {"LSEG Delayed Market Data", "London Stock Exchange (XLON), Turquoise", files, "https://dmd.lseg.com/"},
        {"Euronext delayed trade files", "Amsterdam, Brussels, Dublin, Lisbon, Milan, Oslo, Paris", files,
         "https://marketdata.euronext.com/data-reporting-service/trades-file"},
        {"Deutsche Börse delayed data", "Xetra, Börse Frankfurt and other group venues", files,
         "https://www.mds.deutsche-boerse.com/mds-en/real-time-data/Delayed-data"},
        {"Cboe Europe transparency files", "Cboe Europe equity venues", files,
         "https://www.cboe.com/markets/eu/equities/transparency-data/"},
        {"Nasdaq Nordic & Baltic reports", "Nasdaq Nordic and Baltic exchanges", files, "https://tradereports.nasdaq.com/"},
        {"Nordic Growth Market (NGM)", "NGM-traded Nordic securities", files, "https://www.ngm.se/en/the-exchange/market-data/delayed"},
        {"SiftingIO (free tier)", "US stocks, forex and crypto",
         "Free tier of 10,000 calls a month per market. Not used yet: a newer provider whose free tier is best-effort; "
         "Alpaca, OANDA and the crypto exchanges already cover the same markets.",
         "https://sifting.io/pricing"},
    };
}

// ---------------------------------------------------------------- SourceManager
SourceManager::SourceManager(store::MarketStore& market, store::UserStore* user, QObject* parent, Fetcher fetch_override)
    : QObject(parent), market_(market), user_(user), sources_(make_sources()), fetch_(std::move(fetch_override)), now_(now_ms) {
    if (!fetch_) nam_ = new QNetworkAccessManager(this);
    // Keys never reach the log, wherever they might appear.
    for (const auto& s : sources_)
        for (const auto& f : s->info().fields)
            if (f.secret)
                if (const QString v = base::SecretStore::read("source_" + s->info().id + "_" + f.key); !v.isEmpty()) base::add_secret(v);
}

SourceManager::~SourceManager() = default;

const Source* SourceManager::find(const QString& id) const {
    for (const auto& s : sources_)
        if (s->info().id == id) return s.get();
    return nullptr;
}

bool SourceManager::enabled(const QString& id) const {
    const auto* s = find(id);
    if (!s) return false;
    return user_ ? user_->setting("source_enabled/" + id, s->info().default_enabled).toBool() : s->info().default_enabled;
}

void SourceManager::set_enabled(const QString& id, bool on) {
    if (user_) user_->set_setting("source_enabled/" + id, on);
    qInfo().noquote() << "Data sources:" << id << (on ? "on" : "off");
    Q_EMIT changed();
}

bool SourceManager::suggest(const QString& id) const { return user_ ? user_->setting("source_suggest/" + id, true).toBool() : true; }

void SourceManager::set_suggest(const QString& id, bool on) {
    if (user_) user_->set_setting("source_suggest/" + id, on);
    Q_EMIT changed();
}

bool SourceManager::has_credential(const QString& id, const QString& field) const {
    return !base::SecretStore::read("source_" + id + "_" + field).isEmpty();
}

bool SourceManager::set_credential(const QString& id, const QString& field, const QString& value) {
    const QString name = "source_" + id + "_" + field;
    bool ok;
    if (value.trimmed().isEmpty()) {
        ok = base::SecretStore::remove(name) || base::SecretStore::read(name).isEmpty();
    } else {
        base::add_secret(value.trimmed());
        ok = base::SecretStore::write(name, value.trimmed());
    }
    errors_.remove(id);
    qInfo().noquote() << "Data sources:" << id << field << (value.trimmed().isEmpty() ? "removed" : "saved") << (ok ? "" : "(failed)");
    Q_EMIT changed();
    return ok;
}

QHash<QString, QString> SourceManager::credentials(const Source& s) const {
    QHash<QString, QString> c;
    for (const auto& f : s.info().fields) c.insert(f.key, base::SecretStore::read("source_" + s.info().id + "_" + f.key));
    return c;
}

QString SourceManager::saved_credential(const QString& id, const QString& field) const {
    return base::SecretStore::read("source_" + id + "_" + field);
}

bool SourceManager::configured(const Source& s) const {
    for (const auto& f : s.info().fields)
        if (!f.optional && !has_credential(s.info().id, f.key)) return false;
    return true;
}

State SourceManager::state(const QString& id) const {
    const auto* s = find(id);
    if (!s || !enabled(id)) return State::Off;
    return configured(*s) ? State::Ready : State::NeedsKey;
}

QString SourceManager::last_error(const QString& id) const { return errors_.value(id); }

bool SourceManager::usable(const Source& s, const Instrument& in) const {
    if (!enabled(s.info().id) || s.map(in).isEmpty()) return false;
    {
        std::lock_guard lock(m_);
        if (unsupported_.contains(s.info().id + ":" + QString::number(in.id))) return false;
    }
    return configured(s);
}

const Source* SourceManager::active_for(const Instrument& in) const {
    for (const auto& s : sources_)
        if (usable(*s, in)) return s.get();
    return nullptr;
}

QVector<const Source*> SourceManager::candidates(const Instrument& in) const {
    QVector<const Source*> v;
    std::lock_guard lock(m_);
    for (const auto& s : sources_)
        if (!s->map(in).isEmpty() && !unsupported_.contains(s->info().id + ":" + QString::number(in.id))) v.push_back(s.get());
    return v;
}

const Source* SourceManager::suggestion(const Instrument& in) const {
    if (active_for(in)) return nullptr;
    for (const auto* s : candidates(in))
        if (suggest(s->info().id) && (!configured(*s) || !enabled(s->info().id))) return s;
    return nullptr;
}

namespace {
// How far back a source is used instead of EODHD: its reach, or ten requests' worth, at most three days.
qint64 reach_minutes(const SourceInfo& i) {
    const qint64 budget = std::min<qint64>(3 * 1440, qint64(i.max_bars) * 10);
    return i.max_minutes_back > 0 ? std::min<qint64>(i.max_minutes_back, budget) : budget;
}
}  // namespace

Millis SourceManager::free_from(const Instrument& in, Millis now) const {
    if (in.synthetic) return 0;
    {
        std::lock_guard lock(m_);
        if (fail_until_.value(in.id, 0) > now) return 0;
    }
    Millis from = 0;
    for (const auto& s : sources_)
        if (usable(*s, in)) {
            const Millis f = now - reach_minutes(s->info()) * kMinute;
            from = from ? std::min(from, f) : f;
        }
    return from;
}

void SourceManager::retry(const Instrument& in) {
    last_attempt_.remove(in.id);
    done_to_.remove(in.id);
    std::lock_guard lock(m_);
    fail_until_.remove(in.id);
    for (const auto& s : sources_) unsupported_.remove(s->info().id + ":" + QString::number(in.id));
}

void SourceManager::request_fill(const Instrument& in, Millis from, Millis to) {
    QPointer<SourceManager> self(this);
    QMetaObject::invokeMethod(this, [self, in, from, to] {
        if (!self || to - from < kMinute) return;
        const Millis now = self->now_();
        if (self->busy_.contains(in.id)) return;
        if (now - self->last_attempt_.value(in.id, 0) < 60000) return;  // at most one fill a minute per instrument
        Job j;
        j.in = in;
        j.from = from;
        j.to = std::min(to, now);
        // Filled before: only the newest part can have changed (10 minutes overlap for late bars).
        if (const Millis d = self->done_to_.value(in.id, 0); d > 0) j.from = std::max(j.from, d - 10 * kMinute);
        if (j.to - j.from < kMinute) return;
        self->last_attempt_[in.id] = now;
        self->busy_.insert(in.id);
        j.source = -1;
        self->next_source(std::move(j));
    }, Qt::QueuedConnection);
}

void SourceManager::next_source(Job job) {
    const Millis now = now_();
    for (int i = job.source + 1; i < int(sources_.size()); ++i) {
        const Source& s = *sources_[size_t(i)];
        if (!usable(s, job.in)) continue;
        const auto& info = s.info();
        Millis f = job.from;
        if (info.max_minutes_back > 0) f = std::max(f, now - qint64(info.max_minutes_back - 1) * kMinute);
        const Millis t = std::min(job.to, now - qint64(info.delay_minutes) * kMinute);
        if (t - f < kMinute) continue;
        auto j = std::make_shared<Job>(job);
        j->source = i;
        j->native = s.map(job.in);
        j->chunk_from = f;
        j->rest_to = f;  // older than this source reaches: offered to the next ones afterwards
        j->page.clear();
        j->requests = 0;
        j->written = 0;
        j->first = j->last = 0;
        qInfo().noquote() << "Gap fill" << job.in.symbol() << "from" << info.name << ":"
                          << QDateTime::fromMSecsSinceEpoch(f, QTimeZone::UTC).toString("dd MMM HH:mm") << "to"
                          << QDateTime::fromMSecsSinceEpoch(t, QTimeZone::UTC).toString("dd MMM HH:mm") << "UTC";
        j->to = t;
        step(j);
        return;
    }
    finish(job);
}

void SourceManager::finish(const Job& job) {
    busy_.remove(job.in.id);
    const Millis now = now_();
    if (job.total == 0 && job.error) {
        // No free source answered: EODHD fills this instrument for the next 10 minutes.
        {
            std::lock_guard lock(m_);
            fail_until_[job.in.id] = now + 10 * kMinute;
        }
        qWarning().noquote() << "Gap fill" << job.in.symbol() << "- no free source answered; EODHD is used for 10 minutes";
        Q_EMIT fill_failed(job.in.id);
        return;
    }
    if (!job.error) done_to_[job.in.id] = std::max(done_to_.value(job.in.id, 0), job.to);
}

void SourceManager::step(std::shared_ptr<Job> job) {
    const Source& s = *sources_[size_t(job->source)];
    const auto& info = s.info();
    const Millis chunk_to = std::min(job->to, job->chunk_from + qint64(info.max_bars) * kMinute);
    const Request r = s.request(job->native, job->chunk_from, chunk_to, credentials(s), job->page);
    ++job->requests;
    QPointer<SourceManager> self(this);
    send(info.id, r, [self, job, chunk_to](int status, QByteArray body) {
        if (!self) return;
        const Source& s = *self->sources_[size_t(job->source)];
        const auto& info = s.info();
        const Millis now = self->now_();
        Parsed p = s.parse(job->native, body, status, now);
        // This source is done: report it, then offer what it could not reach to the next sources.
        auto source_done = [&] {
            qInfo().noquote() << "Gap fill" << job->in.symbol() << "from" << info.name << "-" << job->written << "bars received in"
                              << job->requests << (job->requests == 1 ? "request" : "requests")
                              << (job->written ? QString("(%1 to %2 UTC)")
                                                     .arg(QDateTime::fromMSecsSinceEpoch(job->first, QTimeZone::UTC).toString("dd MMM HH:mm"),
                                                          QDateTime::fromMSecsSinceEpoch(job->last, QTimeZone::UTC).toString("HH:mm"))
                                               : QString());
            if (job->written > 0) Q_EMIT self->filled(job->in.id, job->written, info.name);
            Job next = *job;
            next.to = job->rest_to;  // the older part, if this source did not reach it
            if (next.to - next.from < kMinute) return self->finish(next);
            self->next_source(std::move(next));
        };
        if (p.unknown_symbol || p.rejected_key) {
            if (p.unknown_symbol) {
                std::lock_guard lock(self->m_);
                self->unsupported_.insert(info.id + ":" + QString::number(job->in.id));
            }
            if (p.rejected_key) self->errors_[info.id] = "The key was refused (" + p.error + ")";
            qWarning().noquote() << "Gap fill" << job->in.symbol() << "-" << info.name
                                 << (p.unknown_symbol ? "does not carry this symbol" : "refused the key") << "(" + p.error + ")";
            Q_EMIT self->changed();
            // The whole range goes to the next source.
            Job next = *job;
            next.to = job->to;
            if (p.rejected_key) next.error = true;
            self->next_source(std::move(next));
            return;
        }
        if (!p.error.isEmpty()) {
            self->errors_[info.id] = p.error;
            job->error = true;
            qWarning().noquote() << "Gap fill" << job->in.symbol() << "-" << info.name << "answered" << p.error;
            Job next = *job;  // the next source tries what this one did not deliver
            next.to = job->written == 0 ? job->to : job->rest_to;
            self->next_source(std::move(next));
            return;
        }
        self->errors_.remove(info.id);
        QVector<BarRec> keep;
        for (auto b : p.bars) {
            if (b.t < job->chunk_from || b.t >= chunk_to) continue;
            b.status = quint16(kBarProvisional | alt_source_status(info.index));
            keep.push_back(b);
        }
        if (!keep.isEmpty()) {
            self->market_.write_bars(job->in.id, SourceInterval::M1, keep);
            job->written += int(keep.size());
            job->total += int(keep.size());
            if (!job->first || keep.front().t < job->first) job->first = keep.front().t;
            job->last = std::max(job->last, keep.back().t);
        }
        constexpr int kMaxRequests = 40;
        if (!p.next_page.isEmpty() && job->requests < kMaxRequests) {
            job->page = p.next_page;
            self->step(job);
            return;
        }
        job->page.clear();
        job->chunk_from = chunk_to;
        if (job->chunk_from < job->to - kMinute && job->requests < kMaxRequests) {
            self->step(job);
            return;
        }
        source_done();
    });
}

void SourceManager::send(const QString& source_id, const Request& r, std::function<void(int, QByteArray)> done) {
    if (fetch_) {
        fetch_(r, std::move(done));
        return;
    }
    // Requests to one source are spaced by its min_gap_ms.
    const Source* src = find(source_id);
    const Millis now = now_ms();
    const Millis at = std::max(next_allowed_.value(source_id, 0), now);
    next_allowed_[source_id] = at + (src ? src->info().min_gap_ms : 1000);
    const Millis wait = at - now;
    QPointer<SourceManager> self(this);
    auto go = [self, r, done = std::move(done)]() mutable {
        if (!self) return;
        QNetworkRequest req(r.url);
        req.setRawHeader("User-Agent", "ShareWatchingApp");
        req.setRawHeader("Accept", "application/json");
        for (const auto& [k, v] : r.headers) req.setRawHeader(k, v);
        req.setTransferTimeout(30000);
        QNetworkReply* reply = self->nam_->get(req);
        QObject::connect(reply, &QNetworkReply::finished, self, [reply, done = std::move(done)]() mutable {
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const QByteArray body = reply->readAll();
            reply->deleteLater();
            done(status, body);
        });
    };
    if (wait <= 0) go();
    else QTimer::singleShot(int(wait), this, std::move(go));
}

void SourceManager::test(const QString& id, const QHash<QString, QString>& cred, std::function<void(bool, QString)> done) {
    const Source* s = find(id);
    if (!s) return done(false, "Unknown source");
    for (const auto& f : s->info().fields)
        if (!f.optional && cred.value(f.key).trimmed().isEmpty()) return done(false, f.label + " is empty");
    for (const auto& f : s->info().fields)
        if (f.secret) base::add_secret(cred.value(f.key).trimmed());
    QHash<QString, QString> c;
    for (auto it = cred.begin(); it != cred.end(); ++it) c.insert(it.key(), it.value().trimmed());
    const QString name = s->info().name;
    send(id, s->test_request(c), [name, done = std::move(done)](int status, QByteArray body) {
        qInfo().noquote() << "Data sources: test of" << name << "- HTTP" << status;
        if (status == 200) return done(true, name + " accepted the request.");
        if (status == 401 || status == 403) return done(false, name + " refused the key (" + http_error(status, body) + ").");
        done(false, name + ": " + http_error(status, body));
    });
}

}  // namespace swa::sources
