// SPDX-License-Identifier: Apache-2.0
#include "ui/dialogs.hpp"

#include "sources/sources.hpp"

#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDateTimeEdit>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QToolButton>

#include <algorithm>
#include <QVBoxLayout>

#include <cmath>

#include "base/base.hpp"
#include "fx/fx.hpp"
#include "history/history.hpp"
#include "indicators/indicators.hpp"
#include "market/market.hpp"
#include "scripting/scripting.hpp"

namespace swa::ui {

QStringList currency_list() {
    return {"GBP", "USD", "EUR", "JPY", "CHF", "CAD", "AUD", "NZD", "SEK", "NOK", "DKK", "HKD", "SGD", "ZAR", "ILS", "CNY", "INR"};
}

QPushButton* colour_button(const QColor& c, QWidget* parent) {
    auto* b = new QPushButton(parent);
    b->setObjectName("colourSwatch");
    b->setFixedWidth(60);
    b->setProperty("colour", c);
    auto paint = [b] {
        const QColor col = b->property("colour").value<QColor>();
        // Scoped to this button: an unscoped rule would cascade to anything parented to it.
        b->setStyleSheet(QString("QPushButton#colourSwatch { background-color: %1; border: 1px solid #888; }").arg(col.name(QColor::HexArgb)));
        b->setText(QString::number(int(std::round(col.alphaF() * 100))) + "%");
    };
    paint();
    // toggled() is the "colour changed" signal, also emitted after setting the property in code.
    QObject::connect(b, &QPushButton::toggled, b, paint);
    QObject::connect(b, &QPushButton::clicked, b, [b, paint] {
        // The picker belongs to the window, not the swatch, so it always takes the application's
        // style and palette rather than the swatch's colour.
        const QColor c2 = QColorDialog::getColor(b->property("colour").value<QColor>(), b->window(), "Colour",
                                                 QColorDialog::ShowAlphaChannel);
        if (c2.isValid()) {
            b->setProperty("colour", c2);
            paint();
            Q_EMIT b->toggled(true);
        }
    });
    return b;
}

QColor button_colour(QPushButton* b) { return b->property("colour").value<QColor>(); }

// ================================================================ symbol search
SymbolSearchDialog::SymbolSearchDialog(AppContext& ctx, QWidget* parent, const QString& initial) : QDialog(parent), ctx_(ctx) {
    setWindowTitle("Symbol search");
    resize(760, 460);
    auto* v = new QVBoxLayout(this);
    auto* row = new QHBoxLayout();
    query_ = new QLineEdit(initial, this);
    query_->setPlaceholderText("Symbol, description or ISIN. Wildcards: * and ?  (e.g. VWRL.L, Vanguard FTSE All-World*)");
    type_ = new QComboBox(this);
    type_->addItems({"Any type", "Common Stock", "ETF", "Fund", "Currency", "Crypto", "Index"});
    exchange_ = new QLineEdit(this);
    exchange_->setPlaceholderText("Exchange (any)");
    exchange_->setMaximumWidth(120);
    row->addWidget(query_, 1);
    row->addWidget(type_);
    row->addWidget(exchange_);
    v->addLayout(row);
    table_ = new QTableWidget(0, 6, this);
    table_->setHorizontalHeaderLabels({"Symbol", "Description", "Exchange", "Type", "Currency", "ISIN"});
    table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->verticalHeader()->hide();
    v->addWidget(table_, 1);
    preview_ = new QLabel(this);
    status_ = new QLabel(this);
    status_->setStyleSheet("color: gray");
    v->addWidget(preview_);
    v->addWidget(status_);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    v->addWidget(bb);
    connect(bb, &QDialogButtonBox::accepted, this, [this] {
        const int r = table_->currentRow();
        if (r >= 0 && r < results_.size()) {
            selected_ = results_[r];
            accept();
        }
    });
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(table_, &QTableWidget::cellDoubleClicked, this, [this](int r, int) {
        if (r >= 0 && r < results_.size()) {
            selected_ = results_[r];
            accept();
        }
    });
    connect(table_, &QTableWidget::currentCellChanged, this, [this] { update_preview(); });
    debounce_.setSingleShot(true);
    debounce_.setInterval(400);
    connect(&debounce_, &QTimer::timeout, this, &SymbolSearchDialog::run_search);
    connect(query_, &QLineEdit::textChanged, this, [this] { debounce_.start(); });
    connect(type_, &QComboBox::currentIndexChanged, this, [this] { debounce_.start(); });
    connect(exchange_, &QLineEdit::textChanged, this, [this] { debounce_.start(); });
    if (!initial.isEmpty()) debounce_.start(10);
    else {
        query_->setText("*");
        run_search();
    }
}

void SymbolSearchDialog::run_search() {
    const QString q = query_->text().trimmed();
    if (q.isEmpty()) return;
    const int gen = ++generation_;
    status_->setText("Searching…");
    const QString type = type_->currentIndex() == 0 ? QString() : type_->currentText();
    ctx_.master->search(q, 50, exchange_->text().trimmed(), type, [this, gen](QVector<Instrument> r, bool final) {
        if (gen != generation_) return;
        show_results(r, final);
    });
}

void SymbolSearchDialog::show_results(const QVector<Instrument>& r, bool final) {
    results_ = r;
    table_->setRowCount(r.size());
    for (int i = 0; i < r.size(); ++i) {
        const auto& in = r[i];
        const QStringList cells = {in.symbol(), in.name + (in.synthetic ? "" : ""), in.exchange, in.type, in.currency, in.isin};
        for (int c = 0; c < cells.size(); ++c) table_->setItem(i, c, new QTableWidgetItem(cells[c]));
    }
    if (!r.isEmpty()) table_->selectRow(0);
    status_->setText(final ? QString("%1 result(s)").arg(r.size()) : QString("%1 local result(s); searching the provider…").arg(r.size()));
}

void SymbolSearchDialog::update_preview() {
    const int row = table_->currentRow();
    if (row < 0 || row >= results_.size()) {
        preview_->clear();
        return;
    }
    const auto& in = results_[row];
    QString text = in.symbol() + " — " + in.name;
    if (auto b = ctx_.market->last_bar(in.id, SourceInterval::D1))
        text += QString("   last close %1 %2 (%3)").arg(format_price(b->c, -1), in.currency,
                                                        QDateTime::fromMSecsSinceEpoch(b->t).date().toString(Qt::ISODate));
    else text += "   (no stored price yet)";
    if (in.synthetic) text += "   [synthetic demo instrument]";
    preview_->setText(text);
}

// ================================================================ indicator catalogue
IndicatorCatalogDialog::IndicatorCatalogDialog(AppContext& ctx, QWidget* parent) : QDialog(parent), ctx_(ctx) {
    setWindowTitle("Add indicator");
    resize(640, 420);
    auto* v = new QVBoxLayout(this);
    filter_ = new QLineEdit(this);
    filter_->setPlaceholderText("Search indicators");
    v->addWidget(filter_);
    table_ = new QTableWidget(0, 4, this);
    table_->setHorizontalHeaderLabels({"Indicator", "Category", "Source", "Status"});
    table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->verticalHeader()->hide();
    v->addWidget(table_, 1);
    auto* row = new QHBoxLayout();
    auto* create = new QPushButton("New indicator…", this);
    auto* edit = new QPushButton("Edit script", this);
    row->addWidget(create);
    row->addWidget(edit);
    row->addStretch();
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    bb->button(QDialogButtonBox::Ok)->setText("Add");
    row->addWidget(bb);
    v->addLayout(row);
    connect(filter_, &QLineEdit::textChanged, this, &IndicatorCatalogDialog::refresh);
    auto pick = [this] {
        const int r = table_->currentRow();
        if (r < 0 || !(table_->item(r, 0)->flags() & Qt::ItemIsEnabled)) return;  // locked out by the plan
        selected_ = table_->item(r, 0)->data(Qt::UserRole).toString();
        accept();
    };
    connect(bb, &QDialogButtonBox::accepted, this, pick);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(table_, &QTableWidget::cellDoubleClicked, this, pick);
    connect(edit, &QPushButton::clicked, this, [this] {
        const int r = table_->currentRow();
        if (r >= 0 && ctx_.open_script) ctx_.open_script(table_->item(r, 0)->data(Qt::UserRole).toString());
    });
    connect(create, &QPushButton::clicked, this, [this] {
        NewIndicatorDialog d(this);
        if (d.exec() != QDialog::Accepted) return;
        QString err;
        auto s = ctx_.scripts->create(d.name(), d.template_name(), &err);
        if (!s) {
            QMessageBox::warning(this, "New indicator", err);
            return;
        }
        if (ctx_.rebuild_script) ctx_.rebuild_script(s->id);
        if (ctx_.open_script) ctx_.open_script(s->id);
        refresh();
    });
    connect(ctx_.scripts, &scripting::ScriptRegistry::changed, this, &IndicatorCatalogDialog::refresh);
    refresh();
}

void IndicatorCatalogDialog::refresh() {
    const QString f = filter_->text().trimmed();
    table_->setRowCount(0);
    for (const auto& s : ctx_.scripts->scripts()) {
        if (!f.isEmpty() && !s.name.contains(f, Qt::CaseInsensitive) && !s.id.contains(f, Qt::CaseInsensitive)) continue;
        const int r = table_->rowCount();
        table_->insertRow(r);
        auto* name = new QTableWidgetItem(s.name);
        name->setData(Qt::UserRole, s.id);
        table_->setItem(r, 0, name);
        auto desc = ctx_.indicators->script_descriptor(s.id);
        table_->setItem(r, 1, new QTableWidgetItem(desc ? QString::fromStdString(desc->hints.category) : QString("-")));
        table_->setItem(r, 2, new QTableWidgetItem(s.builtin ? "built-in script" : "my script"));
        QString st = ctx_.builds->busy(s.id) ? "building…" : desc ? "ready" : "not built";
        // Indicators that only work on intraday bars are locked out on a plan without them.
        const auto plan = ctx_.hub ? ctx_.hub->last(hub::PlanTopic{}) : std::nullopt;
        if (desc && desc->hints.requires_intraday && plan && plan->lacks(&hub::PlanFeatures::intraday)) {
            st = "needs intraday prices (not in your plan)";
            for (int c = 0; c < 3; ++c)
                if (auto* it = table_->item(r, c)) it->setFlags(it->flags() & ~Qt::ItemIsEnabled & ~Qt::ItemIsSelectable);
        }
        table_->setItem(r, 3, new QTableWidgetItem(st));
        if (st.startsWith("needs intraday")) table_->item(r, 3)->setFlags(Qt::NoItemFlags);
    }
    for (int r = 0; r < table_->rowCount(); ++r)
        if (table_->item(r, 0)->flags() & Qt::ItemIsSelectable) {
            table_->selectRow(r);
            break;
        }
}

NewIndicatorDialog::NewIndicatorDialog(QWidget* parent) : QDialog(parent) {
    setWindowTitle("New indicator");
    auto* f = new QFormLayout(this);
    name_ = new QLineEdit("My indicator", this);
    tpl_ = new QComboBox(this);
    tpl_->addItem("Overlay line", "overlay");
    tpl_->addItem("Oscillator in own pane", "oscillator");
    tpl_->addItem("Blank", "blank");
    f->addRow("Name", name_);
    f->addRow("Template", tpl_);
    f->addRow(new QLabel("Tip: \"Copy of built-in\" is available through Edit script → Duplicate on any built-in.", this));
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    f->addRow(bb);
    connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
}
QString NewIndicatorDialog::name() const { return name_->text().trimmed().isEmpty() ? QString("My indicator") : name_->text().trimmed(); }
QString NewIndicatorDialog::template_name() const { return tpl_->currentData().toString(); }

// ================================================================ layer settings
LayerSettingsDialog::LayerSettingsDialog(const chart::LayerState& layer, const trading::chart::StudyDescriptor* desc,
                                         const QJsonObject& saved_default, QWidget* parent)
    : QDialog(parent), layer_(layer), desc_(desc), saved_default_(saved_default) {
    setWindowTitle("Settings: " + layer.name);
    resize(460, 520);
    style_ = layer.style;
    auto* v = new QVBoxLayout(this);
    auto* tabs = new QTabWidget(this);
    auto* inputs = new QWidget();
    auto* inputs_form = new QFormLayout(inputs);
    build_inputs(inputs_form);
    auto* scroll = new QScrollArea();
    scroll->setWidget(inputs);
    scroll->setWidgetResizable(true);
    tabs->addTab(scroll, "Inputs");
    auto* style = new QWidget();
    auto* style_form = new QFormLayout(style);
    build_style(style_form);
    tabs->addTab(style, "Style");
    auto* vis = new QWidget();
    auto* vis_form = new QFormLayout(vis);
    auto* visible = new QCheckBox("Visible", vis);
    visible->setChecked(layer_.visible);
    // Opacity, z-order and lock belong to the layer holding this indicator (layer manager).
    auto* name = new QLineEdit(layer_.name, vis);
    vis_form->addRow("Name", name);
    vis_form->addRow(visible);
    tabs->addTab(vis, "Visibility");
    v->addWidget(tabs);
    error_ = new QLabel(this);
    error_->setStyleSheet("color: #ef5350");
    error_->setWordWrap(true);
    v->addWidget(error_);
    auto* row = new QHBoxLayout();
    // Defaults menu (like commercial apps'): reset, or save these settings for new instances.
    auto* defaults = new QPushButton("Defaults", this);
    auto* dm = new QMenu(defaults);
    dm->addAction("Reset settings", this, [this] {
        load_values({}, {});
        debounce_.start();
    })->setToolTip("The script's own defaults");
    auto* apply_saved = dm->addAction("Apply saved default", this, [this] {
        load_values(saved_default_["inputs"].toObject(), saved_default_["style"].toObject());
        debounce_.start();
    });
    dm->addSeparator();
    dm->addAction("Save as default", this, [this] {
        collect();
        saved_default_ = QJsonObject{{"inputs", layer_.inputs}, {"style", layer_.style}};
        Q_EMIT save_default(saved_default_);
    })->setToolTip("New instances of this indicator start with these settings");
    auto* forget = dm->addAction("Remove saved default", this, [this] {
        saved_default_ = {};
        Q_EMIT save_default({});
    });
    connect(dm, &QMenu::aboutToShow, this, [this, apply_saved, forget] {
        apply_saved->setEnabled(!saved_default_.isEmpty());
        forget->setEnabled(!saved_default_.isEmpty());
    });
    defaults->setMenu(dm);
    row->addWidget(defaults);
    row->addStretch();
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    row->addWidget(bb);
    v->addLayout(row);
    debounce_.setSingleShot(true);
    debounce_.setInterval(300);
    auto apply_now = [this, visible, name] {
        layer_.visible = visible->isChecked();
        layer_.name = name->text();
        collect();
    };
    connect(&debounce_, &QTimer::timeout, this, apply_now);
    connect(visible, &QCheckBox::toggled, this, [this] { debounce_.start(); });
    connect(name, &QLineEdit::textChanged, this, [this] { debounce_.start(); });
    connect(bb, &QDialogButtonBox::accepted, this, [this, apply_now] {
        if (debounce_.isActive()) {  // apply what is still waiting for the preview
            debounce_.stop();
            apply_now();
        }
        if (!error_->text().isEmpty()) return;  // invalid values stay open for correction
        accept();
    });
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

void LayerSettingsDialog::load_values(const QJsonObject& inputs, const QJsonObject& style) {
    if (desc_) {
        for (const auto& in : desc_->inputs) {
            const QString key = QString::fromStdString(in.key);
            QWidget* w = input_widgets_.value(key);
            const QJsonValue cur = inputs.value(key);
            const auto& d = in.default_value;
            if (auto* sb = qobject_cast<QSpinBox*>(w)) sb->setValue(cur.isDouble() ? cur.toInt() : int(d.get<std::int64_t>()));
            else if (auto* ds = qobject_cast<QDoubleSpinBox*>(w)) ds->setValue(cur.isDouble() ? cur.toDouble() : d.get<double>());
            else if (auto* cb = qobject_cast<QCheckBox*>(w)) cb->setChecked(cur.isBool() ? cur.toBool() : d.get<bool>());
            else if (auto* co = qobject_cast<QComboBox*>(w))
                co->setCurrentIndex(std::max(0, co->findData(cur.isString() ? cur.toString() : QString::fromStdString(d.get<std::string>()))));
            else if (auto* dt = qobject_cast<QDateTimeEdit*>(w))
                dt->setDateTime(QDateTime::fromMSecsSinceEpoch(cur.isDouble() ? qint64(cur.toDouble()) : d.get<std::int64_t>()));
            else if (auto* le = qobject_cast<QLineEdit*>(w))
                le->setText(cur.isString() ? cur.toString() : QString::fromStdString(d.is_string() ? d.get<std::string>() : d.dump()));
            else if (auto* pb = qobject_cast<QPushButton*>(w)) {
                const QString hex = cur.isString() ? cur.toString() : QString::fromStdString(d.get<std::string>());
                QColor c(hex.left(7));
                if (hex.size() == 9) c.setAlpha(hex.mid(7, 2).toInt(nullptr, 16));
                pb->setProperty("colour", c);
                Q_EMIT pb->toggled(true);
            }
        }
        const QJsonObject plots = style["plots"].toObject();
        for (const auto& pd : desc_->plots) {
            const QString id = QString::number(pd.id.value());
            if (!style_rows_.contains(id)) continue;
            const auto& r = style_rows_[id];
            const QJsonObject o = plots[id].toObject();
            QColor c(o["color"].toString());
            if (!c.isValid()) c = QColor(pd.color.r, pd.color.g, pd.color.b, pd.color.a);
            r.visible->setChecked(o["visible"].toBool(pd.visible));
            r.width->setValue(o["width"].toDouble(pd.line_width));
            r.colour->setProperty("colour", c);
            Q_EMIT r.colour->toggled(true);
        }
    }
    style_ = style;
}

void LayerSettingsDialog::build_inputs(QFormLayout* form) {
    if (!desc_ || desc_->inputs.empty()) {
        form->addRow(new QLabel(desc_ ? "This indicator has no inputs." : "The indicator is not loaded yet.", this));
        return;
    }
    QString group;
    for (const auto& in : desc_->inputs) {
        const QString key = QString::fromStdString(in.key);
        const QString label = QString::fromStdString(in.label);
        const QString type = QString::fromStdString(in.type);
        const QString g = QString::fromStdString(in.group);
        if (g != group) {
            group = g;
            auto* h = new QLabel("<b>" + g.toHtmlEscaped() + "</b>", this);
            form->addRow(h);
        }
        const QJsonValue cur = layer_.inputs.contains(key) ? layer_.inputs[key] : QJsonValue();
        QWidget* w = nullptr;
        if (type == "bool") {
            auto* cb = new QCheckBox(this);
            cb->setChecked(cur.isBool() ? cur.toBool() : in.default_value.get<bool>());
            connect(cb, &QCheckBox::toggled, this, [this] { debounce_.start(); });
            w = cb;
        } else if (type == "int") {
            auto* sb = new QSpinBox(this);
            sb->setRange(in.min.has_value() ? int(in.min.value()) : -1000000, in.max.has_value() ? int(in.max.value()) : 1000000);
            sb->setSingleStep(in.step.has_value() ? std::max(1, int(in.step.value())) : 1);
            sb->setValue(cur.isDouble() ? cur.toInt() : int(in.default_value.get<std::int64_t>()));
            connect(sb, &QSpinBox::valueChanged, this, [this] { debounce_.start(); });
            w = sb;
        } else if (type == "float") {
            auto* ds = new QDoubleSpinBox(this);
            ds->setDecimals(4);
            ds->setRange(in.min.has_value() ? in.min.value() : -1e12, in.max.has_value() ? in.max.value() : 1e12);
            ds->setSingleStep(in.step.has_value() ? in.step.value() : 0.1);
            ds->setValue(cur.isDouble() ? cur.toDouble() : in.default_value.get<double>());
            connect(ds, &QDoubleSpinBox::valueChanged, this, [this] { debounce_.start(); });
            w = ds;
        } else if (type == "enum" || type == "source") {
            auto* co = new QComboBox(this);
            for (const auto& [k, l] : in.options) co->addItem(QString::fromStdString(l), QString::fromStdString(k));
            const QString val = cur.isString() ? cur.toString() : QString::fromStdString(in.default_value.get<std::string>());
            co->setCurrentIndex(std::max(0, co->findData(val)));
            connect(co, &QComboBox::currentIndexChanged, this, [this] { debounce_.start(); });
            w = co;
        } else if (type == "color") {
            const QString hex = cur.isString() ? cur.toString() : QString::fromStdString(in.default_value.get<std::string>());
            QColor c(hex.left(7));
            if (hex.size() == 9) c.setAlpha(hex.mid(7, 2).toInt(nullptr, 16));
            auto* pb = colour_button(c, this);
            connect(pb, &QPushButton::toggled, this, [this] { debounce_.start(); });
            w = pb;
        } else if (type == "datetime") {
            auto* dt = new QDateTimeEdit(this);
            dt->setCalendarPopup(true);
            dt->setDisplayFormat("yyyy-MM-dd HH:mm");
            const qint64 ms = cur.isDouble() ? qint64(cur.toDouble()) : in.default_value.get<std::int64_t>();
            dt->setDateTime(QDateTime::fromMSecsSinceEpoch(ms));
            connect(dt, &QDateTimeEdit::dateTimeChanged, this, [this] { debounce_.start(); });
            w = dt;
        } else {
            auto* le = new QLineEdit(this);
            le->setText(cur.isString() ? cur.toString()
                                       : QString::fromStdString(in.default_value.is_string() ? in.default_value.get<std::string>()
                                                                                             : in.default_value.dump()));
            connect(le, &QLineEdit::textChanged, this, [this] { debounce_.start(); });
            w = le;
        }
        if (!in.tooltip.empty()) w->setToolTip(QString::fromStdString(in.tooltip));
        input_widgets_[key] = w;
        input_types_[key] = type;
        form->addRow(label, w);
    }
}

void LayerSettingsDialog::build_style(QFormLayout* form) {
    if (!desc_) return;
    QJsonObject plots = style_["plots"].toObject();
    for (const auto& pd : desc_->plots) {
        const QString id = QString::number(pd.id.value());
        const QJsonObject o = plots[id].toObject();
        auto* row = new QWidget(this);
        auto* h = new QHBoxLayout(row);
        h->setContentsMargins(0, 0, 0, 0);
        auto* vis = new QCheckBox(row);
        vis->setChecked(o["visible"].toBool(pd.visible));
        QColor c(o["color"].toString());
        if (!c.isValid()) c = QColor(pd.color.r, pd.color.g, pd.color.b, pd.color.a);
        auto* col = colour_button(c, row);
        auto* width = new QDoubleSpinBox(row);
        width->setRange(0.5, 8);
        width->setSingleStep(0.5);
        width->setValue(o["width"].toDouble(pd.line_width));
        h->addWidget(vis);
        h->addWidget(col);
        h->addWidget(width);
        h->addStretch();
        form->addRow(QString::fromStdString(pd.title) + (pd.is_level ? " (level)" : ""), row);
        style_rows_[id] = StyleRow{vis, col, width};
        auto update = [this, id, vis, col, width] {
            QJsonObject ps = style_["plots"].toObject();
            ps[id] = QJsonObject{{"visible", vis->isChecked()}, {"color", button_colour(col).name(QColor::HexArgb)}, {"width", width->value()}};
            style_["plots"] = ps;
            debounce_.start();
        };
        connect(vis, &QCheckBox::toggled, this, update);
        connect(col, &QPushButton::toggled, this, update);
        connect(width, &QDoubleSpinBox::valueChanged, this, update);
    }
}

void LayerSettingsDialog::collect() {
    QJsonObject in;
    QString errors;
    for (auto it = input_widgets_.begin(); it != input_widgets_.end(); ++it) {
        const QString type = input_types_.value(it.key());
        QWidget* w = it.value();
        if (auto* sb = qobject_cast<QSpinBox*>(w)) in[it.key()] = sb->value();
        else if (auto* ds = qobject_cast<QDoubleSpinBox*>(w)) in[it.key()] = ds->value();
        else if (auto* cb = qobject_cast<QCheckBox*>(w)) in[it.key()] = cb->isChecked();
        else if (auto* co = qobject_cast<QComboBox*>(w)) in[it.key()] = co->currentData().toString();
        else if (auto* dt = qobject_cast<QDateTimeEdit*>(w)) in[it.key()] = double(dt->dateTime().toMSecsSinceEpoch());
        else if (auto* pb = qobject_cast<QPushButton*>(w)) {
            const QColor c = button_colour(pb);
            in[it.key()] = QString("#%1%2%3%4").arg(c.red(), 2, 16, QChar('0')).arg(c.green(), 2, 16, QChar('0'))
                               .arg(c.blue(), 2, 16, QChar('0')).arg(c.alpha(), 2, 16, QChar('0')).toUpper();
        } else if (auto* le = qobject_cast<QLineEdit*>(w)) {
            if (type == "session") {
                const auto doc = QJsonDocument::fromJson(le->text().toUtf8());
                if (!doc.isObject()) {
                    errors += "Session input '" + it.key() + "' must be JSON; ";
                    continue;
                }
                in[it.key()] = doc.object();
            } else {
                in[it.key()] = le->text();
            }
        }
    }
    error_->setText(errors);
    if (!errors.isEmpty()) return;  // invalid values are shown and never applied
    layer_.inputs = in;
    layer_.style = style_;
    Q_EMIT applied(layer_);
}

// ================================================================ chart config
ChartConfigDialog::ChartConfigDialog(const chart::ChartConfig& c, SessionMode session, AdjustMode adjust, bool intraday, QWidget* parent)
    : QDialog(parent), base_(c) {
    setWindowTitle("Chart settings");
    auto* f = new QFormLayout(this);
    type_ = new QComboBox(this);
    for (auto t : chart::all_chart_types()) type_->addItem(chart::chart_type_name(t), chart::chart_type_key(t));
    type_->setCurrentIndex(type_->findData(chart::chart_type_key(c.type)));
    f->addRow("Type", type_);
    renko_box_ = new QDoubleSpinBox(this);
    renko_box_->setRange(0, 1e9);
    renko_box_->setDecimals(4);
    renko_box_->setSpecialValueText("ATR-based");
    renko_box_->setValue(c.renko_box);
    renko_atr_ = new QSpinBox(this);
    renko_atr_->setRange(1, 500);
    renko_atr_->setValue(c.renko_atr);
    renko_hl_ = new QCheckBox("Use high/low", this);
    renko_hl_->setChecked(c.renko_high_low);
    f->addRow("Renko box size", renko_box_);
    f->addRow("Renko ATR length", renko_atr_);
    f->addRow("", renko_hl_);
    kagi_pct_ = new QDoubleSpinBox(this);
    kagi_pct_->setRange(0.1, 50);
    kagi_pct_->setSuffix(" %");
    kagi_pct_->setValue(c.kagi_pct);
    kagi_amount_ = new QDoubleSpinBox(this);
    kagi_amount_->setRange(0, 1e9);
    kagi_amount_->setDecimals(4);
    kagi_amount_->setSpecialValueText("use %");
    kagi_amount_->setValue(c.kagi_amount);
    f->addRow("Kagi reversal", kagi_pct_);
    f->addRow("Kagi fixed reversal", kagi_amount_);
    ind_on_chart_ = new QCheckBox("Indicators use Heikin Ashi values (\"use chart data\")", this);
    ind_on_chart_->setChecked(c.indicators_on_chart_data);
    f->addRow("", ind_on_chart_);
    source_ = new QComboBox(this);
    source_->addItems({"close", "open", "high", "low", "hl2", "hlc3", "ohlc4"});
    source_->setCurrentText(c.line_source);
    f->addRow("Line source", source_);
    for (const auto& [key, label, col] : std::vector<std::tuple<QString, QString, QColor>>{
             {"up", "Up colour", c.up}, {"down", "Down colour", c.down}, {"wick_up", "Wick up", c.wick_up},
             {"wick_down", "Wick down", c.wick_down}, {"border_up", "Border up", c.border_up},
             {"border_down", "Border down", c.border_down}, {"line", "Line colour", c.line}}) {
        auto* b = colour_button(col, this);
        colours_[key] = b;
        f->addRow(label, b);
    }
    session_ = new QComboBox(this);
    session_->addItems({"Regular", "Extended"});
    session_->setCurrentIndex(session == SessionMode::Extended ? 1 : 0);
    session_->setEnabled(intraday);
    f->addRow("Session", session_);
    adjust_ = new QComboBox(this);
    adjust_->addItems({"Raw", "Split-adjusted", "Split + dividend"});
    adjust_->setCurrentIndex(int(adjust));
    f->addRow("Adjustment", adjust_);
    last_line_ = new QCheckBox("Last-price line", this);
    last_line_->setChecked(c.last_price_line);
    prev_close_ = new QCheckBox("Previous-close line", this);
    prev_close_->setChecked(c.prev_close_line);
    f->addRow(last_line_);
    f->addRow(prev_close_);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    f->addRow(bb);
    connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

chart::ChartConfig ChartConfigDialog::config() const {
    chart::ChartConfig c = base_;
    c.type = chart::chart_type_from(type_->currentData().toString()).value_or(chart::ChartType::Candles);
    c.renko_box = renko_box_->value();
    c.renko_atr = renko_atr_->value();
    c.renko_high_low = renko_hl_->isChecked();
    c.kagi_pct = kagi_pct_->value();
    c.kagi_amount = kagi_amount_->value();
    c.indicators_on_chart_data = ind_on_chart_->isChecked();
    c.line_source = source_->currentText();
    c.up = button_colour(colours_["up"]);
    c.down = button_colour(colours_["down"]);
    c.wick_up = button_colour(colours_["wick_up"]);
    c.wick_down = button_colour(colours_["wick_down"]);
    c.border_up = button_colour(colours_["border_up"]);
    c.border_down = button_colour(colours_["border_down"]);
    c.line = button_colour(colours_["line"]);
    c.last_price_line = last_line_->isChecked();
    c.prev_close_line = prev_close_->isChecked();
    return c;
}
SessionMode ChartConfigDialog::session() const { return session_->currentIndex() == 1 ? SessionMode::Extended : SessionMode::Regular; }
AdjustMode ChartConfigDialog::adjust() const { return AdjustMode(adjust_->currentIndex()); }

// ================================================================ trigger rule
// ================================================================ fill
FillDialog::FillDialog(const QVector<FillLineChoice>& lines, const QJsonObject& fill, const QString& name, QWidget* parent)
    : QDialog(parent), lines_(lines) {
    setWindowTitle("Fill");
    auto* f = new QFormLayout(this);
    name_ = new QLineEdit(name.isEmpty() ? QString("Fill") : name, this);
    f->addRow("Name", name_);
    centre_ = new QComboBox(this);
    outlier_ = new QComboBox(this);
    for (int i = 0; i < lines_.size(); ++i) {
        centre_->addItem(lines_[i].label, i);
        outlier_->addItem(lines_[i].label, i);
    }
    auto pick = [this](QComboBox* box, const QJsonObject& ref, int fallback) {
        int at = fallback;
        for (int i = 0; i < lines_.size(); ++i)
            if (lines_[i].item == ref["item"].toString() && lines_[i].plot == quint64(ref["plot"].toDouble())) at = i;
        box->setCurrentIndex(std::clamp(at, 0, std::max(0, int(lines_.size()) - 1)));
    };
    pick(centre_, fill["centre"].toObject(), 0);
    // A sensible first outlier: another line in the centre's pane.
    int other = lines_.size() > 1 ? 1 : 0;
    for (int i = 0; i < lines_.size(); ++i)
        if (i != centre_->currentIndex() && !lines_.isEmpty() && lines_[i].pane == lines_[centre_->currentIndex()].pane) {
            other = i;
            break;
        }
    pick(outlier_, fill["outlier"].toObject(), other);
    f->addRow("Centre line", centre_);
    f->addRow("Outlier line", outlier_);
    auto colour = [](const QJsonValue& v, QColor fallback) {
        const QColor c(v.toString());
        return c.isValid() ? c : fallback;
    };
    above_ = colour_button(colour(fill["above"], QColor(76, 175, 80, 64)), this);
    below_ = colour_button(colour(fill["below"], QColor(242, 54, 69, 64)), this);
    above_->setToolTip("Where the outlier is above the centre line (set opacity to 0% for no fill)");
    below_->setToolTip("Where the outlier is below the centre line (set opacity to 0% for no fill)");
    f->addRow("Outlier above centre", above_);
    f->addRow("Outlier below centre", below_);
    auto* note = new QLabel("The fill is drawn under the lines, so it never covers them.", this);
    note->setStyleSheet("color: gray");
    f->addRow(note);
    error_ = new QLabel(this);
    error_->setStyleSheet("color: #ef5350");
    f->addRow(error_);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    ok_ = bb->button(QDialogButtonBox::Ok);
    f->addRow(bb);
    connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(centre_, &QComboBox::currentIndexChanged, this, &FillDialog::validate);
    connect(outlier_, &QComboBox::currentIndexChanged, this, &FillDialog::validate);
    validate();
}

void FillDialog::validate() {
    QString err;
    if (lines_.size() < 2) err = "Add at least two lines first (or an indicator with levels).";
    else if (centre_->currentIndex() == outlier_->currentIndex()) err = "Choose two different lines.";
    else if (lines_[centre_->currentIndex()].pane != lines_[outlier_->currentIndex()].pane)
        err = "Both lines must be in the same pane.";
    error_->setText(err);
    ok_->setEnabled(err.isEmpty());
}

QJsonObject FillDialog::fill() const {
    auto ref = [this](QComboBox* box) {
        const auto& l = lines_.value(box->currentIndex());
        return QJsonObject{{"item", l.item}, {"plot", double(l.plot)}};
    };
    return QJsonObject{{"centre", ref(centre_)}, {"outlier", ref(outlier_)},
                       {"above", button_colour(above_).name(QColor::HexArgb)}, {"below", button_colour(below_).name(QColor::HexArgb)}};
}

QString FillDialog::name() const { return name_->text().trimmed().isEmpty() ? QString("Fill") : name_->text().trimmed(); }

TriggerRuleDialog::TriggerRuleDialog(const chart::TriggerRule& r, const QVector<PlotChoice>& plots,
                                     const QVector<QPair<QString, QString>>& alert_sources, QWidget* parent)
    : QDialog(parent), plots_(plots), color_(r.color) {
    setWindowTitle("Trigger");
    auto* f = new QFormLayout(this);
    name_ = new QLineEdit("Trigger", this);
    f->addRow("Name", name_);
    source_ = new QComboBox(this);
    source_->addItem("Rule built here", "rule");
    source_->addItem("Alert condition of an indicator", "alert");
    source_->setCurrentIndex(r.source == "alert" ? 1 : 0);
    f->addRow("Source", source_);
    alert_ = new QComboBox(this);
    for (const auto& [k, l] : alert_sources) alert_->addItem(l, k);
    if (!r.alert_layer.isEmpty()) alert_->setCurrentIndex(std::max(0, alert_->findData(r.alert_layer + "|" + r.alert_key)));
    f->addRow("Alert condition", alert_);
    f->addRow("A", operand_editor(r.a, a_kind_, a_choice_, a_value_));
    op_ = new QComboBox(this);
    for (int i = 0; i <= int(chart::TriggerOp::OutsideRange); ++i)
        op_->addItem(chart::trigger_op_name(chart::TriggerOp(i)), chart::trigger_op_key(chart::TriggerOp(i)));
    op_->setCurrentIndex(op_->findData(chart::trigger_op_key(r.op)));
    f->addRow("Operator", op_);
    f->addRow("B", operand_editor(r.b, b_kind_, b_choice_, b_value_));
    f->addRow("B2 (range end)", operand_editor(r.b2, b2_kind_, b2_choice_, b2_value_));
    freq_ = new QComboBox(this);
    freq_->addItem("Once per bar close (confirmed bars)", "once_per_bar_close");
    freq_->addItem("Once per bar (also the live bar, intrabar)", "once_per_bar");
    freq_->setCurrentIndex(std::max(0, freq_->findData(r.frequency)));
    f->addRow("Frequency", freq_);
    marker_ = new QComboBox(this);
    marker_->addItems({"triangle_up", "triangle_down", "circle", "square", "diamond", "flag", "cross", "xcross"});
    marker_->setCurrentText(r.marker);
    f->addRow("Marker", marker_);
    pos_ = new QComboBox(this);
    pos_->addItems({"below", "above", "price"});
    pos_->setCurrentText(r.position);
    f->addRow("Position", pos_);
    colour_ = colour_button(r.color, this);
    f->addRow("Colour", colour_);
    background_ = new QCheckBox("Background band while the condition holds", this);
    background_->setChecked(r.background);
    label_ = new QCheckBox("Label", this);
    label_->setChecked(r.label);
    notify_ = new QCheckBox("Desktop notification for live confirmed triggers", this);
    notify_->setChecked(r.notify);
    sound_ = new QCheckBox("Sound", this);
    sound_->setChecked(r.sound);
    f->addRow(background_);
    f->addRow(label_);
    f->addRow(notify_);
    f->addRow(sound_);
    message_ = new QLineEdit(r.message, this);
    message_->setToolTip("Placeholders: {{ticker}} {{close}} {{time}} {{interval}}");
    f->addRow("Message", message_);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    f->addRow(bb);
    connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

QWidget* TriggerRuleDialog::operand_editor(const chart::Operand& o, QComboBox*& kind, QComboBox*& choice, QDoubleSpinBox*& value) {
    auto* w = new QWidget(this);
    auto* h = new QHBoxLayout(w);
    h->setContentsMargins(0, 0, 0, 0);
    kind = new QComboBox(w);
    kind->addItem("Price field", "price");
    kind->addItem("Indicator plot", "plot");
    kind->addItem("Constant", "const");
    kind->setCurrentIndex(std::max(0, kind->findData(o.kind)));
    choice = new QComboBox(w);
    value = new QDoubleSpinBox(w);
    value->setRange(-1e12, 1e12);
    value->setDecimals(4);
    value->setValue(o.value);
    h->addWidget(kind);
    h->addWidget(choice, 1);
    h->addWidget(value);
    auto fill = [this, kind, choice, value, o] {
        choice->clear();
        const QString k = kind->currentData().toString();
        if (k == "price") {
            for (const char* fname : {"close", "open", "high", "low", "hl2", "hlc3", "volume"}) choice->addItem(fname, fname);
            choice->setCurrentIndex(std::max(0, choice->findData(o.field)));
        } else if (k == "plot") {
            for (const auto& p : plots_) choice->addItem(p.layer_name + ": " + p.title, p.layer + "|" + QString::number(p.plot));
            choice->setCurrentIndex(std::max(0, choice->findData(o.layer + "|" + QString::number(o.plot))));
        }
        choice->setVisible(k != "const");
        value->setVisible(k == "const");
    };
    fill();
    connect(kind, &QComboBox::currentIndexChanged, this, fill);
    return w;
}

chart::Operand TriggerRuleDialog::read_operand(QComboBox* kind, QComboBox* choice, QDoubleSpinBox* value) const {
    chart::Operand o;
    o.kind = kind->currentData().toString();
    if (o.kind == "price") o.field = choice->currentData().toString();
    else if (o.kind == "plot") {
        const auto parts = choice->currentData().toString().split('|');
        if (parts.size() == 2) {
            o.layer = parts[0];
            o.plot = parts[1].toULongLong();
        }
    }
    o.value = value->value();
    return o;
}

chart::TriggerRule TriggerRuleDialog::rule() const {
    chart::TriggerRule r;
    r.source = source_->currentData().toString();
    const auto parts = alert_->currentData().toString().split('|');
    if (parts.size() == 2) {
        r.alert_layer = parts[0];
        r.alert_key = parts[1];
    }
    r.a = read_operand(a_kind_, a_choice_, a_value_);
    r.b = read_operand(b_kind_, b_choice_, b_value_);
    r.b2 = read_operand(b2_kind_, b2_choice_, b2_value_);
    r.op = chart::trigger_op_from(op_->currentData().toString()).value_or(chart::TriggerOp::CrossesAbove);
    r.frequency = freq_->currentData().toString();
    r.marker = marker_->currentText();
    r.position = pos_->currentText();
    r.color = button_colour(colour_);
    r.background = background_->isChecked();
    r.label = label_->isChecked();
    r.notify = notify_->isChecked();
    r.sound = sound_->isChecked();
    r.message = message_->text();
    return r;
}
QString TriggerRuleDialog::name() const { return name_->text(); }

// ================================================================ drawing style
DrawingStyleDialog::DrawingStyleDialog(const chart::Drawing& d, QWidget* parent) : QDialog(parent), d_(d) {
    using chart::DrawTool;
    setWindowTitle("Drawing: " + chart::draw_tool_name(d.tool));
    resize(440, 380);
    auto* v = new QVBoxLayout(this);
    auto* tabs = new QTabWidget(this);
    auto page = [tabs](const QString& title) {
        auto* w = new QWidget();
        auto* f = new QFormLayout(w);
        tabs->addTab(w, title);
        return f;
    };
    const bool is_text = d.tool == DrawTool::Text;
    const bool has_fill = d.tool == DrawTool::Rectangle || d.tool == DrawTool::ParallelChannel;

    // Style.
    auto* style = page("Style");
    color_ = colour_button(d.color, this);
    style->addRow(is_text ? "Text colour" : d.tool == DrawTool::Fibonacci ? "Trend line colour" : "Line colour", color_);
    width_ = new QDoubleSpinBox(this);
    width_->setRange(0.5, 10);
    width_->setSingleStep(0.5);
    width_->setValue(d.width);
    style_ = new QComboBox(this);
    style_->addItems({"Solid", "Dashed", "Dotted"});
    style_->setCurrentIndex(d.line_style);
    if (!is_text) {
        style->addRow("Line width", width_);
        style->addRow("Line style", style_);
    }
    fill_ = colour_button(d.fill, this);
    if (has_fill) style->addRow("Background", fill_);

    // Text (the Text tool's label).
    text_ = new QLineEdit(d.text, this);
    font_ = new QSpinBox(this);
    font_->setRange(6, 48);
    font_->setValue(d.font_size);
    if (is_text) {
        auto* text = page("Text");
        text->addRow("Text", text_);
        text->addRow("Font size", font_);
    }

    // Levels (Fibonacci): one field per level, with remove and add.
    if (d.tool == DrawTool::Fibonacci) {
        auto* w = new QWidget();
        auto* outer = new QVBoxLayout(w);
        auto* hint = new QLabel("Levels are fractions of the range between the two points (0 = the second point, 1 = the first). "
                                "Each level has its own colour; \"Fill\" shades the band from that level to the next one up.",
                                w);
        hint->setWordWrap(true);
        hint->setStyleSheet("color: gray");
        outer->addWidget(hint);
        auto* fill_row = new QHBoxLayout();
        fib_fill_ = new QCheckBox("Fill between levels", w);
        fib_fill_->setChecked(d.fib_fill);
        fib_opacity_ = new QSpinBox(w);
        fib_opacity_->setRange(0, 100);
        fib_opacity_->setSuffix(" %");
        fib_opacity_->setValue(d.fib_fill_opacity);
        fib_opacity_->setToolTip("Opacity of the fills (each band uses its level's colour)");
        fill_row->addWidget(fib_fill_);
        fill_row->addWidget(new QLabel("Opacity", w));
        fill_row->addWidget(fib_opacity_);
        fill_row->addStretch();
        outer->addLayout(fill_row);
        connect(fib_fill_, &QCheckBox::toggled, this, [this](bool on) {
            fib_opacity_->setEnabled(on);
            for (const auto& r : levels_) r.fill->setEnabled(on);
        });
        fib_opacity_->setEnabled(d.fib_fill);
        auto* rows = new QWidget();
        levels_box_ = new QVBoxLayout(rows);
        levels_box_->setContentsMargins(0, 0, 0, 0);
        levels_box_->addStretch();
        auto* scroll = new QScrollArea(w);
        scroll->setWidget(rows);
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        outer->addWidget(scroll, 1);
        auto* add = new QPushButton("+ Add level", w);
        connect(add, &QPushButton::clicked, this, [this] {
            double top = 0.5;
            for (const auto& r : levels_) top = std::max(top - 0.25, r.value->value());
            add_level_row({levels_.isEmpty() ? 0.5 : top + 0.25, chart::fib_palette_colour(int(levels_.size())), true});
        });
        outer->addWidget(add, 0, Qt::AlignLeft);
        tabs->addTab(w, "Levels");
        for (const auto& lv : d.fib_levels) add_level_row(lv);
    }

    // Coordinates: each point's time and price, as the tool uses them.
    auto* coords = page("Coordinates");
    const bool uses_time = d.tool != DrawTool::HorizontalLine;
    const bool uses_price = d.tool != DrawTool::VerticalLine;
    for (int i = 0; i < d.anchors.size(); ++i) {
        const auto& a = d.anchors[i];
        QDateTimeEdit* t = nullptr;
        QDoubleSpinBox* pr = nullptr;
        if (uses_time) {
            t = new QDateTimeEdit(QDateTime::fromMSecsSinceEpoch(a.t), this);  // shown in local time, as the time axis
            t->setDisplayFormat("yyyy-MM-dd HH:mm");
            t->setCalendarPopup(true);
        }
        if (uses_price) {
            pr = new QDoubleSpinBox(this);
            pr->setDecimals(4);
            pr->setRange(-1e9, 1e12);
            pr->setValue(a.price);
        }
        const QString n = d.anchors.size() > 1 ? QString(" %1").arg(i + 1) : QString();
        // Only fields the user changes are written back, so untouched points keep full precision.
        if (t) {
            connect(t, &QDateTimeEdit::dateTimeChanged, t, [t] { t->setProperty("edited", true); });
            coords->addRow("Time" + n, t);
        }
        if (pr) {
            connect(pr, &QDoubleSpinBox::valueChanged, pr, [pr] { pr->setProperty("edited", true); });
            coords->addRow("Price" + n, pr);
        }
        times_.push_back(t);
        prices_.push_back(pr);
    }

    // Visibility.
    auto* vis = page("Visibility");
    show_on_ = new QComboBox(this);
    show_on_->addItem("All intervals", "all");
    show_on_->addItem("This interval only" + (d.interval.isEmpty() ? QString() : " (" + d.interval + ")"), "this");
    show_on_->addItem("This and lower intervals", "le");
    show_on_->addItem("This and higher intervals", "ge");
    show_on_->setCurrentIndex(std::max(0, show_on_->findData(d.show_on)));
    vis->addRow("Show on", show_on_);
    locked_ = new QCheckBox("Locked (cannot be moved or edited on the chart)", this);
    locked_->setChecked(d.locked);
    vis->addRow(locked_);

    v->addWidget(tabs);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    v->addWidget(bb);
    connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    // Fields this tool does not use keep their values but are never shown (a field outside every
    // layout would otherwise sit on top of the tabs).
    for (QWidget* w : std::initializer_list<QWidget*>{color_, width_, style_, fill_, text_, font_})
        if (w->parentWidget() == this) w->hide();
}

void DrawingStyleDialog::add_level_row(const chart::FibLevel& level) {
    // Level N | value | colour | Fill (to the next level up) | remove
    auto* row = new QWidget();
    auto* h = new QHBoxLayout(row);
    h->setContentsMargins(0, 0, 0, 0);
    auto* label = new QLabel(row);
    auto* sb = new QDoubleSpinBox(row);
    sb->setDecimals(3);
    sb->setRange(-10, 10);
    sb->setSingleStep(0.1);
    sb->setValue(level.value);
    auto* colour = colour_button(level.color.isValid() ? level.color : chart::fib_palette_colour(int(levels_.size())), row);
    colour->setToolTip("Line colour of this level (also its fill colour)");
    auto* fill = new QCheckBox("Fill", row);
    fill->setChecked(level.fill);
    fill->setToolTip("Shade the band from this level to the next level up");
    fill->setEnabled(fib_fill_ && fib_fill_->isChecked());
    auto* remove = new QToolButton(row);
    remove->setText("✕");
    remove->setAutoRaise(true);
    remove->setToolTip("Remove this level");
    h->addWidget(label);
    h->addWidget(sb, 1);
    h->addWidget(colour);
    h->addWidget(fill);
    h->addWidget(remove);
    levels_.push_back({row, label, sb, colour, fill});
    levels_box_->insertWidget(levels_box_->count() - 1, row);  // before the stretch
    renumber_levels();
    connect(remove, &QToolButton::clicked, this, [this, row] {
        for (int i = 0; i < levels_.size(); ++i)
            if (levels_[i].row == row) levels_.removeAt(i--);
        row->deleteLater();
        renumber_levels();
    });
}

void DrawingStyleDialog::renumber_levels() {
    for (int i = 0; i < levels_.size(); ++i) levels_[i].label->setText(QString("Level %1").arg(i + 1));
}

chart::Drawing DrawingStyleDialog::drawing() const {
    chart::Drawing d = d_;
    d.color = button_colour(color_);
    d.fill = button_colour(fill_);
    d.width = width_->value();
    d.line_style = style_->currentIndex();
    d.text = text_->text();
    d.font_size = font_->value();
    d.locked = locked_->isChecked();
    d.show_on = show_on_->currentData().toString();
    if (d.tool == chart::DrawTool::Fibonacci) {
        d.fib_levels.clear();
        for (const auto& r : levels_) d.fib_levels.push_back({r.value->value(), button_colour(r.colour), r.fill->isChecked()});
        std::sort(d.fib_levels.begin(), d.fib_levels.end(),
                  [](const chart::FibLevel& a, const chart::FibLevel& b) { return a.value < b.value; });
        d.fib_fill = fib_fill_->isChecked();
        d.fib_fill_opacity = fib_opacity_->value();
    }
    for (int i = 0; i < d.anchors.size() && i < times_.size(); ++i) {
        if (times_[i] && times_[i]->property("edited").toBool()) d.anchors[i].t = times_[i]->dateTime().toMSecsSinceEpoch();
        if (prices_[i] && prices_[i]->property("edited").toBool()) d.anchors[i].price = prices_[i]->value();
    }
    return d;
}

// ================================================================ API key
ApiKeyDialog::ApiKeyDialog(QWidget* parent) : QDialog(parent) {
    setWindowTitle("EODHD API key");
    auto* f = new QFormLayout(this);
    auto* info = new QLabel("Enter your own EODHD API key (\"Active Trader\" / EOD + Intraday All World Extended, or any plan). "
                            "The key is stored only in the operating system keychain, sent in the Authorization header, "
                            "and redacted from logs. SWA is an independent client and is not affiliated with EODHD.", this);
    info->setWordWrap(true);
    f->addRow(info);
    key_ = new QLineEdit(this);
    key_->setEchoMode(QLineEdit::Password);
    f->addRow("API key", key_);
    auto* show = new QCheckBox("Show", this);
    connect(show, &QCheckBox::toggled, this, [this](bool on) { key_->setEchoMode(on ? QLineEdit::Normal : QLineEdit::Password); });
    f->addRow(show);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
    f->addRow(bb);
    connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
}
QString ApiKeyDialog::key() const { return key_->text().trimmed(); }

// ================================================================ settings
SettingsDialog::SettingsDialog(AppContext& ctx, QWidget* parent) : QDialog(parent), ctx_(ctx) {
    setWindowTitle("Settings");
    resize(520, 480);
    auto* v = new QVBoxLayout(this);
    auto* tabs = new QTabWidget(this);
    auto* data = new QWidget();
    auto* df = new QFormLayout(data);
    auto* key_btn = new QPushButton("Set EODHD API key…", data);
    connect(key_btn, &QPushButton::clicked, this, [this] {
        if (ctx_.request_api_key) ctx_.request_api_key();
    });
    df->addRow("API key", key_btn);
    demo_ = new QCheckBox("Demo mode (synthetic offline data; takes effect after restart)", data);
    demo_->setChecked(ctx_.user->setting("demo_mode", true).toBool());
    df->addRow(demo_);
    reserve_ = new QDoubleSpinBox(data);
    reserve_->setRange(0, 50);
    reserve_->setSuffix(" %");
    reserve_->setValue(ctx_.user->setting("budget_reserve_pct", 5.0).toDouble());
    df->addRow("Interactive budget reserve", reserve_);
    slots_ = new QSpinBox(data);
    slots_->setRange(1, 5000);
    slots_->setValue(ctx_.user->setting("ws_slots", 50).toInt());
    df->addRow("WebSocket symbol slots", slots_);
    poll_ = new QSpinBox(data);
    poll_->setRange(60, 3600);  // EODHD's delayed quotes refresh about once a minute
    poll_->setToolTip("How often delayed quotes are polled (1 API call per symbol). EODHD refreshes them about "
                      "once a minute, so faster polling would only spend calls.");
    poll_->setSuffix(" s");
    poll_->setValue(ctx_.user->setting("poll_seconds", 60).toInt());
    df->addRow("Delayed polling interval", poll_);
    // Lock out what the market-data plan lacks.
    if (ctx_.hub)
        if (const auto plan = ctx_.hub->last(hub::PlanTopic{}); plan && !plan->demo) {
            if (!plan->has(&hub::PlanFeatures::realtime)) {
                slots_->setEnabled(false);
                slots_->setToolTip(plan->lacks(&hub::PlanFeatures::realtime)
                                       ? "Your EODHD plan has no real-time stream" + (plan->realtime_note.isEmpty() ? QString() : " (" + plan->realtime_note + ")")
                                       : QString("The real-time stream has not been confirmed for this key yet"));
            }
            if (plan->lacks(&hub::PlanFeatures::delayed_quotes)) {
                poll_->setEnabled(false);
                poll_->setToolTip("Your EODHD plan includes no delayed quotes");
            }
        }
    stale_ = new QSpinBox(data);
    stale_->setRange(10, 3600);
    stale_->setSuffix(" s");
    stale_->setValue(ctx_.user->setting("fx_stale_seconds", 120).toInt());
    df->addRow("FX stale after", stale_);
    tabs->addTab(data, "Data");
    auto* disp = new QWidget();
    auto* pf = new QFormLayout(disp);
    base_ = new QComboBox(disp);
    base_->addItems(currency_list());
    base_->setCurrentText(ctx_.fx->base_currency());
    pf->addRow("Application base currency", base_);
    theme_ = new QComboBox(disp);
    theme_->addItems({"dark", "light"});
    theme_->setCurrentText(ctx_.user->setting("theme", "dark").toString());
    pf->addRow("Theme", theme_);
    tabs->addTab(disp, "Display");
    auto* ind = new QWidget();
    auto* inf = new QFormLayout(ind);
    const auto& tc = ctx_.builds->toolchain();
    inf->addRow(new QLabel("Detected: " + tc.describe().toHtmlEscaped(), ind));
    cmake_ = new QLineEdit(ctx_.user->setting("tool_cmake", "").toString(), ind);
    ninja_ = new QLineEdit(ctx_.user->setting("tool_ninja", "").toString(), ind);
    cxx_ = new QLineEdit(ctx_.user->setting("tool_cxx", "").toString(), ind);
    cmake_->setPlaceholderText(tc.cmake);
    ninja_->setPlaceholderText(tc.ninja);
    cxx_->setPlaceholderText(tc.cxx);
    inf->addRow("CMake", cmake_);
    inf->addRow("Ninja", ninja_);
    inf->addRow("C++ compiler", cxx_);
    build_on_save_ = new QCheckBox("Build on save", ind);
    build_on_save_->setChecked(ctx_.user->setting("build_on_save", true).toBool());
    inf->addRow(build_on_save_);
    inf->addRow(new QLabel("Scripts folder (trusted development directory):\n" + base::Paths::scripts_dir(), ind));
    tabs->addTab(ind, "Indicators");
    auto* st = new QWidget();
    auto* sf = new QFormLayout(st);
    storage_ = new QLabel(st);
    storage_->setText(QString("Data folder: %1\nmarket cache: %2 MB")
                          .arg(base::Paths::data_dir())
                          .arg(ctx_.market->file_size() / 1048576.0, 0, 'f', 1));
    sf->addRow(storage_);
    auto* vacuum = new QPushButton("Compact the market cache (VACUUM)", st);
    connect(vacuum, &QPushButton::clicked, this, [this] {
        ctx_.market->vacuum();
        storage_->setText(QString("Data folder: %1\nmarket cache: %2 MB").arg(base::Paths::data_dir()).arg(ctx_.market->file_size() / 1048576.0, 0, 'f', 1));
    });
    sf->addRow(vacuum);
    sf->addRow(new QLabel("Privacy: no telemetry. Network traffic goes only to EODHD. Logs are local and redact keys.", st));
    tabs->addTab(st, "Storage & privacy");
    v->addWidget(tabs);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    v->addWidget(bb);
    connect(bb, &QDialogButtonBox::accepted, this, [this] {
        save();
        accept();
    });
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

void SettingsDialog::save() {
    auto* u = ctx_.user;
    u->set_setting("demo_mode", demo_->isChecked());
    u->set_setting("budget_reserve_pct", reserve_->value());
    u->set_setting("ws_slots", slots_->value());
    u->set_setting("poll_seconds", poll_->value());
    u->set_setting("fx_stale_seconds", stale_->value());
    u->set_setting("base_currency", base_->currentText());
    u->set_setting("theme", theme_->currentText());
    u->set_setting("tool_cmake", cmake_->text());
    u->set_setting("tool_ninja", ninja_->text());
    u->set_setting("tool_cxx", cxx_->text());
    u->set_setting("build_on_save", build_on_save_->isChecked());
    ctx_.fx->set_base_currency(base_->currentText());
    ctx_.fx->set_stale_after(stale_->value());
}

// ================================================================ data browser
DataBrowserDialog::DataBrowserDialog(AppContext& ctx, QWidget* parent) : QDialog(parent), ctx_(ctx) {
    setWindowTitle("Data Browser (local store, EODHD-shaped queries)");
    resize(820, 600);
    auto* v = new QVBoxLayout(this);
    auto* row = new QHBoxLayout();
    query_ = new QComboBox(this);
    query_->addItems({"eod", "intraday", "real-time", "search", "exchange-symbol-list", "splits", "div", "coverage"});
    symbol_ = new QLineEdit("DEMO1.US", this);
    from_ = new QLineEdit(QDate::currentDate().addDays(-30).toString(Qt::ISODate), this);
    to_ = new QLineEdit(QDate::currentDate().toString(Qt::ISODate), this);
    interval_ = new QComboBox(this);
    interval_->addItems({"1m", "5m", "1h"});
    auto* run = new QPushButton("Run", this);
    row->addWidget(query_);
    row->addWidget(symbol_, 1);
    row->addWidget(new QLabel("from", this));
    row->addWidget(from_);
    row->addWidget(new QLabel("to", this));
    row->addWidget(to_);
    row->addWidget(interval_);
    row->addWidget(run);
    v->addLayout(row);
    v->addWidget(new QLabel("Queries are served only from the local store and never trigger a network request.", this));
    out_ = new QPlainTextEdit(this);
    out_->setReadOnly(true);
    out_->setFont(QFont("Consolas", 9));
    v->addWidget(out_, 3);
    usage_ = new QTableWidget(0, 2, this);
    usage_->setHorizontalHeaderLabels({"Instrument", "Stored bars"});
    usage_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    v->addWidget(new QLabel(QString("Storage: %1 MB").arg(ctx_.market->file_size() / 1048576.0, 0, 'f', 1), this));
    v->addWidget(usage_, 1);
    for (const auto& u : ctx_.market->usage()) {
        const int r = usage_->rowCount();
        usage_->insertRow(r);
        usage_->setItem(r, 0, new QTableWidgetItem(u.symbol));
        usage_->setItem(r, 1, new QTableWidgetItem(QString::number(u.bars)));
    }
    connect(run, &QPushButton::clicked, this, &DataBrowserDialog::run);
}

void DataBrowserDialog::run() {
    const QString q = query_->currentText(), s = symbol_->text().trimmed();
    const QDate from = QDate::fromString(from_->text(), Qt::ISODate), to = QDate::fromString(to_->text(), Qt::ISODate);
    QJsonDocument doc;
    auto* api = ctx_.local_api;
    if (q == "eod") doc = QJsonDocument(api->eod(s, from, to));
    else if (q == "intraday")
        doc = QJsonDocument(api->intraday(s, interval_->currentText(), QDateTime(from, QTime(0, 0), QTimeZone::UTC).toSecsSinceEpoch(),
                                          QDateTime(to.addDays(1), QTime(0, 0), QTimeZone::UTC).toSecsSinceEpoch()));
    else if (q == "real-time") doc = QJsonDocument(api->real_time(s));
    else if (q == "search") doc = QJsonDocument(api->search(s, 30));
    else if (q == "exchange-symbol-list") doc = QJsonDocument(api->exchange_symbol_list(s));
    else if (q == "splits") doc = QJsonDocument(api->splits(s, from, to));
    else if (q == "div") doc = QJsonDocument(api->div(s, from, to));
    else doc = QJsonDocument(api->coverage(s));
    QString text = QString::fromUtf8(doc.toJson(QJsonDocument::Indented));
    if (text.size() > 400000) text = text.left(400000) + "\n... (truncated)";
    out_->setPlainText(text);
}

// ================================================================ transaction
TransactionDialog::TransactionDialog(AppContext& ctx, const store::TxnRow& initial, QWidget* parent)
    : QDialog(parent), ctx_(ctx), t_(initial) {
    setWindowTitle(initial.id ? "Edit transaction" : "Add transaction");
    resize(560, 600);
    auto* v = new QVBoxLayout(this);
    form_ = new QFormLayout();
    type_ = new QComboBox(this);
    for (const char* x : {"buy", "sell", "income", "expense", "deposit", "withdraw"}) type_->addItem(QString(x).at(0).toUpper() + QString(x).mid(1), x);
    type_->setCurrentIndex(std::max(0, type_->findData(initial.type.isEmpty() ? "buy" : initial.type)));
    subtype_ = new QComboBox(this);
    symbol_ = new QLineEdit(initial.symbol, this);
    symbol_->setPlaceholderText("e.g. VWRL.L or VWRL* (wildcards * ?)");
    description_ = new QLineEdit(this);
    description_->setPlaceholderText("search by name, e.g. Vanguard FTSE All-World*");
    results_ = new QListWidget(this);
    results_->setMaximumHeight(120);
    results_->hide();
    auto text_field = [this] {
        auto* l = new QLabel(QStringLiteral("—"), this);
        l->setTextInteractionFlags(Qt::TextSelectableByMouse);
        return l;
    };
    name_ = text_field();
    name_->setWordWrap(true);
    ticker_ = text_field();
    isin_ = text_field();
    exchange_ = text_field();
    currency_ = text_field();
    security_id_ = new QLineEdit(initial.security_id, this);
    security_type_ = new QComboBox(this);
    security_type_->addItems({"", "SEDOL", "CUSIP", "FIGI", "WKN", "Other"});
    security_type_->setCurrentText(initial.security_id_type);
    date_ = new QDateTimeEdit(initial.date ? QDateTime::fromMSecsSinceEpoch(initial.date) : QDateTime::currentDateTime(), this);
    date_->setCalendarPopup(true);
    date_->setDisplayFormat("yyyy-MM-dd HH:mm");
    date_->setMaximumDateTime(QDateTime::currentDateTime().addSecs(60));
    auto number = [this](double max, int decimals, double value) {
        auto* b = new QDoubleSpinBox(this);
        b->setRange(0, max);
        b->setDecimals(decimals);
        b->setValue(value);
        b->setGroupSeparatorShown(true);
        return b;
    };
    units_ = number(1e12, 6, initial.units);
    price_ = number(1e12, 6, initial.price);
    total_ = number(1e15, 4, initial.total);
    fee_ = number(1e9, 4, initial.fee);
    amount_ = number(1e15, 4, initial.amount);
    txn_currency_ = new QComboBox(this);
    txn_currency_->setEditable(true);  // any ISO code; the list holds the common ones
    txn_currency_->addItems(currency_list());
    cost_ = text_field();
    fx_ = new QLineEdit(std::isfinite(initial.fx_rate) ? QString::number(initial.fx_rate, 'g', 10) : QString(), this);
    fx_->setPlaceholderText("from the daily FX close on the date");
    fx_auto_ = !std::isfinite(initial.fx_rate);
    notes_ = new QLineEdit(initial.notes, this);
    auto* sid = new QWidget(this);
    auto* sh = new QHBoxLayout(sid);
    sh->setContentsMargins(0, 0, 0, 0);
    sh->addWidget(security_type_);
    sh->addWidget(security_id_, 1);
    for (auto [w, n] : std::initializer_list<std::pair<QWidget*, const char*>>{
             {type_, "type"}, {symbol_, "symbol"}, {name_, "name"}, {ticker_, "ticker"}, {isin_, "isin"}, {exchange_, "exchange"},
             {currency_, "instrument_currency"}, {units_, "units"}, {price_, "price"}, {total_, "total"}, {fee_, "fee"},
             {txn_currency_, "transaction_currency"}, {amount_, "amount"}, {cost_, "cost"}, {fx_, "fx"}, {date_, "date"}})
        w->setObjectName(n);
    // Rows, in order. Labels are set by type_changed() (required ones red with " *").
    auto row = [this](const QString& label, QWidget* field) {
        label_text_[field] = label;
        form_->addRow(label, field);
    };
    row("Type", type_);
    row("Subtype", subtype_);
    row("Symbol", symbol_);
    row("Find by name", description_);
    row("", results_);
    row("Name", name_);
    row("Ticker", ticker_);
    row("ISIN", isin_);
    row("Exchange", exchange_);
    row("Instrument currency", currency_);
    row("Security ID", sid);
    label_text_[security_id_] = "Security ID";
    row("Transaction date", date_);
    row("Units", units_);
    row("Price per unit", price_);
    row("Total price", total_);
    row("Trading fee", fee_);
    row("Transaction currency", txn_currency_);
    row("Amount", amount_);
    row("Cost incl. fees", cost_);
    row("FX rate to base", fx_);
    row("Notes", notes_);
    v->addLayout(form_);
    auto* legend = new QLabel("<span style='color:#ef5350'>Red fields marked *</span> are required. Fields shown as text come from the "
                              "symbol; the price, total and fee are in the transaction currency.",
                              this);
    legend->setWordWrap(true);
    v->addWidget(legend);
    error_ = new QLabel(this);
    error_->setStyleSheet("color: #ef5350");
    error_->setWordWrap(true);
    v->addWidget(error_);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    v->addWidget(bb);
    connect(bb, &QDialogButtonBox::accepted, this, &TransactionDialog::accept_if_valid);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    debounce_.setSingleShot(true);
    debounce_.setInterval(350);
    connect(&debounce_, &QTimer::timeout, this, [this] { search(desc_mode_ ? description_->text() : symbol_->text(), desc_mode_); });
    connect(symbol_, &QLineEdit::textEdited, this, [this] {
        desc_mode_ = false;
        debounce_.start();
    });
    connect(description_, &QLineEdit::textEdited, this, [this] {
        desc_mode_ = true;
        debounce_.start();
    });
    connect(results_, &QListWidget::itemClicked, this, [this](QListWidgetItem* it) {
        const int i = results_->row(it);
        if (i >= 0 && i < found_.size()) pick(found_[i]);
    });
    // Units x price per unit = total price: whichever of price and total was typed last is kept,
    // and the other follows (so typing the total, then the units, gives the price).
    connect(units_, &QDoubleSpinBox::valueChanged, this, [this] { units_or_price_changed(!total_led_); });
    connect(price_, &QDoubleSpinBox::valueChanged, this, [this] {
        if (syncing_) return;
        total_led_ = false;
        units_or_price_changed(true);
    });
    connect(total_, &QDoubleSpinBox::valueChanged, this, [this] {
        if (syncing_) return;
        total_led_ = true;
        units_or_price_changed(false);
    });
    connect(fee_, &QDoubleSpinBox::valueChanged, this, &TransactionDialog::update_derived);
    connect(type_, &QComboBox::currentIndexChanged, this, &TransactionDialog::type_changed);
    connect(txn_currency_, &QComboBox::currentTextChanged, this, [this] {
        update_derived();
        refresh_fx();
    });
    connect(date_, &QDateTimeEdit::dateTimeChanged, this, &TransactionDialog::refresh_fx);
    connect(fx_, &QLineEdit::textEdited, this, [this] { fx_auto_ = fx_->text().trimmed().isEmpty(); });
    // The instrument: the stored one when editing, else what the symbol resolves to.
    instrument_ = initial.instrument;
    instrument_ccy_ = initial.currency;
    show_instrument(initial.description, initial.ticker, initial.isin, initial.exchange, initial.currency);
    if (!initial.symbol.isEmpty())
        if (auto in = ctx_.master->resolve(initial.symbol)) {
            instrument_ = in->id;
            if (initial.description.isEmpty()) show_instrument(in->name, in->code, in->isin, in->exchange, in->currency);
        }
    // Transaction currency: the stored one, else the legacy fee currency / instrument currency.
    const QString tc = !initial.txn_currency.isEmpty() ? initial.txn_currency
                       : !initial.fee_currency.isEmpty() ? initial.fee_currency
                                                         : initial.currency;
    if (!tc.isEmpty()) txn_currency_->setCurrentText(tc);
    total_led_ = initial.total > 0 && !(initial.price > 0);
    type_changed();
    update_derived();
    QTimer::singleShot(0, this, &TransactionDialog::refresh_fx);  // after the caller sets base_currency_fn
}

QString TransactionDialog::row_label(QWidget* field) const {
    if (!row_visible(field)) return {};
    auto* l = qobject_cast<QLabel*>(form_->labelForField(field == security_id_ ? security_id_->parentWidget() : field));
    return l ? l->text() : QString();
}

bool TransactionDialog::row_visible(QWidget* field) const {
    QWidget* w = field == security_id_ ? security_id_->parentWidget() : field;
    int r = -1;
    QFormLayout::ItemRole role;
    form_->getWidgetPosition(w, &r, &role);
    return r >= 0 && form_->isRowVisible(r);
}

void TransactionDialog::set_required(QWidget* field, bool required) {
    required_[field] = required;
    QWidget* w = field == security_id_ ? security_id_->parentWidget() : field;
    if (auto* l = qobject_cast<QLabel*>(form_->labelForField(w))) {
        l->setText(label_text_.value(field) + (required ? " *" : ""));
        l->setStyleSheet(required ? "color: #ef5350; font-weight: bold;" : "");
    }
}

void TransactionDialog::show_instrument(const QString& name, const QString& ticker, const QString& isin, const QString& exchange,
                                        const QString& ccy) {
    auto put = [](QLabel* l, const QString& s) { l->setText(s.trimmed().isEmpty() ? QStringLiteral("—") : s); };
    put(name_, name);
    put(ticker_, ticker);
    put(isin_, isin);
    put(exchange_, exchange);
    put(currency_, ccy);
    instrument_ccy_ = ccy;
}

void TransactionDialog::type_changed() {
    const QString t = type_->currentData().toString();
    const bool trade = t == "buy" || t == "sell";
    const bool cash_with_symbol = t == "income" || t == "expense";
    subtype_->clear();
    if (t == "income") subtype_->addItems({"dividend", "interest", "other"});
    else if (t == "expense") subtype_->addItems({"fee", "tax", "other"});
    if (!t_.subtype.isEmpty()) subtype_->setCurrentText(t_.subtype);
    // Fields that do not apply to the type are removed (not disabled); the rest close up.
    auto show = [this](QWidget* field, bool on) {
        QWidget* w = field == security_id_ ? security_id_->parentWidget() : field;
        int r = -1;
        QFormLayout::ItemRole role;
        form_->getWidgetPosition(w, &r, &role);
        if (r >= 0) form_->setRowVisible(r, on);
    };
    const bool symbol = trade || cash_with_symbol;
    show(subtype_, cash_with_symbol);
    for (QWidget* w : std::initializer_list<QWidget*>{symbol_, description_, name_, ticker_, isin_, exchange_, currency_, security_id_}) show(w, symbol);
    if (!symbol) results_->hide();
    show(results_, symbol && results_->count() > 0 && results_->isVisible());
    for (QWidget* w : std::initializer_list<QWidget*>{units_, price_, total_, fee_, cost_}) show(w, trade);
    show(amount_, !trade);
    if (auto* l = qobject_cast<QLabel*>(form_->labelForField(cost_))) l->setText(t == "sell" ? "Proceeds after fees" : "Cost incl. fees");
    label_text_[amount_] = t == "income" ? "Amount received" : t == "expense" ? "Amount paid" : t == "deposit" ? "Amount deposited" : "Amount withdrawn";
    label_text_[symbol_] = cash_with_symbol ? "Symbol (optional)" : "Symbol";
    // Required: what the portfolio needs to work.
    set_required(type_, false);
    set_required(symbol_, trade);
    set_required(units_, trade);
    set_required(price_, trade);
    set_required(total_, trade);
    set_required(txn_currency_, true);
    set_required(amount_, !trade);
    for (QWidget* w : std::initializer_list<QWidget*>{subtype_, description_, security_id_, date_, fee_, fx_, notes_}) set_required(w, false);
    refresh_fx();
}

void TransactionDialog::units_or_price_changed(bool price_edited) {
    if (syncing_) return;
    syncing_ = true;
    if (price_edited) total_->setValue(units_->value() * price_->value());
    else if (units_->value() > 0) price_->setValue(total_->value() / units_->value());
    syncing_ = false;
    update_derived();
}

void TransactionDialog::update_derived() {
    // What a trade costs or brings in, in the transaction currency (this is not the Amount field,
    // which is for income, expenses, deposits and withdrawals).
    const bool sell = type_->currentData().toString() == "sell";
    const double v = sell ? total_->value() - fee_->value() : total_->value() + fee_->value();
    cost_->setText(QLocale().toString(v, 'f', 2) + " " + txn_currency_->currentText());
}

void TransactionDialog::refresh_fx() {
    // Filled in from the daily FX close on the transaction date (transaction currency -> base), unless typed.
    if (!fx_auto_ || !base_currency_fn || !ctx_.fx) return;
    const QString from = fx::major_of(txn_currency_->currentText().trimmed());
    const QString base = base_currency_fn();
    if (auto* l = qobject_cast<QLabel*>(form_->labelForField(fx_))) l->setText(QString("FX rate, %1 to %2").arg(from.isEmpty() ? "?" : from, base));
    if (from.isEmpty() || from == base) {
        fx_->clear();
        return;
    }
    const auto r = ctx_.fx->historical(from, base, date_->dateTime().toMSecsSinceEpoch());
    fx_->setText(r.valid() ? QString::number(r.value, 'g', 8) : QString());
}

void TransactionDialog::search(const QString& text, bool) {
    if (text.trimmed().size() < 1) {
        results_->hide();
        type_changed();
        return;
    }
    ctx_.master->search(text, 20, {}, {}, [this](QVector<Instrument> r, bool) {
        found_ = r;
        results_->clear();
        for (const auto& in : r) results_->addItem(in.symbol() + "  —  " + in.name + "  (" + in.currency + ")");
        int row = -1;
        QFormLayout::ItemRole role;
        form_->getWidgetPosition(results_, &row, &role);
        if (row >= 0) form_->setRowVisible(row, !r.isEmpty());
        results_->setVisible(!r.isEmpty());
    });
}

void TransactionDialog::pick(const Instrument& in) {
    instrument_ = in.id;
    symbol_->setText(in.symbol());
    description_->clear();
    show_instrument(in.name, in.code, in.isin, in.exchange, in.currency);
    // The price is usually quoted in the instrument currency.
    txn_currency_->setCurrentText(in.currency);
    results_->hide();
    int row = -1;
    QFormLayout::ItemRole role;
    form_->getWidgetPosition(results_, &row, &role);
    if (row >= 0) form_->setRowVisible(row, false);
    refresh_fx();
}

void TransactionDialog::accept_if_valid() {
    store::TxnRow t = t_;
    t.type = type_->currentData().toString();
    const bool trade = t.type == "buy" || t.type == "sell";
    const bool with_symbol = trade || t.type == "income" || t.type == "expense";
    t.subtype = t.type == "income" || t.type == "expense" ? subtype_->currentText() : QString();
    t.symbol = with_symbol ? symbol_->text().trimmed() : QString();
    if (!t.symbol.isEmpty()) {
        if (auto in = ctx_.master->resolve(t.symbol)) {
            t.symbol = in->symbol();
            instrument_ = in->id;
            if (instrument_ccy_.isEmpty()) show_instrument(in->name, in->code, in->isin, in->exchange, in->currency);
        }
    }
    auto text_of = [](QLabel* l) { return l->text() == QStringLiteral("—") ? QString() : l->text(); };
    t.instrument = t.symbol.isEmpty() ? 0 : instrument_;
    t.description = t.symbol.isEmpty() ? QString() : text_of(name_);
    t.ticker = t.symbol.isEmpty() ? QString() : text_of(ticker_);
    t.isin = t.symbol.isEmpty() ? QString() : text_of(isin_);
    t.exchange = t.symbol.isEmpty() ? QString() : text_of(exchange_);
    t.security_id = with_symbol ? security_id_->text().trimmed() : QString();
    t.security_id_type = with_symbol ? security_type_->currentText() : QString();
    t.date = date_->dateTime().toMSecsSinceEpoch();
    const QString tc = txn_currency_->currentText().trimmed().toUpper();
    t.txn_currency = tc;
    if (trade) {
        t.currency = text_of(currency_);  // the instrument's currency
        t.units = units_->value();
        t.price = price_->value();
        t.total = total_->value();
        t.fee = fee_->value();
        t.fee_currency = tc;  // fees are in the transaction currency
        t.amount = 0;
    } else {
        t.currency = tc;  // cash currency
        t.units = t.price = t.total = t.fee = 0;
        t.fee_currency.clear();
        t.amount = amount_->value();
    }
    bool ok = false;
    const double fx = fx_->text().toDouble(&ok);
    t.fx_rate = ok && fx > 0 ? fx : kNaN;
    t.notes = notes_->text();
    // Required fields: outline the missing ones and say what is needed.
    QStringList missing;
    auto need = [&](QWidget* w, bool ok_value, const QString& what) {
        w->setStyleSheet(ok_value ? QString() : QStringLiteral("border: 1px solid #ef5350;"));
        if (!ok_value) missing << what;
    };
    if (trade) {
        need(symbol_, !t.symbol.isEmpty() && !t.currency.isEmpty(), "a symbol (choose it from the search results)");
        need(units_, t.units > 0, "the number of units");
        need(price_, t.price > 0 || t.total > 0, "the price per unit or the total price");
        total_->setStyleSheet(price_->styleSheet());
    } else {
        need(amount_, t.amount > 0, "the amount");
    }
    need(txn_currency_, tc.size() == 3, "the transaction currency (a 3-letter code)");
    QString err;
    if (!missing.isEmpty()) err = "Please enter " + missing.join(", ") + ".";
    else if (t.security_id_type == "SEDOL" && !t.security_id.isEmpty() && !market::valid_sedol(t.security_id)) err = "The SEDOL check digit is not valid";
    else if (t.security_id_type == "CUSIP" && !t.security_id.isEmpty() && !market::valid_cusip(t.security_id)) err = "The CUSIP check digit is not valid";
    if (!err.isEmpty()) {
        error_->setText(err);
        return;
    }
    t_ = t;
    accept();
}

// ================================================================ portfolio settings
PortfolioSettingsDialog::PortfolioSettingsDialog(const store::PortfolioRow& p, QWidget* parent) : QDialog(parent), p_(p) {
    setWindowTitle("Portfolio settings");
    auto* f = new QFormLayout(this);
    name_ = new QLineEdit(p.name, this);
    base_ = new QComboBox(this);
    base_->addItems(currency_list());
    base_->setCurrentText(p.base_currency);
    method_ = new QComboBox(this);
    method_->addItem("FIFO", "fifo");
    method_->addItem("Average cost", "average");
    method_->setCurrentIndex(p.method == "average" ? 1 : 0);
    fees_ = new QCheckBox("Include fees in the cost basis", this);
    fees_->setChecked(p.include_fees);
    closed_ = new QCheckBox("Show closed positions", this);
    closed_->setChecked(p.show_closed);
    short_ = new QCheckBox("Allow short selling", this);
    short_->setChecked(p.allow_short);
    f->addRow("Name", name_);
    f->addRow("Base currency", base_);
    f->addRow("Cost-basis method", method_);
    f->addRow(fees_);
    f->addRow(closed_);
    f->addRow(short_);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    f->addRow(bb);
    connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

store::PortfolioRow PortfolioSettingsDialog::portfolio() const {
    store::PortfolioRow p = p_;
    p.name = name_->text();
    p.base_currency = base_->currentText();
    p.method = method_->currentData().toString();
    p.include_fees = fees_->isChecked();
    p.show_closed = closed_->isChecked();
    p.allow_short = short_->isChecked();
    return p;
}

bool confirm_plugin_trust(QWidget* parent, const QString& path, const QString& sha256, const QString& name) {
    QMessageBox box(parent);
    box.setIcon(QMessageBox::Warning);
    box.setWindowTitle("Load native indicator plugin?");
    box.setText("This indicator is native code. It runs with your user privileges inside SWA and is <b>not sandboxed</b>.");
    box.setInformativeText(QString("Path: %1\nSHA-256: %2\nSelf-declared name: %3\nSignature not checked.\n\nLoad it only if you trust its source.")
                               .arg(path, sha256, name.isEmpty() ? QString("unknown until loaded") : name));
    box.setStandardButtons(QMessageBox::Yes | QMessageBox::No);
    box.setDefaultButton(QMessageBox::No);
    return box.exec() == QMessageBox::Yes;
}

// ================================================================ DataSourcesDialog
namespace {
QString source_state_text(sources::SourceManager& m, const sources::Source& s) {
    const auto& i = s.info();
    switch (m.state(i.id)) {
        case sources::State::Off: return "off";
        case sources::State::NeedsKey: return "needs a key";
        case sources::State::Ready: return i.fields.isEmpty() ? "on (no key needed)" : "on";
    }
    return {};
}
}  // namespace

DataSourcesDialog::DataSourcesDialog(AppContext& ctx, const QString& focus_id, QWidget* parent, const QString& context)
    : QDialog(parent), ctx_(ctx) {
    setWindowTitle("Data sources");
    resize(980, 640);
    auto* v = new QVBoxLayout(this);
    if (!context.isEmpty()) {
        auto* why = new QLabel(context, this);
        why->setObjectName("context");
        why->setWordWrap(true);
        why->setStyleSheet("QLabel { color: #e0a030; font-weight: bold; padding: 4px 0; }");
        v->addWidget(why);
    }
    auto* intro = new QLabel(
        "EODHD publishes intraday history hours after the market trades (for crypto, its 1-minute bars end at midnight UTC). "
        "Until then these free sources fill the gap in charts, indicators and triggers with 1-minute bars, marked in the chart "
        "header and replaced by EODHD's own bars once published. The newest minutes still come from the live stream or EODHD's "
        "delayed quotes. Keys are kept in Windows Credential Manager, never in files or logs.",
        this);
    intro->setWordWrap(true);
    v->addWidget(intro);
    auto* split = new QHBoxLayout;
    list_ = new QListWidget(this);
    list_->setMinimumWidth(240);
    list_->setMaximumWidth(300);
    split->addWidget(list_);
    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    detail_ = new QWidget(scroll);
    detail_->setLayout(new QVBoxLayout);
    scroll->setWidget(detail_);
    split->addWidget(scroll, 1);
    v->addLayout(split, 1);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    v->addWidget(bb);
    connect(list_, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row < 0) return;
        show_source(list_->item(row)->data(Qt::UserRole).toString());
    });
    refresh_list();
    select(focus_id.isEmpty() && list_->count() ? list_->item(0)->data(Qt::UserRole).toString() : focus_id);
}

void DataSourcesDialog::refresh_list() {
    const QString keep = current_;
    list_->blockSignals(true);
    list_->clear();
    if (ctx_.sources)
        for (const auto& s : ctx_.sources->sources()) {
            auto* it = new QListWidgetItem(s->info().name + "  -  " + source_state_text(*ctx_.sources, *s), list_);
            it->setData(Qt::UserRole, s->info().id);
            it->setToolTip(s->info().covers);
        }
    auto* more = new QListWidgetItem("Not used yet (other free sources)", list_);
    more->setData(Qt::UserRole, QString("planned"));
    for (int i = 0; i < list_->count(); ++i)
        if (list_->item(i)->data(Qt::UserRole).toString() == keep) list_->setCurrentRow(i);
    list_->blockSignals(false);
}

void DataSourcesDialog::select(const QString& id) {
    for (int i = 0; i < list_->count(); ++i)
        if (list_->item(i)->data(Qt::UserRole).toString() == id) {
            list_->blockSignals(true);
            list_->setCurrentRow(i);
            list_->blockSignals(false);
            show_source(id);
            return;
        }
}

QString DataSourcesDialog::selected() const { return current_; }

QString DataSourcesDialog::detail_text() const {
    QStringList t;
    for (auto* l : detail_->findChildren<QLabel*>())
        if (!l->text().isEmpty()) t << l->text();
    return t.join("\n");
}

void DataSourcesDialog::show_source(const QString& id) {
    current_ = id;
    auto* lay = static_cast<QVBoxLayout*>(detail_->layout());
    while (auto* item = lay->takeAt(0)) {
        if (auto* w = item->widget()) {
            w->hide();
            w->deleteLater();
        }
        delete item;
    }
    auto label = [&](const QString& html) {
        auto* l = new QLabel(html, detail_);
        l->setWordWrap(true);
        l->setTextFormat(Qt::RichText);
        l->setOpenExternalLinks(true);
        l->setTextInteractionFlags(Qt::TextBrowserInteraction);
        lay->addWidget(l);
        return l;
    };
    if (id == "planned") {
        label("<b>Other free sources (not used yet)</b>");
        for (const auto& p : sources::planned_sources())
            label(QString("<b>%1</b> - %2<br>%3<br><a href=\"%4\">%4</a>")
                      .arg(p.name.toHtmlEscaped(), p.covers.toHtmlEscaped(), p.why.toHtmlEscaped(), p.url));
        lay->addStretch(1);
        return;
    }
    const sources::Source* s = ctx_.sources ? ctx_.sources->find(id) : nullptr;
    if (!s) {
        lay->addStretch(1);
        return;
    }
    auto& m = *ctx_.sources;
    const auto& i = s->info();
    label(QString("<h3 style='margin:0'>%1</h3><i>%2</i> - %3")
              .arg(i.name.toHtmlEscaped(), i.kind.toHtmlEscaped(), source_state_text(m, *s).toHtmlEscaped()));
    if (const QString e = m.last_error(id); !e.isEmpty())
        label("<span style='color:#e05050'>Last problem: " + e.toHtmlEscaped() + "</span>");
    auto row = [](const QString& k, const QString& val) { return "<p><b>" + k + "</b><br>" + val.toHtmlEscaped() + "</p>"; };
    label(row("Covers", i.covers) + row("Data", i.data) + row("Account / key", i.access) + row("Limits", i.limits) +
          row("Terms", i.terms) +
          QString("<p><a href=\"%1\">%2</a> &nbsp;&middot;&nbsp; <a href=\"%3\">API documentation</a></p>")
              .arg(i.signup_url, i.fields.isEmpty() ? QString("Website") : QString("Sign up / get a key"), i.docs_url));
    if (!i.steps.isEmpty()) {
        QString st = "<b>How to get the key</b><ol style='margin-top:2px'>";
        for (const auto& x : i.steps) st += "<li>" + x.toHtmlEscaped() + "</li>";
        label(st + "</ol>");
    }
    auto* use = new QCheckBox("Use this source to fill gaps", detail_);
    use->setObjectName("use");
    use->setChecked(m.enabled(id));
    connect(use, &QCheckBox::toggled, this, [this, id](bool on) {
        ctx_.sources->set_enabled(id, on);
        refresh_list();
    });
    lay->addWidget(use);
    auto* sug = new QCheckBox("Ask for its key when EODHD has no data for a chart it could fill", detail_);
    sug->setChecked(m.suggest(id));
    connect(sug, &QCheckBox::toggled, this, [this, id](bool on) { ctx_.sources->set_suggest(id, on); });
    lay->addWidget(sug);
    if (!i.fields.isEmpty()) {
        auto* box = new QGroupBox("Key", detail_);
        auto* form = new QFormLayout(box);
        QVector<QPair<sources::Field, QLineEdit*>> edits;
        for (const auto& f : i.fields) {
            auto* e = new QLineEdit(box);
            e->setObjectName("field_" + f.key);
            const bool saved = m.has_credential(id, f.key);
            if (f.secret) {
                e->setEchoMode(QLineEdit::Password);
                e->setPlaceholderText(saved ? "saved (hidden) - type to replace" : f.hint);
            } else {
                e->setText(saved ? m.saved_credential(id, f.key) : QString());
                e->setPlaceholderText(f.hint);
            }
            auto* fl = new QLabel(f.label + (f.optional ? "" : " *"), box);
            if (!f.optional && !saved) fl->setStyleSheet("color: #e05050;");
            form->addRow(fl, e);
            edits.push_back({f, e});
        }
        auto* result = new QLabel(box);
        result->setWordWrap(true);
        auto* btns = new QHBoxLayout;
        auto* test = new QPushButton("Test", box);
        auto* save = new QPushButton("Save", box);
        auto* remove = new QPushButton("Remove key", box);
        btns->addWidget(test);
        btns->addWidget(save);
        btns->addWidget(remove);
        btns->addStretch(1);
        form->addRow(btns);
        form->addRow(result);
        auto* mgr = &m;
        auto typed = [edits, mgr, id] {
            QHash<QString, QString> c;
            for (const auto& [f, e] : edits)
                c.insert(f.key, e->text().trimmed().isEmpty() ? mgr->saved_credential(id, f.key) : e->text().trimmed());
            return c;
        };
        connect(test, &QPushButton::clicked, this, [this, id, typed, result] {
            result->setText("Testing...");
            QPointer<QLabel> r(result);
            ctx_.sources->test(id, typed(), [r](bool ok, const QString& msg) {
                if (r) r->setText(QString("<span style='color:%1'>%2</span>").arg(ok ? "#50c050" : "#e05050", msg.toHtmlEscaped()));
            });
        });
        connect(save, &QPushButton::clicked, this, [this, id, edits, result] {
            bool ok = true;
            for (const auto& [f, e] : edits)
                if (!e->text().trimmed().isEmpty() || (!f.secret && f.optional)) ok = ctx_.sources->set_credential(id, f.key, e->text()) && ok;
            if (!ctx_.sources->enabled(id)) ctx_.sources->set_enabled(id, true);
            result->setText(ok ? "Saved. Close this window to fill the gap; other charts use it from their next refresh."
                               : "Could not save to Credential Manager.");
            refresh_list();
            QTimer::singleShot(1500, this, [this, id] {
                if (current_ == id) show_source(id);
            });
        });
        connect(remove, &QPushButton::clicked, this, [this, id, edits] {
            if (QMessageBox::question(this, "Remove key",
                                      "Remove the saved key for " + ctx_.sources->find(id)->info().name + " from Credential Manager?") !=
                QMessageBox::Yes)
                return;
            for (const auto& [f, e] : edits) ctx_.sources->set_credential(id, f.key, QString());
            refresh_list();
            QTimer::singleShot(0, this, [this, id] { show_source(id); });
        });
        lay->addWidget(box);
    }
    lay->addStretch(1);
}

}  // namespace swa::ui
