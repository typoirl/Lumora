// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "types.h"

#include <QColor>
#include <QFont>
#include <QString>

class QApplication;

namespace lumora::theme {

// Base surfaces: a neutral graphite (only a touch cool) that stays readable in a dark booth.
inline const QColor bg{0x17, 0x18, 0x19};
inline const QColor panel{0x20, 0x21, 0x23};
inline const QColor raised{0x2b, 0x2c, 0x2f};
inline const QColor line{0x39, 0x3a, 0x3d};
inline const QColor text{0xe2, 0xe3, 0xe5};
inline const QColor muted{0x94, 0x96, 0x9a};
inline const QColor faint{0x5d, 0x5f, 0x62};

// State colors carry meaning, nothing else uses them.
inline const QColor live{0xf0, 0xb5, 0x4a};        // tungsten: on stage now
inline const QColor programmer{0xef, 0x6b, 0x5b};  // programmer values, not stored yet
inline const QColor learn{0xf0, 0x62, 0xc0};       // MIDI learn is listening
// Toggled on, picked, selected: a button that's on, the selected tab or fixture, the current page.
inline const QColor active{0x4f, 0x9b, 0xf5};
inline const QColor activeBg{0x1d, 0x2c, 0x42};     // behind something toggled on

QColor featureColor(Feature f);
QColor presetTypeColor(int type);
QColor mix(const QColor &a, const QColor &b, double t);   // t = 0 → a, 1 → b

QFont uiFont(int pointSize = 10, int weight = QFont::Normal);
void apply(QApplication &app);

} // namespace lumora::theme
