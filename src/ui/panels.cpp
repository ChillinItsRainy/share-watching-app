// SPDX-License-Identifier: Apache-2.0
#include "ui/panels.hpp"

#include <QCheckBox>
#include <QIcon>
#include <QPixmap>
#include <QPainterPath>
#include <QPainter>
#include <QComboBox>
#include <QDateTime>
#include <QTimeZone>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QSpinBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QTextStream>
#include <QToolButton>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <cmath>

#include "fx/fx.hpp"
#include "history/history.hpp"
#include "market/market.hpp"
#include "portfolio/portfolio.hpp"
#include "ui/dialogs.hpp"

namespace swa::ui {

namespace {
QToolButton* tool(const QString& text, const QString& tip, QWidget* parent, bool checkable = false) {
    auto* b = new QToolButton(parent);
    b->setText(text);
    b->setToolTip(tip);
    b->setCheckable(checkable);
    b->setAutoRaise(true);
    return b;
}
QTableWidgetItem* cell(const QString& s, bool right = false) {
    auto* it = new QTableWidgetItem(s);
    if (right) it->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    return it;
}
QString money(double v, int dec = 2) { return std::isfinite(v) ? QLocale::system().toString(v, 'f', dec) : QStringLiteral("—"); }
}  // namespace

// ================================================================ symbol state icons
SymbolState symbol_state(AppContext& ctx, const Instrument& in) {
    if (!in.valid()) return SymbolState::Unknown;
    if (in.synthetic) return SymbolState::Live;  // the demo feed
    if (ctx.calendar && !ctx.calendar->is_open(in.exchange, QDateTime::currentMSecsSinceEpoch()).value_or(true))
        return SymbolState::Closed;
    if (ctx.hub) {
        if (const auto f = ctx.hub->last(hub::FeedStatusTopic{in.id})) {
            if (f->state == "live" || f->state == "demo") return SymbolState::Live;
            if (f->state == "delayed") return SymbolState::Delayed;
        }
        if (const auto q = ctx.hub->last(hub::SnapshotTopic{in.id})) {
            if (q->source == "ws" || q->source == "demo") return SymbolState::Live;
            if (q->source == "delayed") return SymbolState::Delayed;
        }
    }
    return SymbolState::Unknown;
}

QIcon symbol_state_icon(SymbolState st) {
    static QHash<int, QIcon> cache;
    if (st == SymbolState::Unknown) return {};
    if (cache.contains(int(st))) return cache.value(int(st));
    QPixmap pm(32, 32);
    pm.setDevicePixelRatio(2.0);  // drawn on a 16 x 16 grid, sharp on high-DPI screens
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    if (st == SymbolState::Live) {
        // Lightning bolt.
        QPolygonF bolt;
        bolt << QPointF(9.6, 0.8) << QPointF(3.2, 9.2) << QPointF(7.4, 9.2) << QPointF(6.0, 15.2) << QPointF(12.8, 6.4)
             << QPointF(8.6, 6.4) << QPointF(10.6, 0.8);
        p.setPen(QPen(QColor(230, 150, 0), 0.8));
        p.setBrush(QColor(255, 196, 0));
        p.drawPolygon(bolt);
    } else if (st == SymbolState::Delayed) {
        // Snail: body, head with eye stalks, and a spiral shell.
        p.setPen(QPen(QColor(85, 139, 47), 0.8));
        p.setBrush(QColor(156, 204, 101));
        p.drawRoundedRect(QRectF(0.8, 11.0, 14.4, 3.6), 1.8, 1.8);
        p.drawEllipse(QPointF(13.6, 10.4), 1.7, 1.7);
        p.setPen(QPen(QColor(85, 139, 47), 0.9));
        p.drawLine(QPointF(13.0, 9.2), QPointF(12.2, 5.8));
        p.drawLine(QPointF(14.4, 9.2), QPointF(15.2, 6.0));
        p.setBrush(QColor(85, 139, 47));
        p.drawEllipse(QPointF(12.2, 5.6), 0.7, 0.7);
        p.drawEllipse(QPointF(15.2, 5.8), 0.7, 0.7);
        p.setPen(QPen(QColor(109, 76, 65), 0.9));
        p.setBrush(QColor(188, 140, 110));
        p.drawEllipse(QPointF(6.8, 8.0), 4.8, 4.8);
        p.setBrush(Qt::NoBrush);
        QPainterPath spiral;
        spiral.moveTo(6.8, 8.0);
        spiral.arcTo(QRectF(5.6, 6.8, 2.4, 2.4), 0, 270);
        spiral.arcTo(QRectF(4.0, 5.2, 5.6, 5.6), 270, 300);
        p.drawPath(spiral);
    } else {
        // Closed eye: a lowered lid with lashes.
        p.setPen(QPen(QColor(144, 164, 174), 1.6, Qt::SolidLine, Qt::RoundCap));
        p.setBrush(Qt::NoBrush);
        QPainterPath lid;
        lid.moveTo(1.5, 6.5);
        lid.quadTo(8.0, 13.0, 14.5, 6.5);
        p.drawPath(lid);
        p.setPen(QPen(QColor(144, 164, 174), 1.3, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(4.0, 9.0), QPointF(2.8, 11.6));
        p.drawLine(QPointF(8.0, 9.8), QPointF(8.0, 12.8));
        p.drawLine(QPointF(12.0, 9.0), QPointF(13.2, 11.6));
    }
    p.end();
    QIcon icon(pm);
    cache.insert(int(st), icon);
    return icon;
}

QString symbol_state_tip(SymbolState st) {
    switch (st) {
        case SymbolState::Live: return "Live: real-time stream";
        case SymbolState::Delayed: return "Delayed: EODHD Live (Delayed) quotes, polled (15-20 min behind for shares)";
        case SymbolState::Closed: return "Closed: the market is not trading now";
        default: return {};
    }
}

// What "Live" means on this plan: streaming, delayed polling, or nothing (then locked out).
void apply_plan_to_live_button(QToolButton* live, const hub::PlanFeatures& f) {
    if (f.lacks(&hub::PlanFeatures::delayed_quotes)) {
        live->setEnabled(false);
        live->setToolTip("Live Update is not available: your EODHD plan includes no real-time or delayed quotes. "
                         "Prices come from stored daily bars.");
        return;
    }
    live->setEnabled(true);
    if (f.has(&hub::PlanFeatures::realtime))
        live->setToolTip("Live Update: on = real-time stream where a slot is allocated, else delayed quotes; off = one snapshot");
    else
        live->setToolTip(QString("Live Update: delayed quotes refreshed every %1 s; off = one snapshot. "
                                 "Your EODHD plan has no real-time stream%2.")
                             .arg(f.poll_seconds)
                             .arg(f.realtime == hub::Availability::Unknown ? " (still being checked)" : QString()));
}

// ================================================================ watchlist
void remember_columns(QHeaderView* h, store::UserStore* user, const QString& key) {
    h->setSectionsMovable(true);
    h->setFirstSectionMovable(true);
    if (user) {
        const QByteArray state = QByteArray::fromBase64(user->setting(key).toString().toLatin1());
        if (!state.isEmpty() && h->restoreState(state)) h->setSectionsMovable(true);
    }
    // Widths change often while dragging: save once things settle.
    auto* timer = new QTimer(h);
    timer->setSingleShot(true);
    timer->setInterval(400);
    QObject::connect(timer, &QTimer::timeout, h, [h, user, key] {
        if (user) user->set_setting(key, QString::fromLatin1(h->saveState().toBase64()));
    });
    QObject::connect(h, &QHeaderView::sectionMoved, timer, [timer] { timer->start(); });
    QObject::connect(h, &QHeaderView::sectionResized, timer, [timer] { timer->start(); });
    h->setContextMenuPolicy(Qt::CustomContextMenu);
    QObject::connect(h, &QHeaderView::customContextMenuRequested, h, [h, timer](const QPoint& p) {
        QMenu m(h);
        m.addAction("Reset column order", [h, timer] {
            for (int logical = 0; logical < h->count(); ++logical) h->moveSection(h->visualIndex(logical), logical);
            timer->start();
        });
        m.exec(h->mapToGlobal(p));
    });
}

WatchlistPanel::WatchlistPanel(AppContext& ctx, QWidget* parent) : QWidget(parent), ctx_(ctx) {
    // Status icons follow markets opening and closing.
    auto* clock = new QTimer(this);
    clock->setInterval(30000);
    connect(clock, &QTimer::timeout, this, [this] {
        for (int r = 0; r < int(rows_.size()); ++r) update_row(r);
    });
    clock->start();
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(2, 2, 2, 2);
    auto* bar = new QHBoxLayout();
    live_ = tool("Live", "Live Update: on = live feed where a slot is allocated, else delayed polling; off = one snapshot", this, true);
    live_->setChecked(ctx_.user->setting("watchlist_live", true).toBool());
    display_ = tool("Hide", "Display/Hide the watchlist", this, true);
    mode_ = new QComboBox(this);
    mode_->addItem("Original currency vs open");
    mode_->addItem("Base currency vs open");
    mode_->setCurrentIndex(ctx_.user->setting("watchlist_base_mode", false).toBool() ? 1 : 0);
    auto* add = tool("+ Add", "Add a symbol to the watchlist", this);
    auto* settings = tool("⚙", "Watchlist settings", this);
    bar->addWidget(live_);
    bar->addWidget(display_);
    bar->addWidget(mode_, 1);
    bar->addWidget(add);
    bar->addWidget(settings);
    v->addLayout(bar);
    table_ = new QTableWidget(this);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->verticalHeader()->hide();
    table_->verticalHeader()->setDefaultSectionSize(22);
    table_->setDragDropMode(QAbstractItemView::InternalMove);
    table_->setContextMenuPolicy(Qt::CustomContextMenu);
    table_->horizontalHeader()->setStretchLastSection(true);
    table_->horizontalHeader()->setSectionsMovable(true);
    table_->horizontalHeader()->setFirstSectionMovable(true);
    // Dragging a column header reorders the chosen columns (Settings shows the same order).
    connect(table_->horizontalHeader(), &QHeaderView::sectionMoved, this, [this] {
        auto* h = table_->horizontalHeader();
        QStringList order;
        for (int vis = 0; vis < h->count(); ++vis)
            if (auto* item = table_->horizontalHeaderItem(h->logicalIndex(vis))) order << item->text();
        if (order.size() != cols_.size() || order == cols_) return;
        cols_ = order;
        ctx_.user->set_setting("watchlist_columns", cols_);
        QTimer::singleShot(0, this, [this] { rebuild_table(); });
    });
    table_->horizontalHeader()->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(table_->horizontalHeader(), &QHeaderView::customContextMenuRequested, this, [this](const QPoint& p) {
        QMenu m(this);
        m.addAction("Choose and order columns…", [this] { settings_dialog(); });
        m.exec(table_->horizontalHeader()->mapToGlobal(p));
    });
    v->addWidget(table_, 1);
    live_on_ = live_->isChecked();
    base_mode_ = mode_->currentIndex() == 1;
    cols_ = ctx_.user->setting("watchlist_columns", QStringList{"Symbol", "Last", "Chg", "Chg %", "Currency", "Status"}).toStringList();
    decimals_ = ctx_.user->setting("watchlist_decimals", -1).toInt();
    flash_ = ctx_.user->setting("watchlist_flash", true).toBool();
    connect(live_, &QToolButton::toggled, this, [this](bool on) {
        live_on_ = on;
        ctx_.user->set_setting("watchlist_live", on);
        for (auto& r : rows_) subscribe_row(*r);
    });
    if (ctx_.hub)
        plan_sub_ = ctx_.hub->subscribe(hub::PlanTopic{}, this, [this](const hub::PlanFeatures& f) { apply_plan_to_live_button(live_, f); });
    setProperty("swaLiveUser", "Watchlist");  // named in the Live symbols panel
    if (ctx_.hub)
        muted_sub_ = ctx_.hub->subscribe(hub::LiveMutedTopic{}, this, [this](const QStringList& names) {
            muted_ = names;
            for (int r = 0; r < int(rows_.size()); ++r) update_row(r);
        });
    connect(display_, &QToolButton::toggled, this, [this](bool hidden) {
        table_->setVisible(!hidden);
        display_->setText(hidden ? "Show" : "Hide");
    });
    connect(mode_, &QComboBox::currentIndexChanged, this, [this](int i) {
        base_mode_ = i == 1;
        ctx_.user->set_setting("watchlist_base_mode", base_mode_);
        for (int r = 0; r < int(rows_.size()); ++r) update_row(r);
    });
    connect(add, &QToolButton::clicked, this, &WatchlistPanel::add_dialog);
    connect(settings, &QToolButton::clicked, this, &WatchlistPanel::settings_dialog);
    connect(table_, &QTableWidget::cellDoubleClicked, this, [this](int r, int) {
        if (r >= 0 && r < int(rows_.size())) Q_EMIT open_symbol(rows_[r]->in, false);
    });
    connect(table_, &QTableWidget::customContextMenuRequested, this, &WatchlistPanel::context_menu);
    connect(table_->model(), &QAbstractItemModel::rowsMoved, this, [this] { persist_order(); });
    connect(ctx_.fx, &fx::FxService::rates_changed, this, [this] {
        if (base_mode_)
            for (int r = 0; r < int(rows_.size()); ++r) update_row(r);
    });
    reload();
}

QStringList WatchlistPanel::columns() const { return cols_; }

void WatchlistPanel::reload() {
    auto lists = ctx_.user->watchlists();
    if (lists.isEmpty()) {
        list_id_ = ctx_.user->add_watchlist("Watchlist");
        // First run: seed the list with a few instruments known to the store.
        QStringList seed = ctx_.demo ? QStringList{"DEMO1.US", "DEMO2.US", "DEMOWLD.LSE", "DEMODE.XETRA", "DEMOBTC-USD.CC", "GBPUSD.FOREX"}
                                     : QStringList{"AAPL.US", "MSFT.US", "VWRL.LSE", "EURUSD.FOREX", "BTC-USD.CC"};
        for (const auto& s : seed) {
            store::WatchItem it;
            it.list_id = list_id_;
            it.symbol = s;
            if (auto in = ctx_.master->resolve(s)) it.instrument = in->id;
            else if (!ctx_.demo) {
                Instrument in;
                const int dot = s.lastIndexOf('.');
                in.code = s.left(dot);
                in.exchange = s.mid(dot + 1);
                in.currency = in.exchange == "LSE" ? "GBX" : "USD";
                it.instrument = ctx_.master->ensure(in);
            } else continue;
            ctx_.user->add_watch_item(it);
        }
    } else {
        list_id_ = lists.front().id;
    }
    for (const auto& old : rows_) {
        ctx_.quotes->unwatch(old->in.id);
        ctx_.fx->release(old->in.currency);
    }
    rows_.clear();
    for (const auto& it : ctx_.user->watch_items(list_id_)) {
        auto row = std::make_unique<Row>();
        row->item = it;
        if (auto in = ctx_.master->resolve(it.symbol)) row->in = *in;
        else continue;
        ctx_.quotes->watch(row->in);
        ctx_.fx->need(row->in.currency);
        rows_.push_back(std::move(row));
    }
    rebuild_table();
    for (auto& r : rows_) subscribe_row(*r);
}

void WatchlistPanel::subscribe_row(Row& row) {
    const InstrumentId id = row.in.id;
    row.snap_sub = ctx_.hub->subscribe(hub::SnapshotTopic{id}, this, [this, id](const hub::QuoteSnapshot& s) {
        for (int r = 0; r < int(rows_.size()); ++r)
            if (rows_[r]->in.id == id) {
                const bool first = !rows_[r]->has_snap;
                rows_[r]->snap = s;
                rows_[r]->has_snap = true;
                update_row(r);
                if (first) table_->resizeColumnsToContents();
            }
    }, hub::Throttle::latest(100));
    // Live demand (priority 3) only while Live Update is on.
    if (live_on_) row.demand = ctx_.hub->subscribe(hub::TradeTopic{id}, this, [](const hub::TradeEvent&) {}, hub::Throttle::latest(1000), hub::WatchlistDemand);
    else row.demand.reset();
}

void WatchlistPanel::rebuild_table() {
    // The header shows cols_ in order: put any dragged sections back in place first.
    auto* h = table_->horizontalHeader();
    {
        const QSignalBlocker quiet(h);  // not a user's move: the order is already in cols_
        for (int logical = 0; logical < h->count(); ++logical)
            if (h->visualIndex(logical) != logical) h->moveSection(h->visualIndex(logical), logical);
    }
    table_->clear();
    table_->setColumnCount(cols_.size());
    table_->setHorizontalHeaderLabels(cols_);
    table_->setRowCount(int(rows_.size()));
    for (int r = 0; r < int(rows_.size()); ++r) update_row(r);
    table_->resizeColumnsToContents();
}

void WatchlistPanel::update_row(int r) {
    if (r < 0 || r >= int(rows_.size())) return;
    Row& row = *rows_[r];
    const auto& s = row.snap;
    const QString base = ctx_.fx->base_currency();
    double last = s.last, open = s.open;
    QString ccy = row.in.currency;
    if (base_mode_) {
        const auto now = ctx_.fx->live(row.in.currency, base);
        if (row.fx_open_time != s.session_open_time || !std::isfinite(row.fx_at_open)) {
            const auto at_open = ctx_.fx->historical(row.in.currency, base, s.session_open_time);
            row.fx_at_open = at_open.valid() ? at_open.value : (now.valid() ? now.value : kNaN);
            row.fx_open_time = s.session_open_time;
        }
        last = now.valid() ? s.last * now.value : kNaN;
        open = std::isfinite(row.fx_at_open) ? s.open * row.fx_at_open : kNaN;
        ccy = base;
    }
    const double chg = last - open;
    const double pct = open != 0 ? 100.0 * chg / open : kNaN;
    const int dec = row.item.decimals >= 0 ? row.item.decimals : decimals_;
    QString status;
    // The market state comes first: a stream can send quotes while nothing trades (forex at weekends).
    const bool closed = !row.in.synthetic && ctx_.calendar &&
                        !ctx_.calendar->is_open(row.in.exchange, QDateTime::currentMSecsSinceEpoch()).value_or(true);
    if (!row.has_snap) status = "…";
    else if (s.source == "demo") status = "Demo";
    else if (closed) status = "Closed";
    else if (s.live) status = "Live";
    else if (s.source == "delayed") status = QString("Delayed %1 min").arg(s.delay_minutes);
    else status = s.stale ? "Stale" : "Closed";
    const QString date_tag = s.session_open_time && QDateTime::fromMSecsSinceEpoch(s.session_open_time).date() != QDate::currentDate()
                                 ? " (" + QDateTime::fromMSecsSinceEpoch(s.session_open_time).date().toString("dd MMM") + ")"
                                 : QString();
    for (int c = 0; c < cols_.size(); ++c) {
        const QString& col = cols_[c];
        QString text;
        bool right = true;
        if (col == "Symbol") {
            text = row.item.display_name.isEmpty() ? row.in.symbol() : row.item.display_name;
            right = false;
        } else if (col == "Description") {
            text = row.in.name;
            right = false;
        } else if (col == "Last") text = format_price(last, dec);
        else if (col == "Chg") text = std::isfinite(chg) ? (chg >= 0 ? "+" : "") + format_price(chg, dec) + date_tag : QStringLiteral("—");
        else if (col == "Chg %") text = std::isfinite(pct) ? QString("%1%2%").arg(pct >= 0 ? "+" : "").arg(pct, 0, 'f', 2) : QStringLiteral("—");
        else if (col == "Currency") {
            text = ccy + (base_mode_ ? " (conv.)" : "");
            right = false;
        } else if (col == "Status") {
            text = status;
            right = false;
        } else if (col == "Updated") text = s.time ? QDateTime::fromMSecsSinceEpoch(s.time).toString("HH:mm:ss") : QString();
        else if (col == "High") text = format_price(base_mode_ ? kNaN : s.high, dec);
        else if (col == "Low") text = format_price(base_mode_ ? kNaN : s.low, dec);
        else if (col == "Volume") text = std::isfinite(s.volume) ? QLocale::system().toString(s.volume, 'f', 0) : QStringLiteral("—");
        else if (col == "Prev close") text = format_price(base_mode_ ? kNaN : s.previous_close, dec);
        auto* it = table_->item(r, c);
        if (!it) {
            it = cell(text, right);
            table_->setItem(r, c, it);
        } else {
            it->setText(text);
        }
        if (col == "Symbol") {
            const SymbolState st = status == "Live" ? SymbolState::Live
                                   : status.startsWith("Delayed") ? SymbolState::Delayed
                                   : status == "Closed" ? SymbolState::Closed
                                   : status == "Demo" ? SymbolState::Live
                                                      : SymbolState::Unknown;
            it->setIcon(symbol_state_icon(st));
            it->setToolTip(symbol_state_tip(st));
        }
        if (col == "Chg" || col == "Chg %") it->setForeground(std::isfinite(chg) ? (chg >= 0 ? up_ : down_) : palette().text().color());
        if (col == "Status" && (status.startsWith("Delayed") || status == "Stale")) it->setForeground(QColor(255, 152, 0));
        if (col == "Last") {
            it->setToolTip(base_mode_ ? QString("Converted at the live rate; rate source shown in the FX panel") : QString());
            if (flash_ && std::isfinite(row.last_shown) && std::isfinite(last) && last != row.last_shown) {
                QColor bg = last > row.last_shown ? up_ : down_;
                bg.setAlpha(90);
                it->setBackground(bg);
                QTimer::singleShot(450, table_, [this, r, c] {
                    if (auto* x = table_->item(r, c)) x->setBackground(Qt::NoBrush);
                });
            }
            row.last_shown = last;
        }
    }
}

void WatchlistPanel::add_symbol(const Instrument& in) {
    for (const auto& r : rows_)
        if (r->in.id == in.id) return;
    store::WatchItem it;
    it.list_id = list_id_;
    it.symbol = in.symbol();
    it.instrument = in.id;
    it.id = ctx_.user->add_watch_item(it);
    if (it.id <= 0) {
        QMessageBox::warning(this, "Watchlist", "Could not add " + in.symbol() + " to the watchlist (see the log for the database error).");
        return;
    }
    auto row = std::make_unique<Row>();
    row->item = it;
    row->in = in;
    ctx_.quotes->watch(in);
    ctx_.fx->need(in.currency);
    subscribe_row(*row);
    rows_.push_back(std::move(row));
    table_->setRowCount(int(rows_.size()));
    update_row(int(rows_.size()) - 1);
}

void WatchlistPanel::add_dialog() {
    SymbolSearchDialog d(ctx_, this);
    if (d.exec() != QDialog::Accepted || !d.selected()) return;
    auto in = *d.selected();
    if (!in.id) in.id = ctx_.master->ensure(in);
    add_symbol(in);
}

void WatchlistPanel::persist_order() {
    QVector<qint64> ids;
    for (const auto& r : rows_) ids << r->item.id;
    ctx_.user->reorder_watch_items(list_id_, ids);
}

void WatchlistPanel::context_menu(const QPoint& p) {
    const int r = table_->rowAt(p.y());
    if (r < 0 || r >= int(rows_.size())) return;
    QMenu m(this);
    auto* open = m.addAction("Open in active window");
    auto* open_new = m.addAction("Open in new window");
    auto* rename = m.addAction("Display name…");
    auto* dec = m.addAction("Decimals…");
    auto* up = m.addAction("Move up");
    auto* down = m.addAction("Move down");
    m.addSeparator();
    auto* remove = m.addAction("Remove");
    auto* chosen = m.exec(table_->viewport()->mapToGlobal(p));
    if (!chosen) return;
    Row& row = *rows_[r];
    if (chosen == open) Q_EMIT open_symbol(row.in, false);
    else if (chosen == open_new) Q_EMIT open_symbol(row.in, true);
    else if (chosen == rename) {
        bool ok = false;
        const QString n = QInputDialog::getText(this, "Display name", "Display name (empty = symbol)", QLineEdit::Normal, row.item.display_name, &ok);
        if (ok) {
            row.item.display_name = n;
            ctx_.user->update_watch_item(row.item);
            update_row(r);
        }
    } else if (chosen == dec) {
        bool ok = false;
        const int d = QInputDialog::getInt(this, "Decimals", "Decimals (-1 = automatic)", row.item.decimals, -1, 10, 1, &ok);
        if (ok) {
            row.item.decimals = d;
            ctx_.user->update_watch_item(row.item);
            update_row(r);
        }
    } else if (chosen == up || chosen == down) {
        const int to = chosen == up ? r - 1 : r + 1;
        if (to < 0 || to >= int(rows_.size())) return;
        std::swap(rows_[r], rows_[to]);
        persist_order();
        update_row(r);
        update_row(to);
    } else if (chosen == remove) {
        ctx_.user->remove_watch_item(row.item.id);
        ctx_.quotes->unwatch(row.in.id);
        ctx_.fx->release(row.in.currency);  // the row's FX rate is no longer needed
        rows_.erase(rows_.begin() + r);
        table_->removeRow(r);
    }
}

void WatchlistPanel::settings_dialog() {
    QDialog d(this);
    d.setWindowTitle("Watchlist settings");
    auto* f = new QFormLayout(&d);
    auto* cols = new QListWidget(&d);
    const QStringList all = {"Symbol", "Description", "Last", "Chg", "Chg %", "Currency", "Status", "Updated", "High", "Low", "Volume", "Prev close"};
    for (const auto& c : cols_) {
        auto* it = new QListWidgetItem(c, cols);
        it->setCheckState(Qt::Checked);
    }
    for (const auto& c : all)
        if (!cols_.contains(c)) {
            auto* it = new QListWidgetItem(c, cols);
            it->setCheckState(Qt::Unchecked);
        }
    cols->setDragDropMode(QAbstractItemView::InternalMove);
    f->addRow("Columns (drag to reorder)", cols);
    auto* dec = new QSpinBox(&d);
    dec->setRange(-1, 10);
    dec->setValue(decimals_);
    dec->setSpecialValueText("auto");
    f->addRow("Decimals", dec);
    auto* flash = new QCheckBox("Flash on change", &d);
    flash->setChecked(flash_);
    f->addRow(flash);
    auto* poll = new QSpinBox(&d);
    poll->setRange(15, 3600);
    poll->setSuffix(" s");
    poll->setValue(ctx_.user->setting("poll_seconds", 60).toInt());
    f->addRow("Delayed polling interval", poll);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
    f->addRow(bb);
    connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    if (d.exec() != QDialog::Accepted) return;
    cols_.clear();
    for (int i = 0; i < cols->count(); ++i)
        if (cols->item(i)->checkState() == Qt::Checked) cols_ << cols->item(i)->text();
    if (cols_.isEmpty()) cols_ = {"Symbol", "Last"};
    decimals_ = dec->value();
    flash_ = flash->isChecked();
    ctx_.user->set_setting("watchlist_columns", cols_);
    ctx_.user->set_setting("watchlist_decimals", decimals_);
    ctx_.user->set_setting("watchlist_flash", flash_);
    ctx_.user->set_setting("poll_seconds", poll->value());
    rebuild_table();
}

QJsonObject WatchlistPanel::state() const {
    return QJsonObject{{"live", live_on_}, {"base_mode", base_mode_}, {"hidden", display_->isChecked()}};
}

void WatchlistPanel::restore(const QJsonObject& o) {
    if (o.isEmpty()) return;
    live_->setChecked(o["live"].toBool(true));
    mode_->setCurrentIndex(o["base_mode"].toBool() ? 1 : 0);
    display_->setChecked(o["hidden"].toBool(false));
}

// ================================================================ portfolio
PortfolioPanel::PortfolioPanel(AppContext& ctx, QWidget* parent) : QWidget(parent), ctx_(ctx) {
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(2, 2, 2, 2);
    auto* bar = new QHBoxLayout();
    live_ = tool("Live", "Live Update: value positions from the live feed (else the last stored close)", this, true);
    live_->setChecked(ctx_.portfolio->live());
    if (ctx_.hub)
        plan_sub_ = ctx_.hub->subscribe(hub::PlanTopic{}, this, [this](const hub::PlanFeatures& f) {
            apply_plan_to_live_button(live_, f);
            if (!f.lacks(&hub::PlanFeatures::delayed_quotes))
                live_->setToolTip(f.has(&hub::PlanFeatures::realtime)
                                      ? "Live Update: value positions from the real-time stream (else the last stored close)"
                                      : QString("Live Update: value positions from delayed quotes, refreshed every %1 s "
                                                "(your EODHD plan has no real-time stream)").arg(f.poll_seconds));
        });
    display_ = tool("Hide", "Display/Hide the portfolio", this, true);
    auto* add = tool("+ Transaction", "Add a transaction", this);
    auto* settings = tool("⚙", "Portfolio settings (name, base currency, cost basis)", this);
    auto* io = tool("CSV", "Import or export transactions", this);
    auto* menu = new QMenu(io);
    menu->addAction("Export transactions…", this, &PortfolioPanel::export_csv);
    menu->addAction("Import transactions…", this, &PortfolioPanel::import_csv);
    io->setMenu(menu);
    io->setPopupMode(QToolButton::InstantPopup);
    bar->addWidget(live_);
    bar->addWidget(display_);
    bar->addStretch();
    bar->addWidget(add);
    bar->addWidget(io);
    bar->addWidget(settings);
    v->addLayout(bar);
    auto* content = new QWidget(this);
    auto* cv = new QVBoxLayout(content);
    cv->setContentsMargins(0, 0, 0, 0);
    auto* grid = new QGridLayout();
    const QStringList keys = {"Total value", "Cash", "Invested", "Total G/L", "Unrealised", "Realised", "Income", "Fees", "Day change"};
    for (int i = 0; i < keys.size(); ++i) {
        auto* k = new QLabel(keys[i], content);
        k->setStyleSheet("color: gray; font-size: 10px;");
        auto* val = new QLabel("—", content);
        val->setStyleSheet("font-weight: bold;");
        grid->addWidget(k, (i / 3) * 2, i % 3);
        grid->addWidget(val, (i / 3) * 2 + 1, i % 3);
        status_[keys[i]] = val;
    }
    cv->addLayout(grid);
    tabs_ = new QTabWidget(content);
    positions_ = new QTableWidget(content);
    positions_->setColumnCount(12);
    positions_->setHorizontalHeaderLabels({"Symbol", "Description", "Units", "Avg cost", "Last", "Value (ccy)", "Value (base)",
                                           "Unrealised", "Unrealised %", "Realised", "Day chg", "Weight %"});
    positions_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    positions_->setSelectionBehavior(QAbstractItemView::SelectRows);
    positions_->verticalHeader()->hide();
    positions_->verticalHeader()->setDefaultSectionSize(22);
    tabs_->addTab(positions_, "Positions");
    auto* tx = new QWidget(content);
    auto* tv = new QVBoxLayout(tx);
    tv->setContentsMargins(0, 0, 0, 0);
    auto* trow = new QHBoxLayout();
    filter_ = new QLineEdit(tx);
    filter_->setPlaceholderText("Filter transactions (symbol, type, notes)");
    auto* edit = new QToolButton(tx);
    edit->setText("Edit");
    auto* del = new QToolButton(tx);
    del->setText("Delete");
    trow->addWidget(filter_, 1);
    trow->addWidget(edit);
    trow->addWidget(del);
    tv->addLayout(trow);
    txns_ = new QTableWidget(tx);
    txns_->setColumnCount(10);
    txns_->setHorizontalHeaderLabels({"Date", "Type", "Symbol", "Units", "Price", "Total", "Fee", "Amount", "Currency", "Notes"});
    txns_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    txns_->setSelectionBehavior(QAbstractItemView::SelectRows);
    txns_->verticalHeader()->hide();
    txns_->verticalHeader()->setDefaultSectionSize(22);
    remember_columns(positions_->horizontalHeader(), ctx_.user, "portfolio_position_columns");
    remember_columns(txns_->horizontalHeader(), ctx_.user, "portfolio_transaction_columns");
    tv->addWidget(txns_, 1);
    tabs_->addTab(tx, "Transactions");
    cv->addWidget(tabs_, 1);
    v->addWidget(content, 1);
    connect(live_, &QToolButton::toggled, this, [this](bool on) { ctx_.portfolio->set_live(on); });
    connect(display_, &QToolButton::toggled, this, [content, this](bool hidden) {
        content->setVisible(!hidden);
        display_->setText(hidden ? "Show" : "Hide");
    });
    connect(add, &QToolButton::clicked, this, [this] {
        store::TxnRow t;
        t.type = "buy";
        add_transaction(t);
    });
    connect(settings, &QToolButton::clicked, this, &PortfolioPanel::settings_dialog);
    connect(edit, &QToolButton::clicked, this, &PortfolioPanel::edit_selected);
    connect(del, &QToolButton::clicked, this, &PortfolioPanel::delete_selected);
    connect(txns_, &QTableWidget::cellDoubleClicked, this, [this] { edit_selected(); });
    connect(filter_, &QLineEdit::textChanged, this, &PortfolioPanel::refresh);
    connect(positions_, &QTableWidget::cellDoubleClicked, this, [this](int r, int) {
        const auto& pos = ctx_.portfolio->valuation().positions;
        const QString sym = positions_->item(r, 0) ? positions_->item(r, 0)->text() : QString();
        for (const auto& p : pos)
            if (p.symbol == sym)
                if (auto in = ctx_.master->resolve(sym)) Q_EMIT open_symbol(*in, false);
    });
    connect(ctx_.portfolio, &portfolio::PortfolioService::changed, this, &PortfolioPanel::refresh);
    auto* clock = new QTimer(this);  // status icons follow markets opening and closing
    clock->setInterval(30000);
    connect(clock, &QTimer::timeout, this, &PortfolioPanel::refresh);
    clock->start();
    refresh();
    QTimer::singleShot(3000, this, &PortfolioPanel::check_splits);
}

void PortfolioPanel::refresh() {
    const auto& val = ctx_.portfolio->valuation();
    const auto& s = val.summary;
    const QString b = " " + s.base;
    status_["Total value"]->setText(money(s.total_value) + b + (s.fx_missing ? " ⚠" : ""));
    status_["Cash"]->setText(money(s.cash) + b);
    status_["Invested"]->setText(money(s.invested) + b);
    status_["Total G/L"]->setText(money(s.total_gl) + (std::isfinite(s.total_gl_pct) ? QString(" (%1%)").arg(s.total_gl_pct, 0, 'f', 2) : QString()));
    status_["Unrealised"]->setText(money(s.unrealised));
    status_["Realised"]->setText(money(s.realised));
    status_["Income"]->setText(money(s.income));
    status_["Fees"]->setText(money(s.fees));
    status_["Day change"]->setText(money(s.day_change));
    for (const char* k : {"Total G/L", "Unrealised", "Realised", "Day change"}) {
        const double v = QString(k) == "Total G/L" ? s.total_gl : QString(k) == "Unrealised" ? s.unrealised : QString(k) == "Realised" ? s.realised : s.day_change;
        status_[k]->setStyleSheet(QString("font-weight: bold; color: %1;").arg(v >= 0 ? "#26a69a" : "#ef5350"));
    }
    if (s.fx_missing) status_["Total value"]->setToolTip("Some FX rates are missing; affected values are excluded, never assumed 1.0");
    const bool show_closed = ctx_.portfolio->portfolio().show_closed;
    positions_->setRowCount(0);
    for (const auto& p : val.positions) {
        if (p.closed() && !show_closed) continue;
        const int r = positions_->rowCount();
        positions_->insertRow(r);
        positions_->setItem(r, 0, cell(p.symbol));
        positions_->setItem(r, 1, cell(p.description));
        positions_->setItem(r, 2, cell(QString::number(p.units, 'g', 10), true));
        positions_->setItem(r, 3, cell(format_price(p.avg_cost, -1) + " " + p.currency, true));
        positions_->setItem(r, 4, cell(format_price(p.last, -1), true));
        positions_->setItem(r, 5, cell(money(p.market_value_major) + " " + fx::major_of(p.currency), true));
        positions_->setItem(r, 6, cell(money(p.market_value_base), true));
        // Gains green, losses red; no value (e.g. no price yet) in the normal text colour.
        auto gain = [](QTableWidgetItem* it, double v) {
            if (std::isfinite(v) && v != 0) it->setForeground(v < 0 ? QColor("#ef5350") : QColor("#26a69a"));
            return it;
        };
        positions_->setItem(r, 7, gain(cell(money(p.unrealised_base), true), p.unrealised_base));
        positions_->setItem(r, 8, gain(cell(std::isfinite(p.unrealised_pct) ? QString::number(p.unrealised_pct, 'f', 2) : QStringLiteral("—"), true),
                                       p.unrealised_pct));
        positions_->setItem(r, 9, cell(money(p.realised_base), true));
        positions_->setItem(r, 10, cell(money(p.day_change_base), true));
        positions_->setItem(r, 11, cell(std::isfinite(p.weight) ? QString::number(p.weight, 'f', 1) : QStringLiteral("—"), true));
        {
            // The state icon: closed markets first, then the position's price source.
            const auto in = ctx_.master->by_id(p.instrument);
            SymbolState st = in ? symbol_state(ctx_, *in) : SymbolState::Unknown;
            if (st != SymbolState::Closed) {
                if (p.status == "live" || p.status == "demo live") st = SymbolState::Live;
                else if (p.status.startsWith("delayed")) st = SymbolState::Delayed;
            }
            positions_->item(r, 0)->setIcon(symbol_state_icon(st));
            positions_->item(r, 0)->setToolTip(p.status + (st == SymbolState::Unknown ? QString() : " - " + symbol_state_tip(st)));
        }
    }
    positions_->resizeColumnsToContents();
    const QString f = filter_->text().trimmed();
    txns_->setRowCount(0);
    for (const auto& t : ctx_.portfolio->transactions()) {
        if (!f.isEmpty() && !t.symbol.contains(f, Qt::CaseInsensitive) && !t.type.contains(f, Qt::CaseInsensitive) &&
            !t.notes.contains(f, Qt::CaseInsensitive) && !t.description.contains(f, Qt::CaseInsensitive))
            continue;
        const int r = txns_->rowCount();
        txns_->insertRow(r);
        auto* d = cell(QDateTime::fromMSecsSinceEpoch(t.date).toString("yyyy-MM-dd HH:mm"));
        d->setData(Qt::UserRole, t.id);
        txns_->setItem(r, 0, d);
        txns_->setItem(r, 1, cell(t.type + (t.subtype.isEmpty() ? "" : "/" + t.subtype)));
        txns_->setItem(r, 2, cell(t.symbol));
        txns_->setItem(r, 3, cell(t.units ? QString::number(t.units, 'g', 10) : QString(), true));
        txns_->setItem(r, 4, cell(t.price ? format_price(t.price, -1) : QString(), true));
        txns_->setItem(r, 5, cell(t.total ? money(t.total) : QString(), true));
        txns_->setItem(r, 6, cell(t.fee ? money(t.fee) : QString(), true));
        txns_->setItem(r, 7, cell(t.amount ? money(t.amount) : QString(), true));
        txns_->setItem(r, 8, cell(t.currency));
        txns_->setItem(r, 9, cell(t.notes));
    }
    txns_->resizeColumnsToContents();
    for (const auto& w : val.warnings) qWarning() << "portfolio:" << w;
}

void PortfolioPanel::add_transaction(const store::TxnRow& initial) {
    TransactionDialog d(ctx_, initial, this);
    d.base_currency_fn = [this] { return ctx_.portfolio->portfolio().base_currency; };
    while (d.exec() == QDialog::Accepted) {
        const auto t = d.transaction();
        const QString err = t.id ? ctx_.portfolio->update(t) : ctx_.portfolio->add(t);
        if (err.isEmpty()) return;
        QMessageBox::warning(this, "Transaction", err);
    }
}

void PortfolioPanel::edit_selected() {
    const int r = txns_->currentRow();
    if (r < 0) return;
    const qint64 id = txns_->item(r, 0)->data(Qt::UserRole).toLongLong();
    for (const auto& t : ctx_.portfolio->transactions())
        if (t.id == id) {
            add_transaction(t);
            return;
        }
}

void PortfolioPanel::delete_selected() {
    const int r = txns_->currentRow();
    if (r < 0) return;
    const qint64 id = txns_->item(r, 0)->data(Qt::UserRole).toLongLong();
    if (QMessageBox::question(this, "Delete transaction", "Delete the selected transaction? Positions are recomputed.") != QMessageBox::Yes) return;
    ctx_.portfolio->remove(id);
}

void PortfolioPanel::settings_dialog() {
    PortfolioSettingsDialog d(ctx_.portfolio->portfolio(), this);
    if (d.exec() == QDialog::Accepted) ctx_.portfolio->save_settings(d.portfolio());
}

void PortfolioPanel::check_splits() {
    const auto sug = ctx_.portfolio->split_suggestions();
    for (const auto& s : sug) {
        const auto ans = QMessageBox::question(this, "Split detected",
                                               QString("%1 has a split (ratio %2) on %3 after your purchase. Create the system Split transaction?")
                                                   .arg(s.symbol).arg(s.split_ratio).arg(QDateTime::fromMSecsSinceEpoch(s.date).date().toString(Qt::ISODate)));
        if (ans == QMessageBox::Yes) ctx_.portfolio->add(s);
    }
}

void PortfolioPanel::export_csv() {
    const QString path = QFileDialog::getSaveFileName(this, "Export transactions", "transactions.csv", "CSV (*.csv)");
    if (path.isEmpty()) return;
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
    QTextStream ts(&f);
    ts << "date,type,subtype,symbol,description,ticker,isin,security_id,security_id_type,currency,exchange,units,price,total,fee,fee_currency,fx_rate,amount,split_ratio,notes,transaction_currency\n";
    auto q = [](const QString& s) { return "\"" + QString(s).replace("\"", "\"\"") + "\""; };
    for (const auto& t : ctx_.portfolio->transactions()) {
        ts << QDateTime::fromMSecsSinceEpoch(t.date, QTimeZone::UTC).toString(Qt::ISODate) << "," << t.type << "," << t.subtype << ","
           << q(t.symbol) << "," << q(t.description) << "," << q(t.ticker) << "," << t.isin << "," << q(t.security_id) << ","
           << t.security_id_type << "," << t.currency << "," << t.exchange << "," << t.units << "," << t.price << "," << t.total << ","
           << t.fee << "," << t.fee_currency << "," << (std::isfinite(t.fx_rate) ? QString::number(t.fx_rate, 'g', 12) : QString()) << ","
           << t.amount << "," << (std::isfinite(t.split_ratio) ? QString::number(t.split_ratio) : QString()) << "," << q(t.notes) << "," << t.txn_currency << "\n";
    }
}

void PortfolioPanel::import_csv() {
    const QString path = QFileDialog::getOpenFileName(this, "Import transactions", {}, "CSV (*.csv)");
    if (path.isEmpty()) return;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return;
    QTextStream ts(&f);
    const QStringList header = ts.readLine().split(',');
    auto parse = [](const QString& line) {
        QStringList out;
        QString cur;
        bool quoted = false;
        for (int i = 0; i < line.size(); ++i) {
            const QChar c = line[i];
            if (quoted) {
                if (c == '"' && i + 1 < line.size() && line[i + 1] == '"') {
                    cur += '"';
                    ++i;
                } else if (c == '"') quoted = false;
                else cur += c;
            } else if (c == '"') quoted = true;
            else if (c == ',') {
                out << cur;
                cur.clear();
            } else cur += c;
        }
        out << cur;
        return out;
    };
    int ok = 0, bad = 0;
    QStringList errors;
    while (!ts.atEnd()) {
        const QStringList v = parse(ts.readLine());
        auto get = [&](const QString& k) {
            const int i = header.indexOf(k);
            return i >= 0 && i < v.size() ? v[i] : QString();
        };
        store::TxnRow t;
        t.date = QDateTime::fromString(get("date"), Qt::ISODate).toMSecsSinceEpoch();
        t.type = get("type");
        t.subtype = get("subtype");
        t.symbol = get("symbol");
        t.description = get("description");
        t.ticker = get("ticker");
        t.isin = get("isin");
        t.security_id = get("security_id");
        t.security_id_type = get("security_id_type");
        t.currency = get("currency");
        t.exchange = get("exchange");
        t.units = get("units").toDouble();
        t.price = get("price").toDouble();
        t.total = get("total").toDouble();
        t.fee = get("fee").toDouble();
        t.fee_currency = get("fee_currency");
        bool fxok = false;
        const double fx = get("fx_rate").toDouble(&fxok);
        t.fx_rate = fxok ? fx : kNaN;
        t.amount = get("amount").toDouble();
        bool srok = false;
        const double sr = get("split_ratio").toDouble(&srok);
        t.split_ratio = srok ? sr : kNaN;
        t.notes = get("notes");
        t.txn_currency = get("transaction_currency");
        if (!t.symbol.isEmpty())
            if (auto in = ctx_.master->resolve(t.symbol)) t.instrument = in->id;
        const QString err = ctx_.portfolio->add(t);
        if (err.isEmpty()) ++ok;
        else {
            ++bad;
            errors << err;
        }
    }
    QMessageBox::information(this, "Import", QString("Imported %1 transaction(s); %2 rejected.%3").arg(ok).arg(bad)
                                                 .arg(errors.isEmpty() ? QString() : "\n" + errors.mid(0, 5).join("\n")));
}

// ================================================================ trigger events
// ================================================================ live symbols
LiveSymbolsPanel::LiveSymbolsPanel(AppContext& ctx, QWidget* parent) : QWidget(parent), ctx_(ctx) {
    auto* clock = new QTimer(this);  // status icons follow markets opening and closing
    clock->setInterval(30000);
    connect(clock, &QTimer::timeout, this, &LiveSymbolsPanel::refresh_feeds);
    clock->start();
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(2, 2, 2, 2);
    summary_ = new QLabel(this);
    summary_->setWordWrap(true);
    v->addWidget(summary_);
    tree_ = new QTreeWidget(this);
    tree_->setColumnCount(4);
    tree_->setHeaderLabels({"Symbol", "Live", "Feed", "Used by"});
    tree_->setRootIsDecorated(false);
    remember_columns(tree_->header(), ctx_.user, "live_symbols_columns");
    tree_->setToolTip("Every symbol something wants live. Switch one to Delayed to free its stream slot: it is then "
                      "updated everywhere from EODHD's Live (Delayed) quotes, polled once a minute.");
    v->addWidget(tree_);
    if (!ctx_.hub) return;
    muted_sub_ = ctx_.hub->subscribe(hub::LiveMutedTopic{}, this, [this](const QStringList& names) {
        muted_ = names;
        rebuild(rows_);
    });
    rows_sub_ = ctx_.hub->subscribe(hub::LiveSymbolsTopic{}, this, [this](const QVector<hub::LiveSymbol>& rows) { rebuild(rows); });
    rebuild({});
}

void LiveSymbolsPanel::set_muted(const QString& name, bool muted) {
    QStringList list = ctx_.hub ? ctx_.hub->last(hub::LiveMutedTopic{}).value_or(QStringList()) : muted_;
    if (muted == list.contains(name)) return;
    if (muted) list << name;
    else list.removeAll(name);
    list.sort();
    if (ctx_.hub) ctx_.hub->publish(hub::LiveMutedTopic{}, list);
}

QString LiveSymbolsPanel::feed_text(const hub::LiveSymbol& s) const {
    if (s.instrument == 0) return (s.muted || muted_.contains(s.name)) ? "Delayed (chosen)" : "Currency rate";
    const auto it = feeds_.find(s.instrument);
    if (it == feeds_.end()) return "Starting…";
    const QString& st = it->state;
    if (st == "live") return "Real-time stream";
    if (st == "delayed") return it->delay_minutes > 0 ? QString("Delayed quotes (%1 min), polled").arg(it->delay_minutes) : QString("Delayed quotes, polled");
    if (st == "demo") return "Demo feed";
    if (st == "connecting") return "Connecting…";
    if (st == "delayed" && (s.muted || muted_.contains(s.name))) return "Delayed (chosen), polled every minute";
    return st.isEmpty() ? QString("…") : st;
}

void LiveSymbolsPanel::rebuild(const QVector<hub::LiveSymbol>& rows) {
    rows_ = rows;
    // Feed state of each instrument row (watching it creates no demand).
    QSet<InstrumentId> ids;
    for (const auto& r : rows_)
        if (r.instrument) ids.insert(r.instrument);
    for (auto it = feed_subs_.begin(); it != feed_subs_.end();)
        if (!ids.contains(it->first)) {
            feeds_.remove(it->first);
            it = feed_subs_.erase(it);
        } else {
            ++it;
        }
    for (const InstrumentId id : ids)
        if (!feed_subs_.count(id))
            feed_subs_.emplace(id, ctx_.hub->subscribe(hub::FeedStatusTopic{id}, this, [this, id](const hub::FeedStatus& f) {
                feeds_[id] = f;
                refresh_feeds();
            }));
    tree_->clear();
    for (const auto& r : rows_) {
        const bool off = r.muted || muted_.contains(r.name);
        auto* it = new QTreeWidgetItem({r.name.startsWith("fx:") ? r.name.mid(3) + " (FX)" : r.name, QString(), feed_text(r),
                                        r.users.isEmpty() ? QString("(nothing now)") : r.users.join(", ")});
        it->setData(0, Qt::UserRole, r.name);
        it->setToolTip(3, r.users.join("\n"));
        tree_->addTopLevelItem(it);
        auto* b = tool(off ? "Delayed" : "Live", QString(), tree_, true);
        b->setChecked(!off);
        b->setToolTip(off ? r.name + " uses EODHD's Live (Delayed) quotes everywhere. Click for the real-time stream again."
                          : "Switch " + r.name + " to Delayed everywhere: frees its stream slot and polls delayed quotes instead");
        const QString name = r.name;
        connect(b, &QToolButton::toggled, this, [this, name](bool on) { set_muted(name, !on); });
        tree_->setItemWidget(it, 1, b);
    }
    for (int c = 0; c < 3; ++c) tree_->resizeColumnToContents(c);
    refresh_feeds();
}

void LiveSymbolsPanel::refresh_feeds() {
    int streamed = 0, polled = 0, chosen = 0;
    for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
        auto* it = tree_->topLevelItem(i);
        const QString name = it->data(0, Qt::UserRole).toString();
        for (const auto& r : rows_)
            if (r.name == name) {
                const QString f = feed_text(r);
                it->setText(2, f);
                SymbolState st = SymbolState::Unknown;
                if (r.instrument)
                    if (const auto in = ctx_.master ? ctx_.master->by_id(r.instrument) : std::nullopt) st = symbol_state(ctx_, *in);
                if (st != SymbolState::Closed) {
                    if (f == "Real-time stream") st = SymbolState::Live;
                    else if (f.startsWith("Delayed")) st = SymbolState::Delayed;
                }
                it->setIcon(0, symbol_state_icon(st));
                it->setToolTip(0, symbol_state_tip(st));
                if (f == "Real-time stream") ++streamed;
                else if (f.startsWith("Delayed (chosen)")) ++chosen;
                else if (f.startsWith("Delayed")) ++polled;
                break;
            }
    }
    const int slots = ctx_.user ? ctx_.user->setting("ws_slots", 50).toInt() : 50;
    summary_->setText(rows_.isEmpty() ? QString("Nothing is live. Charts, the watchlist and the portfolio ask for live prices; they are listed here.")
                                      : QString("Streaming %1 of %2 slots · %3 delayed (no slot free) · %4 delayed by choice")
                                            .arg(streamed).arg(slots).arg(polled).arg(chosen));
}

TriggerEventsPanel::TriggerEventsPanel(AppContext* ctx, QWidget* parent) : QWidget(parent), ctx_(ctx) {
    auto* clock = new QTimer(this);  // status icons follow markets opening and closing
    clock->setInterval(30000);
    connect(clock, &QTimer::timeout, this, &TriggerEventsPanel::refresh_states);
    clock->start();
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(2, 2, 2, 2);
    tree_ = new QTreeWidget(this);
    tree_->setColumnCount(5);
    tree_->setHeaderLabels({"Time", "Symbol", "Window", "Layer", "Message"});
    tree_->setRootIsDecorated(false);
    remember_columns(tree_->header(), ctx ? ctx->user : nullptr, "trigger_event_columns");
    v->addWidget(tree_);
    connect(tree_, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* it) {
        Q_EMIT activate(it->data(0, Qt::UserRole).toString(), it->data(1, Qt::UserRole).toLongLong());
    });
}

void TriggerEventsPanel::refresh_states() {
    if (!ctx_ || !ctx_->master) return;
    for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
        auto* it = tree_->topLevelItem(i);
        const qint64 id = it->data(1, Qt::UserRole + 1).toLongLong();
        if (id <= 0) continue;
        if (const auto in = ctx_->master->by_id(id)) {
            const SymbolState st = symbol_state(*ctx_, *in);
            it->setIcon(1, symbol_state_icon(st));
            it->setToolTip(1, symbol_state_tip(st));
        }
    }
}

void TriggerEventsPanel::add(const TriggerEvent& e) {
    auto* it = new QTreeWidgetItem({QDateTime::fromMSecsSinceEpoch(e.time).toString("yyyy-MM-dd HH:mm"), e.symbol, e.window_title, e.layer, e.message});
    if (ctx_ && ctx_->master)
        if (const auto in = ctx_->master->resolve(e.symbol)) {
            it->setData(1, Qt::UserRole + 1, QVariant::fromValue<qint64>(in->id));
            const SymbolState st = symbol_state(*ctx_, *in);
            it->setIcon(1, symbol_state_icon(st));
            it->setToolTip(1, symbol_state_tip(st));
        }
    it->setData(0, Qt::UserRole, e.window_id);
    it->setData(1, Qt::UserRole, e.time);
    tree_->insertTopLevelItem(0, it);
    while (tree_->topLevelItemCount() > 500) delete tree_->takeTopLevelItem(tree_->topLevelItemCount() - 1);
}

}  // namespace swa::ui
