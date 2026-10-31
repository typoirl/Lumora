// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QWidget>

class QButtonGroup;
class QCheckBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QTableWidget;

namespace lumora {

class AppContext;

// Setup → Session: this station's device mode (primary, backup, client, monitor), the sessions
// on the network and the stations in this one, who's logged in, and the show's logins.
class SessionView : public QWidget {
    Q_OBJECT
public:
    explicit SessionView(AppContext *ctx, QWidget *parent = nullptr);

private:
    void refresh();
    void refreshUsers();
    void askLogin(const QString &why = QString());
    void connectSelected();
    AppContext *m_ctx;
    QButtonGroup *m_modes = nullptr;
    QLineEdit *m_station = nullptr, *m_sessionName = nullptr, *m_host = nullptr;
    QSpinBox *m_port = nullptr, *m_hostPort = nullptr;
    QCheckBox *m_hosting = nullptr;
    QLabel *m_state = nullptr, *m_modeHelp = nullptr, *m_login = nullptr, *m_usersNote = nullptr;
    QWidget *m_primaryBox = nullptr, *m_connectBox = nullptr;
    QTableWidget *m_found = nullptr, *m_stations = nullptr, *m_users = nullptr;
    QPushButton *m_loginButton = nullptr, *m_logoutButton = nullptr, *m_disconnect = nullptr;
    QPushButton *m_addUser = nullptr, *m_removeUser = nullptr;
    bool m_newUserRow = false;     // a blank line waiting for a new user's name
    bool m_usersEditable = false;
    bool m_fillingUsers = false;
    bool m_updating = false;
    QString m_usersShown;   // what the users table shows (it's rebuilt only when that changes)
};

// The station's session settings, kept on this computer: restored at start (a client or monitor
// connects to the primary it had last time) and saved as they change.
void restoreSession(AppContext *ctx);

} // namespace lumora
