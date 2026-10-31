// SPDX-License-Identifier: GPL-3.0-or-later
#include "users.h"

#include "show.h"

#include <QCryptographicHash>
#include <QJsonArray>
#include <QMessageAuthenticationCode>
#include <QRandomGenerator>

namespace lumora {

namespace {
QString randomHex(int bytes)
{
    QByteArray b(bytes, Qt::Uninitialized);
    for (int i = 0; i < bytes; ++i)
        b[i] = char(QRandomGenerator::system()->bounded(256));
    return QString::fromLatin1(b.toHex());
}
} // namespace

QString rightsName(Rights r)
{
    switch (r) {
    case Rights::View: return QObject::tr("View");
    case Rights::Playback: return QObject::tr("Playback");
    case Rights::Program: return QObject::tr("Program");
    case Rights::Setup: return QObject::tr("Setup");
    case Rights::Admin: return QObject::tr("Admin");
    }
    return QString();
}

Rights rightsFromName(const QString &name)
{
    const QString n = name.toLower();
    if (n == QLatin1String("view")) return Rights::View;
    if (n == QLatin1String("playback")) return Rights::Playback;
    if (n == QLatin1String("setup")) return Rights::Setup;
    if (n == QLatin1String("admin")) return Rights::Admin;
    return Rights::Program;
}

Rights rightsFor(const QString &k)
{
    if (k == QLatin1String("users"))
        return Rights::Admin;
    if (k == QLatin1String("playbackGrid"))
        return Rights::Playback;   // the playback grid's fades, delays and spread
    static const QStringList setup = {"fixtureTypes", "patch", "defaults", "settings", "name", "parked", "curves"};
    static const QStringList program = {"groups", "presets", "sequences", "executors", "pages", "rateMasters", "effects",
                                        "shapes", "views", "spreads", "macros", "plots", "images"};
    if (setup.contains(k))
        return Rights::Setup;
    if (program.contains(k))
        return Rights::Program;
    return Rights::Setup;   // other show-wide sections (MIDI, OSC mappings…)
}

QJsonObject User::toJson(bool withHash) const
{
    // The rights by their English name: the file reads the same in any language.
    static const char *names[] = {"view", "playback", "program", "setup", "admin"};
    QJsonObject o{{"name", name}, {"rights", QString::fromLatin1(names[int(rights)])}, {"salt", salt}, {"password", hasPassword}};
    if (withHash)
        o["hash"] = hash;
    return o;
}

User User::fromJson(const QJsonObject &o)
{
    User u;
    u.name = o["name"].toString().trimmed();
    u.rights = rightsFromName(o["rights"].toString());
    u.salt = o["salt"].toString();
    u.hash = o["hash"].toString();
    u.hasPassword = o["password"].toBool(true);
    return u;
}

QString User::keyFor(const QString &salt, const QString &password)
{
    return QString::fromLatin1(QCryptographicHash::hash((salt + password).toUtf8(), QCryptographicHash::Sha256).toHex());
}

void User::setPassword(const QString &password)
{
    salt = randomHex(16);
    hash = keyFor(salt, password);
    hasPassword = !password.isEmpty();
}

QVector<User> showUsers(const Show &show)
{
    QVector<User> out;
    for (const QJsonValue &v : show.extra(QStringLiteral("users"))["list"].toArray()) {
        const User u = User::fromJson(v.toObject());
        if (!u.name.isEmpty() && !findUser(out, u.name))
            out << u;
    }
    return out;
}

void setShowUsers(Show &show, const QVector<User> &users, bool markChanged)
{
    QJsonArray list;
    for (const User &u : users)
        list.append(u.toJson());
    show.setExtra(QStringLiteral("users"), QJsonObject{{"list", list}}, markChanged);
}

void ensureUsers(Show &show)
{
    QVector<User> users = showUsers(show);
    for (const User &u : users)
        if (u.rights == Rights::Admin && !u.hash.isEmpty())
            return;
    // No Admin this station can check (a new show, or one saved on a client): admin / admin.
    User admin;
    admin.name = QStringLiteral("admin");
    admin.rights = Rights::Admin;
    admin.setPassword(QStringLiteral("admin"));
    bool replaced = false;
    for (User &u : users)
        if (u.name.compare(admin.name, Qt::CaseInsensitive) == 0) {
            u = admin;
            replaced = true;
        }
    if (!replaced)
        users.prepend(admin);
    setShowUsers(show, users, false);
}

const User *findUser(const QVector<User> &users, const QString &name)
{
    for (const User &u : users)
        if (u.name.compare(name.trimmed(), Qt::CaseInsensitive) == 0)
            return &u;
    return nullptr;
}

QString loginProof(const QString &key, const QString &challenge)
{
    return QString::fromLatin1(QMessageAuthenticationCode::hash(challenge.toUtf8(), key.toUtf8(), QCryptographicHash::Sha256).toHex());
}

QString newChallenge()
{
    return randomHex(16);
}

} // namespace lumora
