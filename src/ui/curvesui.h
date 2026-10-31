// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QDialog>
#include <QVector>

class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QTableWidget;

namespace lumora {

class AppContext;
class CurvePreview;

// The show's curves (Setup → Patch → Curves…): their shape, the part of the DMX range they use,
// and where a Snap comes on, with a picture of each.
class CurvesDialog : public QDialog {
    Q_OBJECT
public:
    explicit CurvesDialog(AppContext *ctx, QWidget *parent = nullptr);

private:
    void refreshList();
    void showCurve(int id);
    void apply();
    AppContext *m_ctx;
    QTableWidget *m_list = nullptr;
    QLineEdit *m_name = nullptr;
    QComboBox *m_shape = nullptr;
    QDoubleSpinBox *m_from = nullptr, *m_to = nullptr, *m_snap = nullptr;
    QLabel *m_snapLabel = nullptr, *m_uses = nullptr;
    CurvePreview *m_preview = nullptr;
    int m_current = 0;
    bool m_updating = false;
};

// Curves for every attribute of some fixtures: one row per attribute, a curve for each.
class FixtureCurvesDialog : public QDialog {
    Q_OBJECT
public:
    FixtureCurvesDialog(AppContext *ctx, const QVector<int> &fids, QWidget *parent = nullptr);
};

} // namespace lumora
