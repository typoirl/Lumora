// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QJsonObject>
#include <QMap>
#include <QString>

namespace lumora {

// A curve: how a fixture's attribute goes out on the wire. Set per fixture in the patch (for
// its intensity, or any attribute); the programmer, cues and the screen keep the level asked
// for, and the curve shapes what's sent.
//
//   Linear    as asked
//   S curve   gentle at both ends, quicker through the middle
//   Inverted  backwards: 0 sends the top, full sends the bottom
//   Snap      off below the snap point, full from it on
//
// The output runs from `from` to `to` (0–1 of the channel's DMX), so a curve can use part of
// the range: a fixture that only lights from 10 %, a fan that shouldn't go above 80 %.
struct Curve {
    enum class Shape { Linear, SCurve, Inverted, Snap };
    int id = 0;
    QString name;
    Shape shape = Shape::Linear;
    double from = 0.0;        // what 0 sends (0–1)
    double to = 1.0;          // what full sends (0–1)
    double snapAt = 0.5;      // Snap: the level it comes on at (0–1)

    double apply(double x) const;
    QJsonObject toJson() const;
    static Curve fromJson(const QJsonObject &o);
    static QString shapeName(Shape s);
    static Shape shapeFromName(const QString &name);
    // What a new show has: 1 Linear, 2 S curve, 3 Inverted, 4 Snap, 5 On at 10 %.
    static QMap<int, Curve> builtIns();
};

} // namespace lumora
