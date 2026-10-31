// SPDX-License-Identifier: GPL-3.0-or-later
#include "session.h"

#include "engine.h"

#include <QCoreApplication>
#include <QHostInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkInterface>
#include <QTcpServer>
#include <QTcpSocket>
#include <QUdpSocket>
#include <QtEndian>

namespace lumora {

namespace {
constexpr int kQuietTakeOverMs = 3000;   // a backup takes over after this long without a word
constexpr int kLiveEveryMs = 1000;       // what's running, at least this often (and the heartbeat)
constexpr int kLiveAtMostMs = 50;        // and no more often than this
constexpr int kSlowMs = 2000;            // a station that hasn't heard the primary this long: slow
constexpr qint64 kFoundForMs = 5000;     // a session heard in this long is listed
constexpr quint32 kMaxMessage = 256u * 1024u * 1024u;

QString version() { return QCoreApplication::applicationVersion(); }
} // namespace

QString Session::modeName(Mode m)
{
    switch (m) {
    case Mode::Primary: return QStringLiteral("primary");
    case Mode::Backup: return QStringLiteral("backup");
    case Mode::Client: return QStringLiteral("client");
    case Mode::Monitor: return QStringLiteral("monitor");
    }
    return QStringLiteral("primary");
}

QString Session::modeTitle(Mode m)
{
    switch (m) {
    case Mode::Primary: return tr("Primary");
    case Mode::Backup: return tr("Backup");
    case Mode::Client: return tr("Client");
    case Mode::Monitor: return tr("Monitor");
    }
    return QString();
}

Session::Mode Session::modeFromName(const QString &name)
{
    const QString n = name.toLower();
    if (n == QLatin1String("backup")) return Mode::Backup;
    if (n == QLatin1String("client")) return Mode::Client;
    if (n == QLatin1String("monitor")) return Mode::Monitor;
    return Mode::Primary;
}

Session::Session(Show *show, Engine *engine, QObject *parent)
    : QObject(parent), m_show(show), m_engine(engine), m_station(QHostInfo::localHostName())
{
    if (m_station.isEmpty())
        m_station = QStringLiteral("Lumora");
    connect(m_show, &Show::changed, this, &Session::onShowChanged);
    m_flushTimer.setSingleShot(true);
    m_flushTimer.setInterval(30);
    connect(&m_flushTimer, &QTimer::timeout, this, &Session::flushChanges);
    m_beaconTimer.setInterval(1000);
    connect(&m_beaconTimer, &QTimer::timeout, this, &Session::sendBeacon);
    m_retryTimer.setInterval(2000);
    connect(&m_retryTimer, &QTimer::timeout, this, &Session::tryConnect);
    m_liveTimer.setInterval(kLiveAtMostMs);
    connect(&m_liveTimer, &QTimer::timeout, this, [this]() {
        if (m_liveDue || !m_lastLive.isValid() || m_lastLive.elapsed() >= kLiveEveryMs)
            sendLive();
    });
    m_watchTimer.setInterval(500);
    connect(&m_watchTimer, &QTimer::timeout, this, [this]() {
        if (m_mode == Mode::Backup && m_state == State::Connected && m_heard.isValid() && m_heard.elapsed() > kQuietTakeOverMs)
            takeOver();
        // Sessions not heard for a while drop off the list.
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        const auto before = m_found.size();
        m_found.erase(std::remove_if(m_found.begin(), m_found.end(), [now](const Found &f) { return now - f.seen > kFoundForMs; }),
                      m_found.end());
        if (m_found.size() != before)
            emit changed();
        noteHealth();
    });
    connect(this, &Session::changed, this, &Session::noteHealth);
    connect(this, &Session::loginChanged, this, &Session::noteHealth);
}

void Session::noteHealth()
{
    const Health h = health();
    if (h != m_lastHealth) {
        m_lastHealth = h;
        emit healthChanged();
    }
}

Session::Health Session::health() const
{
    switch (m_state) {
    case State::TookOver:
        return Health::Warning;
    case State::Hosting:
        return Health::Good;
    case State::Alone:
        if (m_mode == Mode::Primary)
            return m_hostingOn && m_hostFailed ? Health::Warning : Health::Off;
        return Health::Bad;
    case State::Connecting:
        return Health::Bad;
    case State::Connected:
        if (m_user.isEmpty() || (m_heard.isValid() && m_heard.elapsed() > kSlowMs))
            return Health::Warning;
        return Health::Good;
    }
    return Health::Off;
}

QString Session::healthText() const
{
    switch (m_state) {
    case State::TookOver:
        return tr("Backup took over: the primary (%1) is gone").arg(m_primaryName);
    case State::Hosting:
        return tr("Primary, hosting %1: %n other station(s)", nullptr, int(m_peers.size())).arg(m_sessionName);
    case State::Alone:
        if (m_mode == Mode::Primary)
            return m_hostingOn && m_hostFailed ? tr("Primary: couldn't host on the network (port %1 in use?)").arg(m_port)
                                               : tr("Primary, on its own (not on the network)");
        return m_targetHost.isEmpty() ? tr("%1: not connected to a primary").arg(modeTitle(m_mode))
                                      : tr("%1: not connected").arg(modeTitle(m_mode));
    case State::Connecting:
        return tr("%1: looking for the primary at %2").arg(modeTitle(m_mode), m_targetHost);
    case State::Connected:
        if (m_user.isEmpty())
            return tr("%1 of %2: nobody logged in").arg(modeTitle(m_mode), m_primaryName);
        if (m_heard.isValid() && m_heard.elapsed() > kSlowMs)
            return tr("%1 of %2: the primary is slow to answer").arg(modeTitle(m_mode), m_primaryName);
        return tr("%1 of %2: connected").arg(modeTitle(m_mode), m_primaryName);
    }
    return QString();
}

Session::~Session()
{
    m_show->setPlaybackForward({});
    stop();
}

// ---- Mode and connection --------------------------------------------------

void Session::setMode(Mode m)
{
    if (m == m_mode)
        return;
    stop();
    m_mode = m;
    // The login comes along: checked here on a primary, by the primary once connected.
    const QString user = m_user, key = m_userKey;
    m_user.clear();
    m_rights = Rights::View;
    if (outputActive()) {
        if (!user.isEmpty())
            loginWithKey(user, key);
        loginFallback();
    } else {
        m_pendingUser = user;
        m_pendingKey = key;
    }
    start();
    emit loginChanged();
    emit changed();
}

void Session::setStationName(const QString &name)
{
    const QString n = name.trimmed();
    if (n.isEmpty() || n == m_station)
        return;
    m_station = n;
    if (m_link && m_state == State::Connected)   // the primary lists it under the new name
        send(m_link, {{"type", "hello"}, {"station", m_station}, {"mode", modeName(m_mode)}, {"version", version()}, {"rename", true}});
    sendStations();
    emit changed();
}

void Session::setSessionName(const QString &name)
{
    const QString n = name.trimmed();
    if (n.isEmpty() || n == m_sessionName)
        return;
    m_sessionName = n;
    emit changed();
}

void Session::setTarget(const QString &host, quint16 port)
{
    m_targetHost = host.trimmed();
    m_targetPort = port ? port : kDefaultPort;
}

void Session::start()
{
    applyRole();
    const bool network = m_mode != Mode::Primary || m_hostingOn;   // a primary on its own stays off the network
    if (!m_listen && network) {   // hearing sessions on the network (and other primaries)
        m_listen = new QUdpSocket(this);
        if (m_listen->bind(QHostAddress::AnyIPv4, kBeaconPort, QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint))
            connect(m_listen, &QUdpSocket::readyRead, this, &Session::readBeacons);
    }
    m_watchTimer.start();
    if (m_mode == Mode::Primary) {
        if (m_hostingOn)
            startHosting(false);
    } else if (!m_targetHost.isEmpty()) {
        m_state = State::Connecting;
        tryConnect();
        m_retryTimer.start();
    }
    emit changed();
}

void Session::stop()
{
    m_retryTimer.stop();
    m_watchTimer.stop();
    stopHosting();
    dropConnection();
    if (m_listen) {
        m_listen->deleteLater();
        m_listen = nullptr;
    }
    m_found.clear();
    m_stations.clear();
    m_state = State::Alone;
    m_knownValid = false;
    applyRole();
}

void Session::setHosting(bool on)
{
    if (on == m_hostingOn)
        return;
    m_hostingOn = on;
    if (m_mode == Mode::Primary && m_state != State::TookOver) {
        if (on) {
            start();
        } else {
            stopHosting();
            m_state = State::Alone;
            m_stations.clear();
        }
    }
    emit changed();
}

void Session::connectTo(const QString &host, quint16 port)
{
    setTarget(host, port);
    if (m_mode == Mode::Primary)
        return;
    dropConnection();
    if (!m_listen)
        start();
    m_state = State::Connecting;
    tryConnect();
    m_retryTimer.start();
    emit changed();
}

bool Session::outputActive() const
{
    return m_mode == Mode::Primary || m_state == State::TookOver;
}

void Session::applyRole()
{
    const bool hosts = outputActive();
    m_engine->setOutputEnabled(hosts);
    m_engine->setFollower(!hosts);
    if (hosts)
        m_show->setPlaybackForward({});
    else
        m_show->setPlaybackForward([this](const QJsonObject &a) { return forward(a); });
}

void Session::startHosting(bool tookOver)
{
    if (!m_server) {
        m_server = new QTcpServer(this);
        connect(m_server, &QTcpServer::newConnection, this, [this]() {
            while (QTcpSocket *s = m_server->nextPendingConnection()) {
                auto *p = new Peer;
                p->socket = s;
                s->setSocketOption(QAbstractSocket::LowDelayOption, 1);
                m_peers << p;
                connect(s, &QTcpSocket::readyRead, this, [this, p]() {
                    p->buffer += p->socket->readAll();
                    for (const QJsonObject &msg : takeMessages(p->buffer))
                        handleFromPeer(*p, msg);
                });
                connect(s, &QTcpSocket::disconnected, this, [this, p]() {
                    m_peers.removeAll(p);
                    p->socket->deleteLater();
                    if (p->welcomed)
                        emit message(tr("%1 left the network").arg(p->station));
                    delete p;
                    sendStations();
                    emit changed();
                });
            }
        });
    }
    m_hostFailed = false;
    if (!m_server->isListening() && !m_server->listen(QHostAddress::Any, m_port)) {
        m_hostFailed = true;
        emit changed();
        emit message(tr("Can't host on the network: port %1 is in use (%2)").arg(m_port).arg(m_server->errorString()));
        return;
    }
    if (!m_beacon)
        m_beacon = new QUdpSocket(this);
    m_beaconTimer.start();
    m_liveTimer.start();
    m_state = tookOver ? State::TookOver : State::Hosting;
    m_primaryName = m_station;
    sendBeacon();
    sendStations();
}

void Session::stopHosting()
{
    m_beaconTimer.stop();
    m_liveTimer.stop();
    for (Peer *p : m_peers) {
        p->socket->disconnect(this);
        p->socket->disconnectFromHost();
        p->socket->deleteLater();
        delete p;
    }
    m_peers.clear();
    if (m_server) {
        m_server->close();
    }
    if (m_beacon) {
        m_beacon->deleteLater();
        m_beacon = nullptr;
    }
}

void Session::dropConnection()
{
    if (m_link) {
        m_link->disconnect(this);
        m_link->abort();
        m_link->deleteLater();
        m_link = nullptr;
    }
    m_linkBuffer.clear();
}

void Session::tryConnect()
{
    if (m_mode == Mode::Primary || m_state == State::Connected || m_state == State::TookOver || m_targetHost.isEmpty())
        return;
    if (m_link && m_link->state() != QAbstractSocket::UnconnectedState)
        return;   // still trying
    dropConnection();
    m_link = new QTcpSocket(this);
    m_link->setSocketOption(QAbstractSocket::LowDelayOption, 1);
    connect(m_link, &QTcpSocket::connected, this, [this]() {
        send(m_link, {{"type", "hello"}, {"station", m_station}, {"mode", modeName(m_mode)}, {"version", version()}});
    });
    connect(m_link, &QTcpSocket::readyRead, this, [this]() {
        m_heard.restart();
        m_linkBuffer += m_link->readAll();
        for (const QJsonObject &msg : takeMessages(m_linkBuffer)) {
            handleFromPrimary(msg);
            if (!m_link)
                break;
        }
    });
    connect(m_link, &QTcpSocket::disconnected, this, [this]() {
        const bool was = m_state == State::Connected;
        dropConnection();
        if (!was)
            return;
        if (m_mode == Mode::Backup) {
            takeOver();
            return;
        }
        m_state = State::Connecting;
        m_stations.clear();
        emit message(tr("Lost the primary (%1): trying again").arg(m_primaryName));
        m_retryTimer.start();
        emit changed();
    });
    m_link->connectToHost(m_targetHost, m_targetPort);
}

void Session::takeOver()
{
    if (m_state == State::TookOver)
        return;
    dropConnection();
    m_retryTimer.stop();
    m_state = State::TookOver;
    applyRole();
    // The login carries on as this show has it (a backup logged in as an Admin has the logins
    // whole; one that wasn't gets admin / admin back, so stations can log in).
    ensureUsers(*m_show);
    m_knownValid = false;
    if (!m_user.isEmpty() && !findUser(showUsers(*m_show), m_user))
        m_user.clear();
    loginFallback();
    startHosting(true);
    emit message(tr("Backup took over from %1: output is on, playback carries on").arg(m_primaryName.isEmpty() ? tr("the primary") : m_primaryName));
    emit loginChanged();
    emit changed();
}

// ---- Finding sessions -----------------------------------------------------

void Session::sendBeacon()
{
    if (!m_beacon)
        return;
    const QByteArray b = QJsonDocument(QJsonObject{{"lumora", "session"}, {"session", m_sessionName}, {"station", m_station},
                                                   {"port", int(m_server ? m_server->serverPort() : m_port)}, {"version", version()},
                                                   {"backup", m_state == State::TookOver}})
                             .toJson(QJsonDocument::Compact);
    m_beacon->writeDatagram(b, QHostAddress::Broadcast, kBeaconPort);
    // Each network's own broadcast address too (some networks don't pass the general one on).
    for (const QNetworkInterface &i : QNetworkInterface::allInterfaces())
        if (i.flags().testFlag(QNetworkInterface::IsUp) && i.flags().testFlag(QNetworkInterface::CanBroadcast))
            for (const QNetworkAddressEntry &e : i.addressEntries())
                if (!e.broadcast().isNull() && e.ip().protocol() == QAbstractSocket::IPv4Protocol)
                    m_beacon->writeDatagram(b, e.broadcast(), kBeaconPort);
}

void Session::readBeacons()
{
    bool any = false;
    while (m_listen && m_listen->hasPendingDatagrams()) {
        QByteArray data(int(m_listen->pendingDatagramSize()), Qt::Uninitialized);
        QHostAddress from;
        m_listen->readDatagram(data.data(), data.size(), &from);
        const QJsonObject o = QJsonDocument::fromJson(data).object();
        if (o["lumora"].toString() != QLatin1String("session"))
            continue;
        Found f;
        f.session = o["session"].toString();
        f.station = o["station"].toString();
        f.address = from.toIPv4Address() ? QHostAddress(from.toIPv4Address()).toString() : from.toString();
        f.port = quint16(o["port"].toInt(kDefaultPort));
        f.version = o["version"].toString();
        f.backup = o["backup"].toBool();
        f.seen = QDateTime::currentMSecsSinceEpoch();
        if (outputActive() && f.station == m_station && f.port == (m_server ? m_server->serverPort() : m_port))
            continue;   // our own
        bool known = false;
        for (Found &k : m_found)
            if (k.address == f.address && k.port == f.port) {
                known = k.session == f.session && k.station == f.station && k.backup == f.backup;
                k = f;
                any = any || !known;
                known = true;
            }
        if (!known) {
            m_found << f;
            any = true;
            if (outputActive() && f.session == m_sessionName)
                emit message(tr("%1 also runs %2 as primary").arg(f.station, f.session));
        }
        // Lost the primary: a backup that took over the same session is where it went.
        if (!outputActive() && m_state == State::Connecting && f.session == m_sessionName && f.backup
            && (f.address != m_targetHost || f.port != m_targetPort)) {
            emit message(tr("Following the show to %1 (the backup took over)").arg(f.station));
            setTarget(f.address, f.port);
            dropConnection();
            tryConnect();
        }
    }
    if (any)
        emit changed();
}

QVector<Session::Found> Session::found() const
{
    return m_found;
}

// ---- Logins ---------------------------------------------------------------

Rights Session::rights() const
{
    if (m_user.isEmpty())
        return Rights::View;
    if (m_mode == Mode::Monitor)
        return Rights::View;
    if (outputActive()) {
        const QVector<User> users = showUsers(*m_show);
        const User *u = findUser(users, m_user);
        return u ? u->rights : Rights::View;
    }
    return m_rights;
}

void Session::login(const QString &name, const QString &password)
{
    const QVector<User> users = showUsers(*m_show);
    const User *u = findUser(users, name);
    if (!u) {
        emit loginFailed(tr("There's no user %1").arg(name.trimmed()));
        return;
    }
    loginWithKey(u->name, User::keyFor(u->salt, password));
}

void Session::loginWithKey(const QString &name, const QString &key)
{
    if (outputActive() || m_state != State::Connected) {
        // Here, against the show's own logins (a station not connected yet logs in when it is).
        if (!outputActive()) {
            m_pendingUser = name;
            m_pendingKey = key;
            if (m_state == State::Alone || m_state == State::Connecting)
                return;
        }
        const QVector<User> users = showUsers(*m_show);
        const User *u = findUser(users, name);
        if (!u || u->hash.isEmpty() || u->hash != key) {
            emit loginFailed(u ? tr("Wrong password for %1").arg(u->name) : tr("There's no user %1").arg(name.trimmed()));
            return;
        }
        m_user = u->name;
        m_userKey = key;
        if (needsKnown())
            refreshKnown(m_show->allSectionKeys());
        sendStations();
        emit loginChanged();
        emit changed();
        return;
    }
    m_pendingUser = name;
    m_pendingKey = key;
    send(m_link, {{"type", "login"}, {"user", name}, {"proof", loginProof(key, m_challenge)}});
}

void Session::logout()
{
    m_user.clear();
    m_userKey.clear();
    m_pendingUser.clear();
    m_pendingKey.clear();
    m_rights = Rights::View;
    if (m_link && m_state == State::Connected)
        send(m_link, {{"type", "logout"}});
    if (needsKnown() && !m_knownValid)
        refreshKnown(m_show->allSectionKeys());
    sendStations();
    emit loginChanged();
    emit changed();
}

void Session::beginShowLoad()
{
    m_loadingShow = true;
    m_pending = {};
    m_flushTimer.stop();
}

void Session::showReplaced()
{
    m_loadingShow = false;
    m_pending = {};
    m_flushTimer.stop();
    ensureUsers(*m_show);
    if (outputActive()) {
        // The login carries on if this show knows it; else admin / admin if that still works.
        const QVector<User> users = showUsers(*m_show);
        const User *u = findUser(users, m_user);
        if (!u || u->hash != m_userKey) {
            m_user.clear();
            m_userKey.clear();
            loginFallback();
            emit loginChanged();
        }
    }
    m_knownValid = false;
    if (needsKnown())
        refreshKnown(m_show->allSectionKeys());
    if (!m_peers.isEmpty()) {   // everyone takes the new show
        for (Peer *p : m_peers)
            if (p->welcomed) {
                p->challenge = newChallenge();
                send(p->socket, {{"type", "welcome"}, {"session", m_sessionName}, {"station", m_station},
                                 {"challenge", p->challenge}, {"show", welcomeShow()}});
            }
        updatePeerRights();
    }
}

void Session::loginFallback()
{
    if (!m_user.isEmpty() || !outputActive())
        return;
    const QVector<User> users = showUsers(*m_show);
    if (const User *admin = findUser(users, QStringLiteral("admin")); admin && admin->checkPassword(QStringLiteral("admin"))) {
        m_user = admin->name;
        m_userKey = admin->hash;
    }
}

void Session::updatePeerRights()
{
    const QVector<User> users = showUsers(*m_show);
    for (Peer *p : m_peers) {
        if (!p->welcomed || p->user.isEmpty())
            continue;
        const User *u = findUser(users, p->user);
        if (!u) {
            p->user.clear();
            p->rights = Rights::View;
            send(p->socket, {{"type", "login"}, {"ok", false}, {"why", tr("The user was removed")}});
        } else if (u->rights != p->rights) {
            p->rights = u->rights;
            send(p->socket, {{"type", "login"}, {"ok", true}, {"user", u->name}, {"rights", int(u->rights)}});
        }
    }
    sendStations();
}

void Session::sendStations()
{
    QVector<Station> list;
    if (outputActive()) {
        Station self;
        self.name = m_station;
        self.mode = m_mode;
        self.user = m_user;
        self.rights = rights();
        self.self = true;
        list << self;
        for (const Peer *p : m_peers)
            if (p->welcomed) {
                Station s;
                s.name = p->station;
                s.mode = p->mode;
                s.user = p->user;
                s.rights = p->rights;
                s.address = p->socket->peerAddress().toIPv4Address() ? QHostAddress(p->socket->peerAddress().toIPv4Address()).toString()
                                                                       : p->socket->peerAddress().toString();
                list << s;
            }
        m_stations = list;
        QJsonArray arr;
        for (const Station &s : list)
            arr.append(QJsonObject{{"name", s.name}, {"mode", modeName(s.mode)}, {"user", s.user}, {"rights", int(s.rights)},
                                   {"address", s.address}, {"primary", s.self}});
        broadcast({{"type", "stations"}, {"list", arr}});
        emit changed();
    }
}

// ---- Keeping the show in step ---------------------------------------------

bool Session::needsKnown() const
{
    return !m_peers.isEmpty() || m_state == State::Connected || (m_mode != Mode::Primary && m_state != State::Alone)
           || rights() < Rights::Admin;
}

void Session::refreshKnown(const QStringList &keys)
{
    const QJsonObject now = m_show->sectionsJson(keys);
    for (auto it = now.begin(); it != now.end(); ++it)
        m_known[it.key()] = it.value();
    if (keys.size() >= m_show->allSectionKeys().size())
        m_knownValid = true;
}

void Session::onShowChanged(Show::Parts parts)
{
    if (m_applying || m_loadingShow)
        return;
    m_pending |= parts;
    if (outputActive() && (parts & (Show::ExecutorsPart | Show::SettingsPart | Show::EffectsPart)))
        m_liveDue = true;
    if (!m_flushTimer.isActive())
        m_flushTimer.start();
}

void Session::flushChanges()
{
    const Show::Parts parts = m_pending;
    m_pending = {};
    if (!needsKnown()) {
        m_knownValid = false;
        return;
    }
    if (!m_knownValid) {
        refreshKnown(m_show->allSectionKeys());
        return;
    }
    localChange(Show::sectionKeys(parts));
}

void Session::localChange(const QStringList &keys)
{
    const QJsonObject now = m_show->sectionsJson(keys);
    QStringList changedKeys;
    for (auto it = now.begin(); it != now.end(); ++it)
        if (m_known.value(it.key()) != it.value())
            changedKeys << it.key();
    if (changedKeys.isEmpty())
        return;
    if (m_mode == Mode::Monitor) {
        revert(changedKeys, tr("A monitor looks and doesn't change anything"));
        return;
    }
    const Rights r = rights();
    QStringList denied, allowed;
    for (const QString &k : changedKeys)
        ((rightsFor(k) > r || (k == QLatin1String("users") && !canEditUsers())) ? denied : allowed) << k;
    if (!denied.isEmpty())
        revert(denied, m_user.isEmpty() ? tr("Log in to change the show (Setup → Network)")
                                        : tr("%1 (%2) can't change that").arg(m_user, rightsName(r)));
    if (allowed.isEmpty())
        return;
    QJsonObject out;
    for (const QString &k : allowed) {
        m_known[k] = now[k];
        out[k] = now[k];
    }
    if (outputActive()) {
        for (Peer *p : m_peers)
            if (p->welcomed)
                send(p->socket, {{"type", "sections"}, {"sections", stripped(out, trusted(*p))}});
        if (out.contains(QStringLiteral("users")))
            updatePeerRights();
    } else if (m_link && m_state == State::Connected) {
        send(m_link, {{"type", "sections"}, {"sections", out}});
    }
}

void Session::revert(const QStringList &keys, const QString &why)
{
    QJsonObject back;
    for (const QString &k : keys)
        back[k] = m_known.value(k);
    m_applying = true;
    m_show->applySections(back);
    m_applying = false;
    emit message(why);
}

void Session::applyIncoming(const QJsonObject &sections)
{
    m_applying = true;
    m_show->applySections(sections);
    m_applying = false;
    refreshKnown(sections.keys());
}

void Session::sendLive()
{
    m_liveDue = false;
    m_lastLive.restart();
    if (m_peers.isEmpty())
        return;
    broadcast({{"type", "live"}, {"live", m_show->liveJson()}});
}

bool Session::forward(const QJsonObject &action)
{
    if (m_mode == Mode::Monitor) {
        emit message(tr("A monitor looks and doesn't play back"));
        return true;
    }
    if (m_state != State::Connected) {
        emit message(tr("Not connected to the primary: playback runs there (Setup → Network)"));
        return true;
    }
    if (rights() < Rights::Playback) {
        emit message(m_user.isEmpty() ? tr("Log in to play back (Setup → Network)") : tr("%1 can't play back").arg(m_user));
        return true;
    }
    send(m_link, {{"type", "action"}, {"action", action}});
    return true;
}

bool Session::trusted(const Peer &p)
{
    // A backup logged in as an Admin keeps the logins whole, to check them once it takes over.
    return p.mode == Mode::Backup && !p.user.isEmpty() && p.rights == Rights::Admin;
}

QJsonObject Session::stripped(const QJsonObject &sections, bool withHashes) const
{
    if (withHashes || !sections.contains(QStringLiteral("users")))
        return sections;
    // Stations other than a backup get the logins without their hashes: they ask the primary.
    QJsonObject out = sections;
    QJsonObject users = out["users"].toObject();
    QJsonArray list;
    for (const QJsonValue &v : users["list"].toArray()) {
        QJsonObject u = v.toObject();
        u.remove(QStringLiteral("hash"));
        list.append(u);
    }
    users["list"] = list;
    out["users"] = users;
    return out;
}

QJsonObject Session::welcomeShow() const
{
    QJsonObject full = m_show->toJson();
    full.remove(QStringLiteral("interface"));
    if (full.contains(QStringLiteral("users")))
        full["users"] = stripped(QJsonObject{{"users", full["users"]}}, false)["users"];
    return full;
}

// ---- Messages ---------------------------------------------------------------

void Session::send(QTcpSocket *s, const QJsonObject &msg)
{
    if (!s || s->state() != QAbstractSocket::ConnectedState)
        return;
    const QByteArray body = qCompress(QJsonDocument(msg).toJson(QJsonDocument::Compact), 3);
    QByteArray head(4, Qt::Uninitialized);
    qToBigEndian<quint32>(quint32(body.size()), head.data());
    s->write(head + body);
}

QVector<QJsonObject> Session::takeMessages(QByteArray &buffer)
{
    QVector<QJsonObject> out;
    while (buffer.size() >= 4) {
        const quint32 n = qFromBigEndian<quint32>(buffer.constData());
        if (n > kMaxMessage) {   // not a station talking
            buffer.clear();
            break;
        }
        if (buffer.size() < int(4 + n))
            break;
        const QByteArray body = qUncompress(buffer.mid(4, int(n)));
        buffer.remove(0, int(4 + n));
        const QJsonObject o = QJsonDocument::fromJson(body).object();
        if (!o.isEmpty())
            out << o;
    }
    return out;
}

void Session::broadcast(const QJsonObject &msg, const Peer *except, bool monitors)
{
    for (Peer *p : m_peers)
        if (p != except && p->welcomed && (monitors || p->mode != Mode::Monitor))
            send(p->socket, msg);
}

void Session::handleFromPeer(Peer &p, const QJsonObject &msg)
{
    const QString type = msg["type"].toString();
    if (type == QLatin1String("hello")) {
        const bool rename = msg["rename"].toBool() && p.welcomed;
        p.station = msg["station"].toString().trimmed();
        if (p.station.isEmpty())
            p.station = p.socket->peerAddress().toString();
        if (rename) {
            sendStations();
            return;
        }
        p.mode = modeFromName(msg["mode"].toString());
        if (p.mode == Mode::Primary)
            p.mode = Mode::Client;
        p.challenge = newChallenge();
        if (!m_knownValid)
            refreshKnown(m_show->allSectionKeys());
        send(p.socket, {{"type", "welcome"}, {"session", m_sessionName}, {"station", m_station},
                        {"challenge", p.challenge}, {"show", welcomeShow()}});
        send(p.socket, {{"type", "live"}, {"live", m_show->liveJson()}});
        p.welcomed = true;
        emit message(tr("%1 joined as %2").arg(p.station, modeName(p.mode)));
        sendStations();
        return;
    }
    if (!p.welcomed)
        return;
    if (type == QLatin1String("login")) {
        const QVector<User> users = showUsers(*m_show);
        const User *u = findUser(users, msg["user"].toString());
        if (!u || u->hash.isEmpty() || loginProof(u->hash, p.challenge) != msg["proof"].toString()) {
            send(p.socket, {{"type", "login"}, {"ok", false},
                            {"why", u ? tr("Wrong password for %1").arg(u->name) : tr("There's no user %1").arg(msg["user"].toString())}});
            return;
        }
        p.user = u->name;
        p.rights = p.mode == Mode::Monitor ? Rights::View : u->rights;
        send(p.socket, {{"type", "login"}, {"ok", true}, {"user", u->name}, {"rights", int(u->rights)}});
        if (trusted(p))
            send(p.socket, {{"type", "sections"}, {"sections", m_show->sectionsJson({QStringLiteral("users")})}});
        sendStations();
    } else if (type == QLatin1String("logout")) {
        p.user.clear();
        p.rights = Rights::View;
        sendStations();
    } else if (type == QLatin1String("sections")) {
        const QJsonObject in = msg["sections"].toObject();
        QJsonObject allowed, denied;
        for (auto it = in.begin(); it != in.end(); ++it) {
            const bool ok = p.mode != Mode::Monitor && !p.user.isEmpty() && rightsFor(it.key()) <= p.rights
                            && it.key() != QLatin1String("users");
            (ok ? allowed : denied)[it.key()] = ok ? it.value() : m_known.value(it.key());
        }
        if (!allowed.isEmpty()) {
            applyIncoming(allowed);
            for (Peer *o : m_peers)
                if (o != &p && o->welcomed)
                    send(o->socket, {{"type", "sections"}, {"sections", stripped(allowed, trusted(*o))}});
        }
        if (!denied.isEmpty())
            send(p.socket, {{"type", "sections"}, {"sections", stripped(denied, trusted(p))}});
    } else if (type == QLatin1String("action")) {
        if (p.mode == Mode::Monitor || p.user.isEmpty() || p.rights < Rights::Playback)
            return;
        m_show->runPlaybackAction(msg["action"].toObject());
    }
}

void Session::handleFromPrimary(const QJsonObject &msg)
{
    const QString type = msg["type"].toString();
    if (type == QLatin1String("welcome")) {
        m_challenge = msg["challenge"].toString();
        m_primaryName = msg["station"].toString();
        m_sessionName = msg["session"].toString(m_sessionName);
        const QJsonObject iface = m_show->extra(QStringLiteral("interface"));
        m_applying = true;
        m_show->fromJson(msg["show"].toObject());
        if (!iface.isEmpty())
            m_show->setExtra(QStringLiteral("interface"), iface);
        m_applying = false;
        m_known = QJsonObject();
        refreshKnown(m_show->allSectionKeys());
        const bool first = m_state != State::Connected;
        m_state = State::Connected;
        m_retryTimer.stop();
        m_heard.restart();
        applyRole();
        if (first)
            emit message(tr("Connected to %1 (%2) as %3").arg(m_primaryName, m_sessionName, modeName(m_mode)));
        emit showReceived();
        // Log in again as before, or ask.
        const QString user = !m_pendingUser.isEmpty() ? m_pendingUser : m_user;
        const QString key = !m_pendingKey.isEmpty() ? m_pendingKey : m_userKey;
        m_user.clear();
        m_rights = Rights::View;
        if (!user.isEmpty() && !key.isEmpty()) {
            m_pendingUser = user;
            m_pendingKey = key;
            send(m_link, {{"type", "login"}, {"user", user}, {"proof", loginProof(key, m_challenge)}});
        } else {
            emit loginNeeded();
        }
        emit loginChanged();
        emit changed();
    } else if (type == QLatin1String("login")) {
        if (msg["ok"].toBool()) {
            m_user = msg["user"].toString();
            if (!m_pendingKey.isEmpty())
                m_userKey = m_pendingKey;
            m_pendingUser.clear();
            m_pendingKey.clear();
            m_rights = Rights(std::clamp(msg["rights"].toInt(), 0, int(Rights::Admin)));
            emit loginChanged();
        } else {
            m_user.clear();
            m_userKey.clear();
            m_pendingUser.clear();
            m_pendingKey.clear();
            m_rights = Rights::View;
            emit loginChanged();
            emit loginFailed(msg["why"].toString());
            emit loginNeeded();
        }
        emit changed();
    } else if (type == QLatin1String("sections")) {
        applyIncoming(msg["sections"].toObject());
    } else if (type == QLatin1String("live")) {
        m_applying = true;
        m_show->applyLive(msg["live"].toObject());
        m_applying = false;
    } else if (type == QLatin1String("stations")) {
        m_stations.clear();
        for (const QJsonValue &v : msg["list"].toArray()) {
            const QJsonObject o = v.toObject();
            Station s;
            s.name = o["name"].toString();
            s.mode = modeFromName(o["mode"].toString());
            s.user = o["user"].toString();
            s.rights = Rights(std::clamp(o["rights"].toInt(), 0, int(Rights::Admin)));
            s.address = o["address"].toString();
            s.self = s.name == m_station && !o["primary"].toBool();
            m_stations << s;
        }
        emit changed();
    }
}

} // namespace lumora
