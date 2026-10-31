// SPDX-License-Identifier: GPL-3.0-or-later
#include "sessionview.h"

#include "appcontext.h"
#include "theme.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QToolButton>
#include <QScrollArea>
#include <QSettings>
#include <QSpinBox>
#include <QStyledItemDelegate>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

namespace lumora {

namespace {
QLabel *heading(const QString &t, QWidget *parent)
{
    auto *l = new QLabel(t, parent);
    l->setProperty("role", "title");
    return l;
}

QLabel *note(const QString &t, QWidget *parent)
{
    auto *l = new QLabel(t, parent);
    l->setProperty("role", "muted");
    l->setWordWrap(true);
    return l;
}

QTableWidget *table(const QStringList &columns, QWidget *parent)
{
    auto *t = new QTableWidget(parent);
    t->setColumnCount(int(columns.size()));
    t->setHorizontalHeaderLabels(columns);
    t->verticalHeader()->hide();
    t->verticalHeader()->setDefaultSectionSize(30);
    t->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    t->horizontalHeader()->setStretchLastSection(true);
    t->setSelectionBehavior(QAbstractItemView::SelectRows);
    t->setSelectionMode(QAbstractItemView::SingleSelection);
    t->setEditTriggers(QAbstractItemView::NoEditTriggers);
    t->setShowGrid(false);
    return t;
}

QString modeLabel(Session::Mode m)
{
    switch (m) {
    case Session::Mode::Primary: return QObject::tr("Primary");
    case Session::Mode::Backup: return QObject::tr("Backup");
    case Session::Mode::Client: return QObject::tr("Client");
    case Session::Mode::Monitor: return QObject::tr("Monitor");
    }
    return QString();
}

QString modeHelp(Session::Mode m)
{
    switch (m) {
    case Session::Mode::Primary:
        return QObject::tr("Runs the show and sends DMX, as Lumora does on its own. Host on the network to let other stations join.");
    case Session::Mode::Backup:
        return QObject::tr("Follows the primary without sending DMX. If the primary stops answering, the backup takes over: "
                           "its output comes on and playback carries on.");
    case Session::Mode::Client:
        return QObject::tr("Works on the primary's show, live, with a programmer and selection of its own. Sends no DMX; "
                           "its playback keys and faders work the primary's playbacks.");
    case Session::Mode::Monitor:
        return QObject::tr("Shows everything as it runs and changes nothing.");
    }
    return QString();
}

// The password column: typed hidden, starting empty (empty: no password).
class PasswordDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QWidget *createEditor(QWidget *parent, const QStyleOptionViewItem &, const QModelIndex &) const override
    {
        auto *e = new QLineEdit(parent);
        e->setEchoMode(QLineEdit::Password);
        e->setPlaceholderText(QObject::tr("New password"));
        return e;
    }
    void setEditorData(QWidget *, const QModelIndex &) const override {}
    void setModelData(QWidget *editor, QAbstractItemModel *model, const QModelIndex &index) const override
    {
        const QString pw = static_cast<QLineEdit *>(editor)->text();
        // Shown as set or none; the password itself goes along as the edit (read once, then gone).
        model->setData(index, pw.isEmpty() ? QObject::tr("none") : QObject::tr("set"), Qt::DisplayRole);
        model->setData(index, pw, Qt::UserRole + 1);
    }
};

QTableWidgetItem *cell(const QString &text)
{
    return new QTableWidgetItem(text);
}

void saveSession(AppContext *ctx)
{
    QSettings st;
    Session *s = ctx->session;
    st.setValue("session/mode", Session::modeName(s->mode()));
    st.setValue("session/station", s->stationName());
    st.setValue("session/name", s->sessionName());
    st.setValue("session/port", int(s->port()));
    st.setValue("session/hosting", s->hosting());
    st.setValue("session/host", s->targetHost());
    st.setValue("session/hostPort", int(s->targetPort()));
    st.setValue("session/user", s->user());
    st.setValue("session/key", s->userKey());
}
} // namespace

void restoreSession(AppContext *ctx)
{
    QSettings st;
    Session *s = ctx->session;
    if (const QString name = st.value("session/station").toString(); !name.isEmpty())
        s->setStationName(name);
    if (const QString name = st.value("session/name").toString(); !name.isEmpty())
        s->setSessionName(name);
    s->setPort(quint16(st.value("session/port", Session::kDefaultPort).toInt()));
    s->setHosting(st.value("session/hosting", false).toBool());
    s->setTarget(st.value("session/host").toString(), quint16(st.value("session/hostPort", Session::kDefaultPort).toInt()));
    const Session::Mode mode = Session::modeFromName(st.value("session/mode", "primary").toString());
    const QString user = st.value("session/user").toString();
    const QString key = st.value("session/key").toString();
    s->setMode(mode);
    if (!user.isEmpty() && !key.isEmpty())
        s->loginWithKey(user, key);   // here (a primary), or with the primary once connected
    // A client, monitor or backup goes back to the primary it had; a primary hosts if it did.
    s->start();
    QObject::connect(s, &Session::changed, ctx, [ctx]() { saveSession(ctx); });
    QObject::connect(s, &Session::loginChanged, ctx, [ctx]() { saveSession(ctx); });
}

SessionView::SessionView(AppContext *ctx, QWidget *parent) : QWidget(parent), m_ctx(ctx)
{
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    outer->addWidget(scroll);
    auto *page = new QWidget(scroll);
    scroll->setWidget(page);
    auto *v = new QVBoxLayout(page);
    v->setContentsMargins(10, 8, 10, 10);
    v->setSpacing(8);
    Session *s = ctx->session;

    // ---- This station ----
    auto *head = new QHBoxLayout;
    head->addWidget(heading(tr("Device mode"), page));
    head->addSpacing(12);
    m_modes = new QButtonGroup(this);
    for (Session::Mode m : {Session::Mode::Primary, Session::Mode::Backup, Session::Mode::Client, Session::Mode::Monitor}) {
        // A segmented row: the mode this station is in is lit.
        auto *b = new QToolButton(page);
        b->setText(modeLabel(m));
        b->setCheckable(true);
        b->setMinimumSize(96, 32);
        b->setStyleSheet(QStringLiteral("QToolButton { background: %1; border: 1px solid %2; border-radius: 6px; color: %3; padding: 4px 14px; }"
                                        "QToolButton:hover { color: %4; border-color: %3; }"
                                        "QToolButton:checked { background: %5; border-color: %5; color: #14110c; font-weight: 600; }")
                             .arg(theme::raised.name(), theme::line.name(), theme::muted.name(), theme::text.name(),
                                  theme::programmer.name()));
        m_modes->addButton(b, int(m));
        head->addWidget(b);
    }
    m_modes->setExclusive(true);
    head->addStretch(1);
    v->addLayout(head);
    m_modeHelp = note(QString(), page);
    v->addWidget(m_modeHelp);

    auto *stationRow = new QHBoxLayout;
    stationRow->addWidget(new QLabel(tr("Station name"), page));
    m_station = new QLineEdit(page);
    m_station->setMaximumWidth(220);
    m_station->setToolTip(tr("What the other stations list this device as"));
    stationRow->addWidget(m_station);
    stationRow->addSpacing(16);
    m_state = new QLabel(page);
    m_state->setWordWrap(true);
    stationRow->addWidget(m_state, 1);
    v->addLayout(stationRow);

    // ---- Primary: hosting ----
    m_primaryBox = new QWidget(page);
    auto *pb = new QHBoxLayout(m_primaryBox);
    pb->setContentsMargins(0, 4, 0, 0);
    m_hosting = new QCheckBox(tr("Host on the network"), m_primaryBox);
    m_hosting->setToolTip(tr("Let backups, clients and monitors join this show over the network"));
    pb->addWidget(m_hosting);
    pb->addSpacing(12);
    pb->addWidget(new QLabel(tr("Network name"), m_primaryBox));
    m_sessionName = new QLineEdit(m_primaryBox);
    m_sessionName->setMaximumWidth(200);
    pb->addWidget(m_sessionName);
    pb->addWidget(new QLabel(tr("Port"), m_primaryBox));
    m_port = new QSpinBox(m_primaryBox);
    m_port->setRange(1024, 65535);
    pb->addWidget(m_port);
    pb->addStretch(1);
    v->addWidget(m_primaryBox);

    // ---- Backup, client, monitor: connecting ----
    m_connectBox = new QWidget(page);
    auto *cb = new QVBoxLayout(m_connectBox);
    cb->setContentsMargins(0, 4, 0, 0);
    cb->setSpacing(6);
    cb->addWidget(heading(tr("Found on the network"), m_connectBox));
    m_found = table({tr("Name"), tr("Primary"), tr("Address"), tr("Version")}, m_connectBox);
    m_found->setMinimumHeight(110);
    m_found->setColumnWidth(0, 180);
    m_found->setColumnWidth(1, 180);
    m_found->setColumnWidth(2, 170);
    cb->addWidget(m_found);
    auto *addrRow = new QHBoxLayout;
    addrRow->addWidget(new QLabel(tr("Or the primary's address"), m_connectBox));
    m_host = new QLineEdit(m_connectBox);
    m_host->setPlaceholderText(tr("192.168.1.10"));
    m_host->setMaximumWidth(200);
    addrRow->addWidget(m_host);
    addrRow->addWidget(new QLabel(tr("Port"), m_connectBox));
    m_hostPort = new QSpinBox(m_connectBox);
    m_hostPort->setRange(1024, 65535);
    addrRow->addWidget(m_hostPort);
    auto *connectButton = new QPushButton(tr("Connect"), m_connectBox);
    connectButton->setProperty("role", "primary");
    addrRow->addWidget(connectButton);
    m_disconnect = new QPushButton(tr("Disconnect"), m_connectBox);
    addrRow->addWidget(m_disconnect);
    addrRow->addStretch(1);
    cb->addLayout(addrRow);
    v->addWidget(m_connectBox);

    // ---- Login ----
    auto *loginRow = new QHBoxLayout;
    loginRow->addWidget(heading(tr("Login"), page));
    loginRow->addSpacing(12);
    m_login = new QLabel(page);
    loginRow->addWidget(m_login);
    m_loginButton = new QPushButton(tr("Log in…"), page);
    m_logoutButton = new QPushButton(tr("Log out"), page);
    loginRow->addWidget(m_loginButton);
    loginRow->addWidget(m_logoutButton);
    loginRow->addStretch(1);
    v->addLayout(loginRow);

    // ---- Stations ----
    v->addWidget(heading(tr("Stations on the network"), page));
    m_stations = table({tr("Station"), tr("Mode"), tr("User"), tr("Rights"), tr("Address")}, page);
    m_stations->setMinimumHeight(120);
    m_stations->setColumnWidth(0, 180);
    m_stations->setColumnWidth(1, 110);
    m_stations->setColumnWidth(2, 140);
    m_stations->setColumnWidth(3, 110);
    v->addWidget(m_stations);

    // ---- Users ----
    auto *usersHead = new QHBoxLayout;
    usersHead->addWidget(heading(tr("Users"), page));
    usersHead->addStretch(1);
    m_addUser = new QPushButton(tr("Add user"), page);
    m_removeUser = new QPushButton(tr("Remove"), page);
    usersHead->addWidget(m_removeUser);
    usersHead->addWidget(m_addUser);
    v->addLayout(usersHead);
    m_users = table({tr("Name"), tr("Rights"), tr("Password")}, page);
    m_users->setMinimumHeight(140);
    m_users->setColumnWidth(0, 200);
    m_users->setColumnWidth(1, 160);
    m_users->setItemDelegateForColumn(2, new PasswordDelegate(m_users));
    v->addWidget(m_users);
    m_usersNote = note(QString(), page);
    v->addWidget(m_usersNote);
    v->addWidget(note(tr("Rights, each with everything below it: Admin (the logins), Setup (patch, show settings, parking), "
                         "Program (the programmer; storing and editing groups, presets, cues, effects, macros, plots), "
                         "Playback (keys, faders, masters), View (looking only). A new show logs in as admin, password admin."),
                      page));
    v->addStretch(1);

    // ---- Wiring ----
    connect(m_modes, &QButtonGroup::idClicked, this, [this](int id) {
        if (m_updating)
            return;
        const auto mode = Session::Mode(id);
        if (mode == m_ctx->session->mode())
            return;
        if (m_ctx->session->connected() || m_ctx->session->hosting())
            if (QMessageBox::question(this, tr("Device mode"), tr("Switching to %1 leaves the network. Go on?").arg(modeLabel(mode)))
                != QMessageBox::Yes) {
                refresh();
                return;
            }
        m_ctx->session->setMode(mode);
    });
    connect(m_station, &QLineEdit::editingFinished, this, [this]() { m_ctx->session->setStationName(m_station->text()); });
    connect(m_sessionName, &QLineEdit::editingFinished, this, [this]() { m_ctx->session->setSessionName(m_sessionName->text()); });
    connect(m_port, &QSpinBox::editingFinished, this, [this]() {
        m_ctx->session->setPort(quint16(m_port->value()));
        if (m_ctx->session->hosting()) {   // again, on the new port
            m_ctx->session->setHosting(false);
            m_ctx->session->setHosting(true);
        }
    });
    connect(m_hosting, &QCheckBox::toggled, this, [this](bool on) {
        if (!m_updating)
            m_ctx->session->setHosting(on);
    });
    connect(connectButton, &QPushButton::clicked, this, [this]() {
        if (!m_host->text().trimmed().isEmpty())
            m_ctx->session->connectTo(m_host->text().trimmed(), quint16(m_hostPort->value()));
        else
            connectSelected();
    });
    connect(m_found, &QTableWidget::cellDoubleClicked, this, [this](int, int) { connectSelected(); });
    connect(m_disconnect, &QPushButton::clicked, this, [this]() {
        m_ctx->session->stop();
        m_ctx->session->setTarget(QString());
        m_ctx->session->start();
        refresh();
    });
    connect(m_loginButton, &QPushButton::clicked, this, [this]() { askLogin(); });
    connect(m_logoutButton, &QPushButton::clicked, this, [this]() { m_ctx->session->logout(); });
    connect(s, &Session::changed, this, &SessionView::refresh);
    connect(s, &Session::loginChanged, this, &SessionView::refresh);
    connect(s, &Session::loginNeeded, this, [this]() {
        // Asked after this turn of events: a login already on its way (from a macro, or saved)
        // needs no question.
        QTimer::singleShot(0, this, [this]() {
            Session *se = m_ctx->session;
            if (se->loggedIn() || se->loginPending() || !se->connected())
                return;
            if (isVisible())
                askLogin(tr("Connected to %1: log in").arg(se->primaryName()));
            else
                emit m_ctx->status(tr("Connected to %1: log in (Setup → Network)").arg(se->primaryName()));
        });
    });
    connect(s, &Session::loginFailed, this, [this](const QString &why) { emit m_ctx->status(why); });
    connect(ctx->show, &Show::changed, this, [this](Show::Parts p) {
        if (p & Show::SettingsPart)
            refreshUsers();
    });

    auto selectedUser = [this]() -> QString {
        const int r = m_users->currentRow();
        return r >= 0 && m_users->item(r, 0) ? m_users->item(r, 0)->text() : QString();
    };
    // Add user: a blank line at the end of the list; typing its name makes the user (Program
    // rights, no password). Right-click a name or a password to change it.
    connect(m_addUser, &QPushButton::clicked, this, [this]() {
        m_newUserRow = true;
        m_usersShown.clear();
        refreshUsers();
        if (QTableWidgetItem *it = m_users->item(m_users->rowCount() - 1, 0)) {
            m_users->setCurrentItem(it);
            m_users->editItem(it);
        }
    });
    m_users->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_users, &QTableWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
        QTableWidgetItem *it = m_users->itemAt(pos);
        if (!it || !m_usersEditable || it->column() == 1)
            return;
        m_users->setCurrentItem(it);
        m_users->editItem(it);
    });
    connect(m_users, &QTableWidget::itemChanged, this, [this](QTableWidgetItem *it) {
        if (m_fillingUsers)
            return;
        const int column = it->column();
        const QString was = it->data(Qt::UserRole).toString();   // the user's name before ("" on the new line)
        if (column == 2 && (was.isEmpty() || !it->data(Qt::UserRole + 1).isValid()))
            return;   // the shown "set" or "none"; the password comes next
        const QString text = column == 0 ? it->text().trimmed() : it->data(Qt::UserRole + 1).toString();
        if (column != 0 && column != 2)
            return;
        // After this signal: the table is rebuilt once the users change.
        QTimer::singleShot(0, this, [this, column, was, text]() {
            QVector<User> users = showUsers(*m_ctx->show);
            Session *se = m_ctx->session;
            if (column == 0) {
                const bool same = !was.isEmpty() && text.compare(was, Qt::CaseInsensitive) == 0;
                if (text.isEmpty() || (!same && findUser(users, text))) {
                    if (!text.isEmpty())
                        emit m_ctx->status(tr("There's a user %1 already").arg(text));
                    if (was.isEmpty())
                        m_newUserRow = false;
                } else if (was.isEmpty()) {
                    User u;
                    u.name = text;
                    u.rights = Rights::Program;
                    u.setPassword(QString());
                    users << u;
                    m_newUserRow = false;
                    setShowUsers(*m_ctx->show, users);
                } else {
                    const bool me = was.compare(se->user(), Qt::CaseInsensitive) == 0;
                    for (User &u : users)
                        if (u.name.compare(was, Qt::CaseInsensitive) == 0)
                            u.name = text;
                    setShowUsers(*m_ctx->show, users);
                    if (me)
                        se->loginWithKey(text, se->userKey());   // still logged in, under the new name
                }
            } else {
                for (User &u : users)
                    if (u.name.compare(was, Qt::CaseInsensitive) == 0)
                        u.setPassword(text);
                setShowUsers(*m_ctx->show, users);
                if (was.compare(se->user(), Qt::CaseInsensitive) == 0)
                    se->login(was, text);   // stays logged in, with the new key remembered
            }
            m_usersShown.clear();
            refreshUsers();
        });
    });
    connect(m_removeUser, &QPushButton::clicked, this, [this, selectedUser]() {
        const QString name = selectedUser();
        if (name.isEmpty())
            return;
        QVector<User> users = showUsers(*m_ctx->show);
        int admins = 0;
        for (const User &u : users)
            admins += u.rights == Rights::Admin ? 1 : 0;
        const User *u = findUser(users, name);
        if (u && u->rights == Rights::Admin && admins <= 1) {
            emit m_ctx->status(tr("The show needs an Admin: %1 stays").arg(name));
            return;
        }
        if (name.compare(m_ctx->session->user(), Qt::CaseInsensitive) == 0) {
            emit m_ctx->status(tr("%1 is logged in here: log in as another user first").arg(name));
            return;
        }
        users.erase(std::remove_if(users.begin(), users.end(), [&](const User &x) { return x.name.compare(name, Qt::CaseInsensitive) == 0; }),
                    users.end());
        setShowUsers(*m_ctx->show, users);
    });

    refresh();
}

void SessionView::connectSelected()
{
    const int r = m_found->currentRow();
    const QVector<Session::Found> found = m_ctx->session->found();
    if (r < 0 || r >= found.size()) {
        emit m_ctx->status(tr("Pick one, or type the primary's address"));
        return;
    }
    m_ctx->session->setSessionName(found[r].session);
    m_ctx->session->connectTo(found[r].address, found[r].port);
}

void SessionView::askLogin(const QString &why)
{
    QDialog d(this);
    d.setWindowTitle(tr("Log in"));
    auto *form = new QFormLayout(&d);
    if (!why.isEmpty())
        form->addRow(note(why, &d));
    auto *name = new QComboBox(&d);
    name->setEditable(true);
    for (const User &u : showUsers(*m_ctx->show))
        name->addItem(u.name);
    const QString last = m_ctx->session->user().isEmpty() ? QSettings().value("session/user").toString() : m_ctx->session->user();
    if (!last.isEmpty())
        name->setCurrentText(last);
    auto *pw = new QLineEdit(&d);
    pw->setEchoMode(QLineEdit::Password);
    form->addRow(tr("User"), name);
    form->addRow(tr("Password"), pw);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    pw->setFocus();
    if (d.exec() == QDialog::Accepted)
        m_ctx->session->login(name->currentText(), pw->text());
}

void SessionView::refresh()
{
    Session *s = m_ctx->session;
    m_updating = true;
    if (QAbstractButton *b = m_modes->button(int(s->mode())))
        b->setChecked(true);
    m_modeHelp->setText(modeHelp(s->mode()));
    if (!m_station->hasFocus())
        m_station->setText(s->stationName());
    if (!m_sessionName->hasFocus())
        m_sessionName->setText(s->sessionName());
    if (!m_port->hasFocus())
        m_port->setValue(s->port());
    m_hosting->setChecked(s->hosting());
    if (!m_host->hasFocus() && m_host->text().isEmpty())
        m_host->setText(s->targetHost());
    if (!m_hostPort->hasFocus())
        m_hostPort->setValue(s->targetPort());
    m_updating = false;

    const bool primary = s->mode() == Session::Mode::Primary;
    m_primaryBox->setVisible(primary);
    m_connectBox->setVisible(!primary && !s->tookOver());
    m_disconnect->setEnabled(s->state() == Session::State::Connected || s->state() == Session::State::Connecting);

    QString state;
    switch (s->state()) {
    case Session::State::Alone:
        state = primary ? tr("On its own: sending DMX") : tr("Not connected: no output from this station");
        break;
    case Session::State::Hosting:
        state = tr("Hosting %1 on port %2 · sending DMX").arg(s->sessionName()).arg(s->port());
        break;
    case Session::State::Connecting:
        state = tr("Looking for the primary at %1…").arg(s->targetHost());
        break;
    case Session::State::Connected:
        state = tr("Connected to %1 (%2) · no output from this station").arg(s->primaryName(), s->sessionName());
        break;
    case Session::State::TookOver:
        state = tr("Took over from %1 · sending DMX, hosting %2").arg(s->primaryName(), s->sessionName());
        break;
    }
    m_state->setText(state);
    m_state->setStyleSheet(QStringLiteral("color: %1;").arg(s->outputActive() ? theme::text.name() : theme::programmer.name()));

    m_login->setText(s->loggedIn() ? tr("%1 · %2").arg(s->user(), rightsName(s->rights())) : tr("Nobody logged in: view only"));
    m_logoutButton->setEnabled(s->loggedIn());

    const QVector<Session::Found> found = s->found();
    m_found->setRowCount(int(found.size()));
    for (int i = 0; i < found.size(); ++i) {
        const Session::Found &f = found[i];
        m_found->setItem(i, 0, cell(f.session));
        m_found->setItem(i, 1, cell(f.backup ? tr("%1 (backup, took over)").arg(f.station) : f.station));
        m_found->setItem(i, 2, cell(QStringLiteral("%1:%2").arg(f.address).arg(f.port)));
        m_found->setItem(i, 3, cell(f.version));
    }

    const QVector<Session::Station> &st = s->stations();
    m_stations->setRowCount(int(st.size()));
    for (int i = 0; i < st.size(); ++i) {
        const Session::Station &x = st[i];
        const bool here = x.self || (x.name == s->stationName() && !s->outputActive());
        m_stations->setItem(i, 0, cell(here ? tr("%1 (this device)").arg(x.name) : x.name));
        m_stations->setItem(i, 1, cell(modeLabel(x.mode)));
        m_stations->setItem(i, 2, cell(x.user.isEmpty() ? tr("–") : x.user));
        m_stations->setItem(i, 3, cell(x.user.isEmpty() ? tr("View") : rightsName(x.rights)));
        m_stations->setItem(i, 4, cell(x.address));
    }
    refreshUsers();
}

void SessionView::refreshUsers()
{
    Session *s = m_ctx->session;
    const bool edit = s->canEditUsers() && s->rights() == Rights::Admin;
    const QString shown = QString::fromUtf8(QJsonDocument(m_ctx->show->extra(QStringLiteral("users"))).toJson(QJsonDocument::Compact))
                          + (edit ? QLatin1Char('1') : QLatin1Char('0')) + s->user();
    if (shown == m_usersShown)
        return;
    m_usersShown = shown;
    m_usersEditable = edit;
    if (!edit)
        m_newUserRow = false;
    m_fillingUsers = true;
    const QVector<User> users = showUsers(*m_ctx->show);
    m_users->setRowCount(int(users.size()) + (m_newUserRow ? 1 : 0));
    if (m_newUserRow) {   // the blank line: a name makes the user
        const int r = int(users.size());
        m_users->setItem(r, 0, cell(QString()));
        m_users->item(r, 0)->setData(Qt::UserRole, QString());
        m_users->item(r, 0)->setToolTip(tr("Type a name to add the user"));
        m_users->removeCellWidget(r, 1);
        m_users->setItem(r, 1, cell(rightsName(Rights::Program)));
        m_users->setItem(r, 2, cell(tr("none")));
        m_users->item(r, 2)->setFlags(Qt::ItemIsEnabled);
    }
    for (int i = 0; i < users.size(); ++i) {
        const User &u = users[i];
        m_users->setItem(i, 0, cell(u.name));
        m_users->item(i, 0)->setData(Qt::UserRole, u.name);
        m_users->item(i, 0)->setToolTip(edit ? tr("Right-click to rename") : QString());
        m_users->setItem(i, 2, cell(u.hasPassword ? tr("set") : tr("none")));
        m_users->item(i, 2)->setData(Qt::UserRole, u.name);
        m_users->item(i, 2)->setToolTip(edit ? tr("Right-click to change the password (leave it empty for none)") : QString());
        auto *rights = new QComboBox(m_users);
        for (Rights r : {Rights::Admin, Rights::Setup, Rights::Program, Rights::Playback, Rights::View})
            rights->addItem(rightsName(r), int(r));
        rights->setCurrentIndex(rights->findData(int(u.rights)));
        rights->setEnabled(edit);
        const QString name = u.name;
        connect(rights, &QComboBox::activated, this, [this, rights, name]() {
            QVector<User> list = showUsers(*m_ctx->show);
            const Rights to = Rights(rights->currentData().toInt());
            int admins = 0;
            for (const User &x : list)
                admins += x.rights == Rights::Admin && x.name.compare(name, Qt::CaseInsensitive) != 0 ? 1 : 0;
            if (to != Rights::Admin && !admins) {
                emit m_ctx->status(tr("The show needs an Admin"));
                m_usersShown.clear();
                refreshUsers();
                return;
            }
            for (User &x : list)
                if (x.name.compare(name, Qt::CaseInsensitive) == 0)
                    x.rights = to;
            setShowUsers(*m_ctx->show, list);
        });
        m_users->setCellWidget(i, 1, rights);
    }
    m_fillingUsers = false;
    m_addUser->setEnabled(edit);
    m_removeUser->setEnabled(edit);
    m_usersNote->setText(edit ? tr("Logins live in the show file. Stations log in with them.")
                         : s->canEditUsers() ? tr("Log in as an Admin to change the logins.")
                                             : tr("Only the primary (or a backup that took over) changes the logins."));
}

} // namespace lumora
