// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "paneloptions.h"

#include <QStringList>
#include <QWidget>

class QComboBox;
class QGridLayout;
class QScrollArea;
class QPushButton;
class QSpinBox;
class QStackedLayout;

namespace lumora {

class AppContext;
class GridCanvas;

// The playback grid: a run of groups down the side, a run of presets from one pool across the
// top. Tap a cell to play that group at that preset (tap it again to let it go); tap a preset's
// heading to play it on every group, a group's label to let its row go. Colors show as they look,
// gobos as their pictures, the rest by name. A new grid asks which groups and presets it shows;
// right-click its tab to change them.
class PlaybackGrid : public QWidget, public PanelOptions {
    Q_OBJECT
public:
    explicit PlaybackGrid(AppContext *ctx, QWidget *parent = nullptr);

    QJsonObject saveOptions() const override;
    void loadOptions(const QJsonObject &o) override;
    void buildOptions(QuickEditor *editor) override;

    struct Layout {
        int groupFrom = 1, groupTo = 6;
        int presetType = 4;   // Color
        int presetFrom = 1, presetTo = 14;
    };

private:
    void showSetup(bool on);
    void applySetup();
    AppContext *m_ctx;
    Layout m_layout;
    bool m_configured = false;
    QStackedLayout *m_stack = nullptr;
    QWidget *m_setup = nullptr;
    GridCanvas *m_canvas = nullptr;
    QSpinBox *m_gFrom = nullptr, *m_gTo = nullptr, *m_pFrom = nullptr, *m_pTo = nullptr;
    QComboBox *m_pool = nullptr;
};

// Playback Grid Controls: the fade and delay the playback grid plays with (from and to, laid out
// across each group like a blueprint line's), the spread it uses, and letting everything go.
class PlaybackControls : public QWidget {
    Q_OBJECT
public:
    explicit PlaybackControls(AppContext *ctx, QWidget *parent = nullptr);
    QSize sizeHint() const override;

protected:
    void resizeEvent(QResizeEvent *ev) override;

private:
    void refresh();
    void relayout();
    QScrollArea *m_scroll = nullptr;
    QWidget *m_body = nullptr;
    QGridLayout *m_grid = nullptr;
    QWidget *m_blocks[6] = {};   // fade from, fade to, delay from, delay to, spread, buttons
    int m_mode = -1;
    AppContext *m_ctx;
    struct Row {
        QVector<QPushButton *> presets;   // 0, 1, 3
        QPushButton *custom = nullptr;
    };
    Row m_rows[4];   // fade from, fade to, delay from, delay to
    QComboBox *m_spread = nullptr;
    QPushButton *m_load = nullptr, *m_take = nullptr, *m_cancel = nullptr;
    QStringList m_spreadItems;
    bool m_updating = false;
};

} // namespace lumora
