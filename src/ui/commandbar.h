// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QWidget>

class QLabel;
class QLineEdit;

namespace lumora {

class AppContext;

// Command line with history (Up/Down), keyword completion and a feedback line.
class CommandBar : public QWidget {
    Q_OBJECT
public:
    explicit CommandBar(AppContext *ctx, QWidget *parent = nullptr);
    void showMessage(const QString &text, bool error = false);
    bool labelDialog(const QString &line);   // "Label" + Enter with no name: ask for one
    void focusInput();
    // A key from the virtual keypad: keyword, digit, ".", "+", "-", "Back", "Enter" or "Clear".
    void pressKey(const QString &key);
    bool isActiveBar() const;   // the screen in front owns the keys
    // Buttons at the right end, just before the logged-in user (Keypad, Shortcuts).
    void addTrailingWidget(QWidget *w);

protected:
    bool eventFilter(QObject *obj, QEvent *ev) override;

private:
    void execute();
    AppContext *m_ctx = nullptr;
    QLineEdit *m_input = nullptr;
    QLabel *m_feedback = nullptr;
    QLabel *m_user = nullptr;   // who's logged in, colored by how the network link is doing
    void refreshUser();
    int m_historyPos = -1;
    int m_trailing = 0;   // where the next trailing button goes in the layout
};

} // namespace lumora
