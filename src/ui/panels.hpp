// SPDX-License-Identifier: Apache-2.0
// swa_ui panel windows: watchlist (design §16), portfolio (§17) and trigger events (§14).
#pragma once

#include <QHash>
#include <QLabel>
#include <QTimer>
#include <QWidget>

#include <memory>

#include "base/types.hpp"
#include "hub/hub.hpp"
#include "store/stores.hpp"
#include "ui/app_context.hpp"

class QTableWidget;
class QToolButton;
class QComboBox;
class QTreeWidget;
class QLineEdit;
class QVBoxLayout;
class QTabWidget;

namespace swa::ui {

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

class TriggerEventsPanel : public QWidget {
    Q_OBJECT
public:
    explicit TriggerEventsPanel(QWidget* parent = nullptr);
    void add(const TriggerEvent& e);

Q_SIGNALS:
    void activate(QString window_id, qint64 time);

private:
    QTreeWidget* tree_;
};

}  // namespace swa::ui
