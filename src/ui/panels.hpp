// SPDX-License-Identifier: Apache-2.0
// swa_ui panel windows: watchlist (design §16), portfolio (§17) and trigger events (§14).
#pragma once

#include <QHash>
#include <QLabel>
#include <QTimer>
#include <QWidget>

#include <map>
#include <memory>

#include "base/types.hpp"
#include "hub/hub.hpp"
#include "store/stores.hpp"
#include "ui/app_context.hpp"

class QHeaderView;

class QTableWidget;
class QToolButton;
class QComboBox;
class QTreeWidget;
class QLineEdit;
class QVBoxLayout;
class QTabWidget;

namespace swa::ui {

// A symbol's state now, shown as an icon at the start of every symbol in the Watchlist, Portfolio,
// Live symbols and Trigger events panels: a lightning bolt (Live: streamed), a snail (Delayed:
// polled, 15-20 min behind for shares) or a closed eye (Closed: its market is not trading).
enum class SymbolState { Unknown, Live, Delayed, Closed };
// Closed whenever the market is closed (whatever the feed); else Live when it streams (or the demo
// feed), Delayed when it is polled; Unknown when nothing feeds it.
SymbolState symbol_state(AppContext& ctx, const Instrument& in);
QIcon symbol_state_icon(SymbolState s);  // vector-drawn, so the same on every system
QString symbol_state_tip(SymbolState s);

// Columns of a panel table can be dragged to a new place. Their order and widths are remembered in
// the user settings under `key` (none without a store); right-clicking the header offers "Reset column order".
void remember_columns(QHeaderView* header, store::UserStore* user, const QString& key);

class WatchlistPanel : public QWidget {
    Q_OBJECT
public:
    WatchlistPanel(AppContext& ctx, QWidget* parent = nullptr);
    void add_symbol(const Instrument& in);
    bool live() const { return live_on_; }
    QJsonObject state() const;
    void restore(const QJsonObject& o);

Q_SIGNALS:
    void open_symbol(swa::Instrument in, bool new_window);

private:
    struct Row {
        store::WatchItem item;
        Instrument in;
        hub::QuoteSnapshot snap;
        bool has_snap{false};
        double fx_at_open{kNaN};
        Millis fx_open_time{0};
        double last_shown{kNaN};
        hub::Subscription snap_sub;
        hub::Subscription demand;
    };
    void reload();
    void rebuild_table();
    void update_row(int r);
    void subscribe_row(Row& row);
    void add_dialog();
    void settings_dialog();
    void context_menu(const QPoint& p);
    void persist_order();
    QStringList columns() const;
    AppContext& ctx_;
    qint64 list_id_{0};
    std::vector<std::unique_ptr<Row>> rows_;
    QTableWidget* table_;
    QToolButton* live_;
    QToolButton* display_;
    QComboBox* mode_;
    bool live_on_{true};
    bool base_mode_{false};
    QStringList cols_;
    int decimals_{-1};
    bool flash_{true};
    QColor up_{38, 166, 154}, down_{239, 83, 80};
    hub::Subscription plan_sub_;  // what Live means on this market-data plan
    hub::Subscription muted_sub_;
    QStringList muted_;           // switched off in the Live symbols panel
};

// Sets a Live toggle's tooltip for the plan (stream, delayed polling), or disables it when the
// plan has no quotes at all.
void apply_plan_to_live_button(QToolButton* live, const hub::PlanFeatures& f);

class PortfolioPanel : public QWidget {
    Q_OBJECT
public:
    PortfolioPanel(AppContext& ctx, QWidget* parent = nullptr);

Q_SIGNALS:
    void open_symbol(swa::Instrument in, bool new_window);

private:
    void refresh();
    void add_transaction(const store::TxnRow& initial);
    void edit_selected();
    void delete_selected();
    void settings_dialog();
    void export_csv();
    void import_csv();
    void check_splits();
    AppContext& ctx_;
    QToolButton* live_;
    QToolButton* display_;
    QHash<QString, QLabel*> status_;
    QTabWidget* tabs_;
    QTableWidget* positions_;
    QTableWidget* txns_;
    QLineEdit* filter_;
    hub::Subscription plan_sub_;
};

struct TriggerEvent {
    Millis time{0};
    QString symbol, window_title, window_id, layer, message;
};

// Live symbols: every symbol something wants live (chart windows, watchlist, portfolio, currency
// conversion), how it is fed (real-time stream slot or delayed polling) and who uses it. Its Live
// toggle switches a symbol off everywhere: it then takes no stream slot and is not polled, and the
// windows that use it show their last prices with "Live off".
class LiveSymbolsPanel : public QWidget {
    Q_OBJECT
public:
    explicit LiveSymbolsPanel(AppContext& ctx, QWidget* parent = nullptr);
    void set_muted(const QString& name, bool muted);  // as the row's Live toggle does
    QStringList muted() const { return muted_; }

private:
    void rebuild(const QVector<hub::LiveSymbol>& rows);
    void refresh_feeds();
    QString feed_text(const hub::LiveSymbol& s) const;

    AppContext& ctx_;
    QLabel* summary_;
    class QTreeWidget* tree_;
    QVector<hub::LiveSymbol> rows_;
    QStringList muted_;
    QHash<InstrumentId, hub::FeedStatus> feeds_;
    std::map<InstrumentId, hub::Subscription> feed_subs_;
    hub::Subscription rows_sub_, muted_sub_;
};

class TriggerEventsPanel : public QWidget {
    Q_OBJECT
public:
    explicit TriggerEventsPanel(AppContext* ctx = nullptr, QWidget* parent = nullptr);
    void add(const TriggerEvent& e);

Q_SIGNALS:
    void activate(QString window_id, qint64 time);

private:
    void refresh_states();
    AppContext* ctx_;
    QTreeWidget* tree_;
};

}  // namespace swa::ui
