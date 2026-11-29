// SPDX-License-Identifier: Apache-2.0
// swa_ui dialogs.
#pragma once

#include <QDialog>
#include <QJsonObject>
#include <QTimer>

#include <optional>

#include <trading/chart/chart.hpp>

#include "base/types.hpp"
#include "chart/chart_types.hpp"
#include "store/stores.hpp"
#include "ui/app_context.hpp"

class QLineEdit;
class QTableWidget;
class QComboBox;
class QLabel;
class QListWidget;
class QPlainTextEdit;
class QDoubleSpinBox;
class QSpinBox;
class QCheckBox;
class QDateTimeEdit;
class QVBoxLayout;
class QTabWidget;
class QFormLayout;
class QPushButton;

namespace swa::ui {

// Search with wildcards (* ?) on symbol and description, plus type and exchange filters.
class SymbolSearchDialog : public QDialog {
    Q_OBJECT
public:
    SymbolSearchDialog(AppContext& ctx, QWidget* parent = nullptr, const QString& initial = {});
    std::optional<Instrument> selected() const { return selected_; }

private:
    void run_search();
    void show_results(const QVector<Instrument>& r, bool final);
    void update_preview();
    AppContext& ctx_;
    QLineEdit* query_;
    QComboBox* type_;
    QLineEdit* exchange_;
    QTableWidget* table_;
    QLabel* preview_;
    QLabel* status_;
    QTimer debounce_;
    QVector<Instrument> results_;
    std::optional<Instrument> selected_;
    int generation_{0};
};

class IndicatorCatalogDialog : public QDialog {
    Q_OBJECT
public:
    IndicatorCatalogDialog(AppContext& ctx, QWidget* parent = nullptr);
    QString selected() const { return selected_; }

private:
    void refresh();
    AppContext& ctx_;
    QLineEdit* filter_;
    QTableWidget* table_;
    QString selected_;
};

class NewIndicatorDialog : public QDialog {
    Q_OBJECT
public:
    explicit NewIndicatorDialog(QWidget* parent = nullptr);
    QString name() const;
    QString template_name() const;

private:
    QLineEdit* name_;
    QComboBox* tpl_;
};

// Inputs / Style / Visibility for an indicator layer, generated from the NTF input schema.
class LayerSettingsDialog : public QDialog {
    Q_OBJECT
public:
    // Like commercial apps' indicator settings: every change is previewed on the chart (applied());
    // OK keeps the result, Cancel or closing the window restores the settings it opened with.
    // `saved_default` is the user's saved default for this script ({inputs, style}), if any.
    LayerSettingsDialog(const chart::LayerState& layer, const trading::chart::StudyDescriptor* desc,
                        const QJsonObject& saved_default = {}, QWidget* parent = nullptr);
    chart::LayerState layer() const { return layer_; }

Q_SIGNALS:
    void applied(swa::chart::LayerState layer);  // preview, debounced 300 ms
    // Defaults menu: store {inputs, style} as the default for new instances of this script, or
    // remove the stored default (an empty object).
    void save_default(QJsonObject defaults);

private:
    void build_inputs(QFormLayout* form);
    void build_style(QFormLayout* form);
    void collect();
    // Sets every input and style control from inputs/style (empty = the script's defaults).
    void load_values(const QJsonObject& inputs, const QJsonObject& style);
    chart::LayerState layer_;
    const trading::chart::StudyDescriptor* desc_;
    QJsonObject saved_default_;
    QHash<QString, QWidget*> input_widgets_;
    QHash<QString, QString> input_types_;
    struct StyleRow {
        QCheckBox* visible;
        QPushButton* colour;
        QDoubleSpinBox* width;
    };
    QHash<QString, StyleRow> style_rows_;  // by plot id
    QLabel* error_{nullptr};
    QTimer debounce_;
    QJsonObject style_;
};

class ChartConfigDialog : public QDialog {
    Q_OBJECT
public:
    ChartConfigDialog(const chart::ChartConfig& c, SessionMode session, AdjustMode adjust, bool intraday, QWidget* parent = nullptr);
    chart::ChartConfig config() const;
    SessionMode session() const;
    AdjustMode adjust() const;

private:
    QComboBox* type_;
    QDoubleSpinBox* renko_box_;
    QSpinBox* renko_atr_;
    QCheckBox* renko_hl_;
    QDoubleSpinBox* kagi_pct_;
    QDoubleSpinBox* kagi_amount_;
    QCheckBox* ind_on_chart_;
    QComboBox* source_;
    QComboBox* session_;
    QComboBox* adjust_;
    QCheckBox* last_line_;
    QCheckBox* prev_close_;
    QHash<QString, QPushButton*> colours_;
    chart::ChartConfig base_;
};

struct PlotChoice {
    QString layer, layer_name;
    quint64 plot{0};
    QString title;
};

// A line a Fill item can use: a plotted line or a level of an indicator item.
struct FillLineChoice {
    QString item;
    quint64 plot{0};
    QString label;  // e.g. "RSI 14 close: RSI Upper Band (level)"
    int pane{0};
};

// Fill between a centre line and an outlier line: `above` where the outlier is above the centre,
// `below` where it is below. Both lines must be in the same pane.
class FillDialog : public QDialog {
    Q_OBJECT
public:
    FillDialog(const QVector<FillLineChoice>& lines, const QJsonObject& fill, const QString& name, QWidget* parent = nullptr);
    QJsonObject fill() const;
    QString name() const;

private:
    void validate();
    QVector<FillLineChoice> lines_;
    QLineEdit* name_;
    QComboBox* centre_;
    QComboBox* outlier_;
    QPushButton* above_;
    QPushButton* below_;
    QLabel* error_;
    QPushButton* ok_;
};

class TriggerRuleDialog : public QDialog {
    Q_OBJECT
public:
    TriggerRuleDialog(const chart::TriggerRule& r, const QVector<PlotChoice>& plots,
                      const QVector<QPair<QString, QString>>& alert_sources,  // (layer|key, label)
                      QWidget* parent = nullptr);
    chart::TriggerRule rule() const;
    QString name() const;

private:
    QWidget* operand_editor(const chart::Operand& o, QComboBox*& kind, QComboBox*& choice, QDoubleSpinBox*& value);
    chart::Operand read_operand(QComboBox* kind, QComboBox* choice, QDoubleSpinBox* value) const;
    QVector<PlotChoice> plots_;
    QComboBox *source_, *alert_, *a_kind_, *a_choice_, *b_kind_, *b_choice_, *b2_kind_, *b2_choice_, *op_, *freq_, *marker_, *pos_;
    QDoubleSpinBox *a_value_, *b_value_, *b2_value_;
    QCheckBox *background_, *label_, *notify_, *sound_;
    QLineEdit *message_, *name_;
    QPushButton* colour_;
    QColor color_;
};

// A drawing's settings in tabs, each with its own fields: Style (colour, width, line style, fill),
// Text (Text tool), Levels (Fibonacci: one field per level), Coordinates (date/time and price of
// each point) and Visibility (intervals, lock).
class DrawingStyleDialog : public QDialog {
    Q_OBJECT
public:
    DrawingStyleDialog(const chart::Drawing& d, QWidget* parent = nullptr);
    chart::Drawing drawing() const;

private:
    void add_level_row(const chart::FibLevel& level);
    void renumber_levels();
    chart::Drawing d_;
    QPushButton* color_{nullptr};
    QPushButton* fill_{nullptr};
    QDoubleSpinBox* width_{nullptr};
    QComboBox* style_{nullptr};
    QLineEdit* text_{nullptr};
    QSpinBox* font_{nullptr};
    QCheckBox* locked_{nullptr};
    QComboBox* show_on_{nullptr};
    QVBoxLayout* levels_box_{nullptr};
    struct LevelRow {
        QWidget* row;
        QLabel* label;
        QDoubleSpinBox* value;
        QPushButton* colour;
        QCheckBox* fill;
    };
    QVector<LevelRow> levels_;
    QCheckBox* fib_fill_{nullptr};
    QSpinBox* fib_opacity_{nullptr};
    QVector<QDateTimeEdit*> times_;    // one per point (null where the tool ignores time)
    QVector<QDoubleSpinBox*> prices_;  // one per point (null where the tool ignores price)
};

class ApiKeyDialog : public QDialog {
    Q_OBJECT
public:
    explicit ApiKeyDialog(QWidget* parent = nullptr);
    QString key() const;

private:
    QLineEdit* key_;
};

// Tools > Data sources: the free sources that fill intraday gaps, what each needs and its keys.
class DataSourcesDialog : public QDialog {
    Q_OBJECT
public:
    // `context`: why it opened (e.g. a chart's gap), shown above the list.
    DataSourcesDialog(AppContext& ctx, const QString& focus_id = {}, QWidget* parent = nullptr, const QString& context = {});
    void select(const QString& id);
    QString selected() const;
    QString detail_text() const;  // tests

private:
    void refresh_list();
    void show_source(const QString& id);
    AppContext& ctx_;
    class QListWidget* list_;
    QWidget* detail_;
    QString current_;
};

class SettingsDialog : public QDialog {
    Q_OBJECT
public:
    SettingsDialog(AppContext& ctx, QWidget* parent = nullptr);
    void save();

private:
    AppContext& ctx_;
    QComboBox* base_;
    QComboBox* theme_;
    QCheckBox* demo_;
    QDoubleSpinBox* reserve_;
    QSpinBox* slots_;
    QSpinBox* poll_;
    QLineEdit* cmake_;
    QLineEdit* ninja_;
    QLineEdit* cxx_;
    QCheckBox* build_on_save_;
    QSpinBox* stale_;
    QLabel* storage_;
};

class DataBrowserDialog : public QDialog {
    Q_OBJECT
public:
    DataBrowserDialog(AppContext& ctx, QWidget* parent = nullptr);

private:
    void run();
    AppContext& ctx_;
    QComboBox* query_;
    QLineEdit* symbol_;
    QLineEdit* from_;
    QLineEdit* to_;
    QComboBox* interval_;
    QPlainTextEdit* out_;
    QTableWidget* usage_;
};

// Add or edit a portfolio transaction. Only the fields that apply to the type are shown:
//   buy / sell        Symbol*, Units*, Price per unit* or Total price*, Transaction currency*, fee, date
//   income / expense  Amount*, Transaction currency*, optional symbol (e.g. the share paying a dividend)
//   deposit / withdraw Amount*, Transaction currency*
// Required fields have red labels ending in " *". Name, ticker, ISIN, exchange and instrument
// currency come from the chosen symbol and are shown as text. The transaction currency is the
// currency of the price, the total and the fee; units, price per unit and total price complete
// each other (units x price = total).
class TransactionDialog : public QDialog {
    Q_OBJECT
public:
    TransactionDialog(AppContext& ctx, const store::TxnRow& initial, QWidget* parent = nullptr);
    store::TxnRow transaction() const { return t_; }
    std::function<QString()> base_currency_fn;
    // For tests: the label shown for a field ("" when its row is hidden) and whether it is marked required.
    QString row_label(QWidget* field) const;
    bool row_visible(QWidget* field) const;

private:
    void search(const QString& text, bool description);
    void pick(const Instrument& in);
    void show_instrument(const QString& name, const QString& ticker, const QString& isin, const QString& exchange, const QString& ccy);
    void units_or_price_changed(bool price_edited);
    void type_changed();
    void update_derived();
    void refresh_fx();
    void set_required(QWidget* field, bool required);
    void accept_if_valid();
    AppContext& ctx_;
    store::TxnRow t_;
    QComboBox* type_;
    QComboBox* subtype_;
    QLineEdit* symbol_;
    QLineEdit* description_;  // search by name
    QListWidget* results_;
    QLabel* name_;            // from the symbol
    QLabel* ticker_;
    QLabel* isin_;
    QLabel* exchange_;
    QLabel* currency_;        // instrument currency
    QLineEdit* security_id_;
    QComboBox* security_type_;
    QDateTimeEdit* date_;
    QDoubleSpinBox* units_;
    QDoubleSpinBox* price_;
    QDoubleSpinBox* total_;
    QComboBox* txn_currency_;
    QDoubleSpinBox* fee_;
    QLabel* cost_;            // total with fees (buy) or after fees (sell)
    QDoubleSpinBox* amount_;
    QLineEdit* fx_;
    QLineEdit* notes_;
    QLabel* error_;
    QVector<Instrument> found_;
    QTimer debounce_;
    bool desc_mode_{false};
    bool syncing_{false};
    bool total_led_{false};   // the user typed the total last: units then give the price
    bool fx_auto_{true};      // the FX rate was filled in, not typed
    InstrumentId instrument_{0};
    QString instrument_ccy_;
    QFormLayout* form_{nullptr};
    QHash<QWidget*, QString> label_text_;
    QHash<QWidget*, bool> required_;
};

class PortfolioSettingsDialog : public QDialog {
    Q_OBJECT
public:
    PortfolioSettingsDialog(const store::PortfolioRow& p, QWidget* parent = nullptr);
    store::PortfolioRow portfolio() const;

private:
    store::PortfolioRow p_;
    QLineEdit* name_;
    QComboBox* base_;
    QComboBox* method_;
    QCheckBox* fees_;
    QCheckBox* closed_;
    QCheckBox* short_;
};

// Trust gate confirmation (NTF §14.5): path, SHA-256 and the self-declared name.
bool confirm_plugin_trust(QWidget* parent, const QString& path, const QString& sha256, const QString& name);

QStringList currency_list();
QPushButton* colour_button(const QColor& c, QWidget* parent);
QColor button_colour(QPushButton* b);

}  // namespace swa::ui
