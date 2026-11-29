// SPDX-License-Identifier: Apache-2.0
// swa_ui: references to the services built at the composition root (no singletons, P11).
#pragma once

#include <QString>

#include <functional>

namespace swa {
namespace hub {
class DataHub;
}
namespace store {
class MarketStore;
class UserStore;
}  // namespace store
namespace market {
class MarketCalendar;
class InstrumentMaster;
}  // namespace market
namespace history {
class HistoryService;
class QuoteService;
class LocalApi;
}  // namespace history
namespace fx {
class FxService;
}
namespace indicators {
class IndicatorHost;
}
namespace scripting {
class ScriptRegistry;
class BuildService;
class PluginManager;
}  // namespace scripting
namespace portfolio {
class PortfolioService;
}
namespace eodhd {
class RequestPlanner;
}
namespace sources {
class SourceManager;
}

namespace ui {

struct AppContext {
    hub::DataHub* hub{nullptr};
    store::MarketStore* market{nullptr};
    store::UserStore* user{nullptr};
    market::MarketCalendar* calendar{nullptr};
    market::InstrumentMaster* master{nullptr};
    history::HistoryService* history{nullptr};
    history::QuoteService* quotes{nullptr};
    history::LocalApi* local_api{nullptr};
    fx::FxService* fx{nullptr};
    indicators::IndicatorHost* indicators{nullptr};
    scripting::ScriptRegistry* scripts{nullptr};
    scripting::BuildService* builds{nullptr};
    scripting::PluginManager* plugins{nullptr};
    portfolio::PortfolioService* portfolio{nullptr};
    eodhd::RequestPlanner* planner{nullptr};  // null in demo mode
    sources::SourceManager* sources{nullptr};  // other free sources that fill intraday gaps
    bool demo{false};
    QString data_source;  // "EODHD" or "Demo (synthetic)"
    std::function<void(const QString& script_id)> open_script;   // opens the script editor tab
    std::function<void()> request_api_key;
    std::function<void(const QString& source_id)> open_data_sources;  // Tools > Data sources, at that source
    std::function<void(const QString& id)> rebuild_script;       // build + hot reload
};

}  // namespace ui
}  // namespace swa
