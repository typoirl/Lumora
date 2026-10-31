// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QJsonObject>
#include <QString>
#include <QVector>

namespace lumora {

class Show;

// Who may do what, lowest first. Each level can do everything the ones below it can.
//   View      look only
//   Playback  play back: keys, faders, masters, Go
//   Program   the programmer, and store and edit groups, presets, cues, effects, macros, plots…
//   Setup     the patch, show settings and parking
//   Admin     the logins themselves
enum class Rights { View = 0, Playback = 1, Program = 2, Setup = 3, Admin = 4 };
QString rightsName(Rights r);
Rights rightsFromName(const QString &name);
// What changing a section of the show (Show::sectionKeys) takes.
Rights rightsFor(const QString &sectionKey);

// A login. The password is kept only as a salted hash (an empty password is allowed).
struct User {
    QString name;
    Rights rights = Rights::Program;
    QString salt;        // hex
    QString hash;        // hex SHA-256 of salt + password; empty when this station wasn't given it
    bool hasPassword = false;

    QJsonObject toJson(bool withHash = true) const;
    static User fromJson(const QJsonObject &o);
    // The key for a password: what the hash is made of, and what a station keeps to log in again.
    static QString keyFor(const QString &salt, const QString &password);
    bool checkPassword(const QString &password) const { return !hash.isEmpty() && keyFor(salt, password) == hash; }
    void setPassword(const QString &password);
};

// The show's logins (kept in the show file, under "users"). A show without any gets "admin",
// with the password "admin" and Admin rights; so does one that has no Admin it can check.
QVector<User> showUsers(const Show &show);
void setShowUsers(Show &show, const QVector<User> &users, bool markChanged = true);
void ensureUsers(Show &show);
const User *findUser(const QVector<User> &users, const QString &name);   // case doesn't matter

// Logging in from another station without sending the password: the station proves it has the
// key (keyFor) with an HMAC of a random challenge the primary sent.
QString loginProof(const QString &key, const QString &challenge);
QString newChallenge();

} // namespace lumora
