// SPDX-License-Identifier: GPL-3.0-or-later
#include "curves.h"

#include <QObject>

#include <algorithm>

namespace lumora {

double Curve::apply(double x) const
{
    x = std::clamp(x, 0.0, 1.0);
    double f = x;
    switch (shape) {
    case Shape::Linear: f = x; break;
    case Shape::SCurve: f = x * x * (3.0 - 2.0 * x); break;
    case Shape::Inverted: f = 1.0 - x; break;
    case Shape::Snap: f = x > 0.0 && x >= snapAt - 1e-9 ? 1.0 : 0.0; break;
    }
    return std::clamp(from + (to - from) * f, 0.0, 1.0);
}

QString Curve::shapeName(Shape s)
{
    switch (s) {
    case Shape::Linear: return QStringLiteral("linear");
    case Shape::SCurve: return QStringLiteral("scurve");
    case Shape::Inverted: return QStringLiteral("inverted");
    case Shape::Snap: return QStringLiteral("snap");
    }
    return QStringLiteral("linear");
}

Curve::Shape Curve::shapeFromName(const QString &name)
{
    const QString n = name.toLower();
    if (n == QLatin1String("scurve")) return Shape::SCurve;
    if (n == QLatin1String("inverted")) return Shape::Inverted;
    if (n == QLatin1String("snap")) return Shape::Snap;
    return Shape::Linear;
}

QJsonObject Curve::toJson() const
{
    QJsonObject o{{"id", id}, {"name", name}, {"shape", shapeName(shape)}, {"from", from}, {"to", to}};
    if (shape == Shape::Snap)
        o["snapAt"] = snapAt;
    return o;
}

Curve Curve::fromJson(const QJsonObject &o)
{
    Curve c;
    c.id = o["id"].toInt();
    c.name = o["name"].toString();
    c.shape = shapeFromName(o["shape"].toString());
    c.from = std::clamp(o["from"].toDouble(0.0), 0.0, 1.0);
    c.to = std::clamp(o["to"].toDouble(1.0), 0.0, 1.0);
    c.snapAt = std::clamp(o["snapAt"].toDouble(0.5), 0.0, 1.0);
    return c;
}

QMap<int, Curve> Curve::builtIns()
{
    QMap<int, Curve> m;
    auto add = [&](int id, const QString &name, Shape shape, double snapAt = 0.5) {
        Curve c;
        c.id = id;
        c.name = name;
        c.shape = shape;
        c.snapAt = snapAt;
        m.insert(id, c);
    };
    add(1, QObject::tr("Linear"), Shape::Linear);
    add(2, QObject::tr("S curve"), Shape::SCurve);
    add(3, QObject::tr("Inverted"), Shape::Inverted);
    add(4, QObject::tr("Snap"), Shape::Snap);
    add(5, QObject::tr("On at 10 %"), Shape::Snap, 0.1);
    return m;
}

} // namespace lumora
