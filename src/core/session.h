// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "show.h"
#include "users.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <QVector>

class QTcpServer;
class QTcpSocket;
class QUdpSocket;

namespace lumora {

class Engine;

// Several stations on one show over the network.
//
//   Primary  runs the show and sends DMX, as Lumora does on its own. Other stations connect to
//            it; it keeps them in step and takes their edits and playback actions.
//   Backup   follows the primary without output. When the primary goes quiet (it crashed, its
//            network went), the backup takes over: its output comes on and the playbacks carry on
//            from where they were; the other stations find it and connect.
//   Client   works on the same show, live, with a programmer and selection of its own; it sends
//            no DMX. Its playback keys work the primary's playbacks.
//   Monitor  sees everything and changes nothing.
//
// The primary finds itself on the network with a beacon (UDP, every second); stations list the
// sessions they hear, or connect to an address typed in. Each station logs in with one of the
// show's users (users.h): what the user may do is checked here and again on the primary.
class Session : public QObject {
    Q_OBJECT
public:
    enum class Mode { Primary, Backup, Client, Monitor };
    enum class State { Alone, Hosting, Connecting, Connected, TookOver };
    static QString modeName(Mode m);
    static Mode modeFromName(const QString &name);
    static QString modeTitle(Mode m);   // as shown: "Client"
    static constexpr quint16 kDefaultPort = 6456;
    static constexpr quint16 kBeaconPort = 6455;

    struct Station {   // a station in the session, as the primary lists them
        QString name, address, user;
        Mode mode = Mode::Client;
        Rights rights = Rights::View;
        bool self = false;
    };
    struct Found {   // a session heard on the network
        QString session, station, address, version;
        quint16 port = kDefaultPort;
        bool backup = false;   // a backup that took over
        qint64 seen = 0;
    };

    Session(Show *show, Engine *engine, QObject *parent = nullptr);
    ~Session() override;

    Mode mode() const { return m_mode; }
    State state() const { return m_state; }
    // Switching mode leaves any session this station is in. A primary starts hosting at once;
    // the others connect with connectTo (or reconnect to the last one: setTarget, then start).
    void setMode(Mode m);
    void start();
    void stop();
    // A primary takes other stations only while hosting is on (off: Lumora on its own, with
    // nothing on the network).
    bool hosting() const { return m_hostingOn; }
    void setHosting(bool on);
    QString stationName() const { return m_station; }
    void setStationName(const QString &name);
    QString sessionName() const { return m_sessionName; }
    void setSessionName(const QString &name);
    quint16 port() const { return m_port; }
    void setPort(quint16 port) { m_port = port; }
    // Where a backup, client or monitor connects (host or address, and port).
    QString targetHost() const { return m_targetHost; }
    quint16 targetPort() const { return m_targetPort; }
    void setTarget(const QString &host, quint16 port = kDefaultPort);
    void connectTo(const QString &host, quint16 port = kDefaultPort);
    QString primaryName() const { return m_primaryName; }   // connected: the primary's station name

    // Whether this station sends DMX: a primary, a backup that took over, a station on its own.
    bool outputActive() const;
    // A backup that took over: hosting the session as the primary.
    bool tookOver() const { return m_state == State::TookOver; }
    // Who may make and change logins here: the primary, or a backup that took over.
    bool canEditUsers() const { return m_mode == Mode::Primary || tookOver(); }
    bool connected() const { return m_state == State::Connected; }
    // How this station's link is doing, for the badge by the command line:
    //   Off      a primary on its own (not on the network)
    //   Good     a primary hosting; a station connected, logged in and hearing the primary
    //   Warning  something's not right: not logged in, the primary slow to answer, a backup
    //            that took over, a primary that couldn't start hosting
    //   Bad      a backup, client or monitor that isn't connected (or lost the primary)
    enum class Health { Off, Good, Warning, Bad };
    Health health() const;
    QString healthText() const;   // what's going on, in a few words
    // Opening or starting another show: only where the show is this station's own.
    bool canReplaceShow() const { return m_mode == Mode::Primary || tookOver() || m_state != State::Connected; }

    // ---- Logins ----
    QString user() const { return m_user; }
    Rights rights() const;   // the logged-in user's (View with nobody logged in; a monitor's at most View)
    bool loggedIn() const { return !m_user.isEmpty(); }
    // Who this station is (or will be, once connected) logged in as.
    QString shownUser() const { return m_user.isEmpty() ? m_pendingUser : m_user; }
    // Logging in with the primary is under way (the login from last time, say).
    bool loginPending() const { return !m_pendingUser.isEmpty() && m_state == State::Connected; }
    // Logs in on this station: checked here on a primary, by the primary from a station.
    // The answer comes with loginChanged (or loginFailed).
    void login(const QString &name, const QString &password);
    void loginWithKey(const QString &name, const QString &key);
    void logout();
    QString userKey() const { return m_userKey; }   // to log in again next time (not the password)

    const QVector<Station> &stations() const { return m_stations; }
    QVector<Found> found() const;   // sessions heard in the last few seconds

    // Taking a newly opened show into the session (a primary opening another show file).
    void showReplaced();
    // Another show is coming in (opened, new, the demo): its changes aren't edits to check or
    // send. showReplaced ends it.
    void beginShowLoad();

signals:
    void changed();                  // mode, state, stations, sessions found
    void loginChanged();
    void loginFailed(const QString &why);
    void loginNeeded();              // connected: a user to log in with, please
    void showReceived();             // the primary's show came in (on connecting)
    void message(const QString &text);
    void healthChanged();

private:
    struct Peer {
        QTcpSocket *socket = nullptr;
        QByteArray buffer;
        QString station, user, challenge;
        Mode mode = Mode::Client;
        Rights rights = Rights::View;
        bool welcomed = false;
    };
    void applyRole();
    void startHosting(bool tookOver);
    void stopHosting();
    void dropConnection();
    void tryConnect();
    void takeOver();
    void sendBeacon();
    void readBeacons();
    void onShowChanged(Show::Parts parts);
    void flushChanges();
    void sendLive();
    void localChange(const QStringList &keys);
    void revert(const QStringList &keys, const QString &why);
    void applyIncoming(const QJsonObject &sections);
    void refreshKnown(const QStringList &keys);
    bool needsKnown() const;
    bool forward(const QJsonObject &action);
    QJsonObject welcomeShow() const;
    QJsonObject stripped(const QJsonObject &sections, bool withHashes) const;
    static bool trusted(const Peer &p);
    void updatePeerRights();
    void loginFallback();
    void noteHealth();   // nobody logged in on a primary: admin, while its password is still admin
    void sendStations();
    void handleFromPeer(Peer &p, const QJsonObject &msg);
    void handleFromPrimary(const QJsonObject &msg);
    static void send(QTcpSocket *s, const QJsonObject &msg);
    static QVector<QJsonObject> takeMessages(QByteArray &buffer);
    void broadcast(const QJsonObject &msg, const Peer *except = nullptr, bool monitors = true);

    Show *m_show;
    Engine *m_engine;
    Mode m_mode = Mode::Primary;
    State m_state = State::Alone;
    QString m_station, m_sessionName = QStringLiteral("Lumora");
    bool m_hostingOn = false;
    quint16 m_port = kDefaultPort;
    QString m_targetHost;
    quint16 m_targetPort = kDefaultPort;
    QString m_primaryName;

    QString m_user, m_userKey;
    Rights m_rights = Rights::View;   // as the primary granted it (a station in a session)
    QString m_pendingUser, m_pendingKey;

    QTcpServer *m_server = nullptr;
    QVector<Peer *> m_peers;
    QTcpSocket *m_link = nullptr;   // to the primary
    QByteArray m_linkBuffer;
    QString m_challenge;
    QElapsedTimer m_heard;          // since anything came from the primary
    QUdpSocket *m_beacon = nullptr, *m_listen = nullptr;
    QTimer m_beaconTimer, m_retryTimer, m_watchTimer, m_flushTimer, m_liveTimer;
    QVector<Found> m_found;
    QVector<Station> m_stations;

    // The sections as last agreed with the session (what's sent and what's taken back).
    QJsonObject m_known;
    bool m_knownValid = false;
    bool m_applying = false;
    bool m_loadingShow = false;
    Show::Parts m_pending;
    bool m_liveDue = false;
    QElapsedTimer m_lastLive;
    Health m_lastHealth = Health::Off;
    bool m_hostFailed = false;
};

} // namespace lumora
