// SPDX-License-Identifier: Apache-2.0
#include <cmath>

#include "trading/data/market_data.hpp"

namespace trading::data {

Bar Bar::missing_slot(Timestamp open_t, Timestamp close_t) {
    Bar b;
    b.time_open = open_t;
    b.time_close = close_t;
    b.open = b.high = b.low = b.close = std::nan("");
    b.missing = true;
    return b;
}

Result<void> Bar::validate() const {
    if (missing) {
        if (time_close <= time_open) return Error(ErrorCode::InvalidArgument, "bar time_close must be after time_open", "data");
        return {};
    }
    if (!std::isfinite(open) || !std::isfinite(high) || !std::isfinite(low) || !std::isfinite(close))
        return Error(ErrorCode::InvalidArgument, "bar has non-finite OHLC", "data");
    if (low > high || open < low || open > high || close < low || close > high)
        return Error(ErrorCode::InvalidArgument, "bar OHLC is inconsistent (low/high bounds)", "data");
    if (time_close <= time_open) return Error(ErrorCode::InvalidArgument, "bar time_close must be after time_open", "data");
    if (volume.has_value() && volume.value() < 0) return Error(ErrorCode::InvalidArgument, "negative volume", "data");
    return {};
}

std::string_view to_string(SessionSelection s) noexcept { return s == SessionSelection::Regular ? "regular" : "extended"; }

std::string_view to_string(Adjustment a) noexcept {
    switch (a) {
        case Adjustment::Raw: return "raw";
        case Adjustment::Split: return "split";
        case Adjustment::SplitDividend: return "split_dividend";
    }
    return "raw";
}

Json SymbolInfo::to_json() const {
    Json j;
    j["provider_id"] = provider_id;
    j["canonical_symbol"] = canonical_symbol;
    j["ticker"] = ticker;
    j["exchange"] = exchange;
    j["description"] = description;
    j["type"] = type;
    j["currency"] = currency;
    j["timezone"] = timezone;
    j["min_tick"] = min_tick;
    j["price_precision"] = price_precision;
    j["point_value"] = point_value;
    if (!session_regular.empty()) j["session_regular"] = session_regular.to_json();
    if (!session_extended.empty()) j["session_extended"] = session_extended.to_json();
    return j;
}

Result<SymbolInfo> SymbolInfo::from_json(const Json& j) {
    if (!j.is_object()) return Error(ErrorCode::InvalidConfiguration, "symbol_info must be an object", "data");
    SymbolInfo s;
    s.provider_id = j.value("provider_id", "");
    s.canonical_symbol = j.value("canonical_symbol", "");
    s.ticker = j.value("ticker", "");
    s.exchange = j.value("exchange", "");
    s.description = j.value("description", "");
    s.type = j.value("type", "");
    s.currency = j.value("currency", "");
    s.timezone = j.value("timezone", "UTC");
    s.min_tick = j.value("min_tick", 0.01);
    s.price_precision = j.value("price_precision", 2);
    s.point_value = j.value("point_value", 1.0);
    if (j.contains("session_regular")) {
        TRADING_TRY_ASSIGN(r, time::SessionSpec::from_json(j["session_regular"]));
        s.session_regular = r;
    }
    if (j.contains("session_extended")) {
        TRADING_TRY_ASSIGN(e, time::SessionSpec::from_json(j["session_extended"]));
        s.session_extended = e;
    }
    return s;
}

Json DataContext::to_json() const {
    Json j;
    j["provider_id"] = provider_id;
    j["symbol"] = symbol;
    j["timeframe"] = timeframe.to_string();
    j["session"] = std::string(to_string(session));
    j["adjustment"] = std::string(to_string(adjustment));
    j["transform"] = transform;
    Json p = Json::object();
    for (const auto& [k, v] : transform_params) p[k] = v;
    j["transform_params"] = p;
    return j;
}

Result<DataContext> DataContext::from_json(const Json& j) {
    if (!j.is_object()) return Error(ErrorCode::InvalidConfiguration, "context must be an object", "data");
    DataContext c;
    c.provider_id = j.value("provider_id", "");
    c.symbol = j.value("symbol", "");
    TRADING_TRY_ASSIGN(tf, Timeframe::parse(j.value("timeframe", "1D")));
    c.timeframe = tf;
    c.session = j.value("session", "regular") == "extended" ? SessionSelection::Extended : SessionSelection::Regular;
    const auto adj = j.value("adjustment", "raw");
    c.adjustment = adj == "split" ? Adjustment::Split : adj == "split_dividend" ? Adjustment::SplitDividend : Adjustment::Raw;
    c.transform = j.value("transform", "Standard");
    if (j.contains("transform_params") && j["transform_params"].is_object())
        for (auto it = j["transform_params"].begin(); it != j["transform_params"].end(); ++it)
            c.transform_params[it.key()] = it.value().is_string() ? it.value().get<std::string>() : it.value().dump();
    return c;
}

std::string DataContext::key() const { return to_json().dump(); }

}  // namespace trading::data
