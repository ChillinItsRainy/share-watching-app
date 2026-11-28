// SPDX-License-Identifier: Apache-2.0
// swa_ui: in-app indicator script editor (design §13.7).
#pragma once

#include <QPlainTextEdit>
#include <QRegularExpression>
#include <QSyntaxHighlighter>
#include <QWidget>

#include "scripting/scripting.hpp"
#include "ui/app_context.hpp"

class QTabWidget;
class QListWidget;
class QLineEdit;
class QLabel;
class QCheckBox;

namespace swa::ui {

class CppHighlighter : public QSyntaxHighlighter {
public:
    explicit CppHighlighter(QTextDocument* doc, bool dark);

protected:
    void highlightBlock(const QString& text) override;

private:
    struct Rule {
        QRegularExpression re;
        QTextCharFormat fmt;
    };
    QVector<Rule> rules_;
    QTextCharFormat comment_;
    QRegularExpression ml_start_{"/\\*"}, ml_end_{"\\*/"};
};

class CodeEditor : public QPlainTextEdit {
    Q_OBJECT
public:
    explicit CodeEditor(QWidget* parent = nullptr);
    int gutter_width() const;
    void paint_gutter(QPaintEvent* e);
    void set_problems(const QVector<scripting::Problem>& problems, const QString& file_suffix);
    void goto_line(int line, int col);
    QString path;
    QString script_id;
    bool read_only_builtin{false};

protected:
    void resizeEvent(QResizeEvent* e) override;
    void keyPressEvent(QKeyEvent* e) override;

private:
    void update_extra();
    QWidget* gutter_;
    QList<QTextEdit::ExtraSelection> problem_marks_;
};

class ScriptEditor : public QWidget {
    Q_OBJECT
public:
    ScriptEditor(AppContext& ctx, QWidget* parent = nullptr);
    void open_script(const QString& script_id);
    void build_finished(const scripting::BuildResult& r);
    void build_output(const QString& id, const QString& text);

private:
    CodeEditor* current() const;
    void save();
    void build();
    void duplicate();
    void new_indicator();
    void find_next(bool backwards);
    void replace_one();
    AppContext& ctx_;
    QTabWidget* tabs_;
    QListWidget* problems_;
    QPlainTextEdit* log_;
    QLineEdit* find_;
    QLineEdit* replace_;
    QWidget* find_bar_;
    QLabel* status_;
    QCheckBox* build_on_save_;
};

}  // namespace swa::ui
