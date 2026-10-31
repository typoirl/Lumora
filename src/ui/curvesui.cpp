// SPDX-License-Identifier: GPL-3.0-or-later
#include "curvesui.h"

#include "appcontext.h"
#include "theme.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

namespace lumora {

// A curve drawn: level asked for across, what goes out up.
class CurvePreview : public QWidget {
public:
    explicit CurvePreview(QWidget *parent = nullptr) : QWidget(parent) { setMinimumSize(220, 180); }
    void setCurve(const Curve &c)
    {
        m_curve = c;
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.fillRect(rect(), QColor(0x12, 0x15, 0x1a));
        const QRectF r = QRectF(rect()).adjusted(28, 10, -10, -22);
        p.setPen(QPen(theme::line, 1));
        for (int i = 0; i <= 4; ++i) {
            const double x = r.left() + r.width() * i / 4.0, y = r.top() + r.height() * i / 4.0;
            p.drawLine(QPointF(x, r.top()), QPointF(x, r.bottom()));
            p.drawLine(QPointF(r.left(), y), QPointF(r.right(), y));
        }
        p.setPen(theme::muted);
        p.setFont(theme::uiFont(8));
        p.drawText(QRectF(r.left(), r.bottom() + 4, r.width(), 14), Qt::AlignLeft, QStringLiteral("0"));
        p.drawText(QRectF(r.left(), r.bottom() + 4, r.width(), 14), Qt::AlignRight, tr("Full"));
        p.drawText(QRectF(0, r.top() - 6, 24, 14), Qt::AlignRight, QStringLiteral("255"));
        p.drawText(QRectF(0, r.bottom() - 8, 24, 14), Qt::AlignRight, QStringLiteral("0"));
        QPainterPath path;
        const int steps = 200;
        for (int i = 0; i <= steps; ++i) {
            const double x = double(i) / steps;
            const QPointF pt(r.left() + r.width() * x, r.bottom() - r.height() * m_curve.apply(x));
            if (i == 0)
                path.moveTo(pt);
            else
                path.lineTo(pt);
        }
        p.setPen(QPen(theme::programmer, 2));
        p.drawPath(path);
    }

private:
    Curve m_curve;
};

namespace {
QDoubleSpinBox *percent(QWidget *parent)
{
    auto *s = new QDoubleSpinBox(parent);
    s->setRange(0, 100);
    s->setDecimals(1);
    s->setSuffix(QStringLiteral(" %"));
    return s;
}

QString shapeLabel(Curve::Shape s)
{
    switch (s) {
    case Curve::Shape::Linear: return QObject::tr("Linear");
    case Curve::Shape::SCurve: return QObject::tr("S curve");
    case Curve::Shape::Inverted: return QObject::tr("Inverted");
    case Curve::Shape::Snap: return QObject::tr("Snap");
    }
    return QString();
}
} // namespace

CurvesDialog::CurvesDialog(AppContext *ctx, QWidget *parent) : QDialog(parent), m_ctx(ctx)
{
    setWindowTitle(tr("Curves"));
    resize(720, 420);
    auto *root = new QVBoxLayout(this);
    auto *note = new QLabel(tr("How fixtures go out on the wire. Give a fixture a curve in the patch (its Curve column), for its "
                               "intensity or any attribute. From and To are the part of the DMX range the curve uses."),
                            this);
    note->setWordWrap(true);
    note->setProperty("role", "muted");
    root->addWidget(note);
    auto *h = new QHBoxLayout;
    root->addLayout(h, 1);

    auto *left = new QVBoxLayout;
    m_list = new QTableWidget(this);
    m_list->setColumnCount(2);
    m_list->setHorizontalHeaderLabels({tr("No."), tr("Curve")});
    m_list->verticalHeader()->hide();
    m_list->horizontalHeader()->setStretchLastSection(true);
    m_list->setColumnWidth(0, 44);
    m_list->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_list->setSelectionMode(QAbstractItemView::SingleSelection);
    m_list->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_list->setShowGrid(false);
    m_list->setMinimumWidth(220);
    left->addWidget(m_list, 1);
    auto *buttons = new QHBoxLayout;
    auto *add = new QPushButton(tr("New"), this);
    auto *remove = new QPushButton(tr("Delete"), this);
    buttons->addWidget(add);
    buttons->addWidget(remove);
    buttons->addStretch(1);
    left->addLayout(buttons);
    h->addLayout(left);

    auto *form = new QFormLayout;
    m_name = new QLineEdit(this);
    m_shape = new QComboBox(this);
    for (Curve::Shape s : {Curve::Shape::Linear, Curve::Shape::SCurve, Curve::Shape::Inverted, Curve::Shape::Snap})
        m_shape->addItem(shapeLabel(s), int(s));
    m_from = percent(this);
    m_to = percent(this);
    m_snap = percent(this);
    m_from->setToolTip(tr("What 0 sends: the bottom of the DMX range this curve uses"));
    m_to->setToolTip(tr("What full sends: the top of the DMX range this curve uses"));
    m_snap->setToolTip(tr("The level a Snap comes on at"));
    form->addRow(tr("Name"), m_name);
    form->addRow(tr("Shape"), m_shape);
    form->addRow(tr("From"), m_from);
    form->addRow(tr("To"), m_to);
    m_snapLabel = new QLabel(tr("On at"), this);
    form->addRow(m_snapLabel, m_snap);
    m_preview = new CurvePreview(this);
    form->addRow(m_preview);
    m_uses = new QLabel(this);
    m_uses->setProperty("role", "muted");
    form->addRow(m_uses);
    h->addLayout(form, 1);

    auto *close = new QDialogButtonBox(QDialogButtonBox::Close, this);
    root->addWidget(close);
    connect(close, &QDialogButtonBox::rejected, this, &QDialog::accept);

    connect(m_list, &QTableWidget::currentCellChanged, this, [this](int row) {
        if (!m_updating && row >= 0 && m_list->item(row, 0))
            showCurve(m_list->item(row, 0)->text().toInt());
    });
    connect(m_name, &QLineEdit::editingFinished, this, &CurvesDialog::apply);
    connect(m_shape, &QComboBox::activated, this, &CurvesDialog::apply);
    for (QDoubleSpinBox *s : {m_from, m_to, m_snap})
        connect(s, &QDoubleSpinBox::valueChanged, this, &CurvesDialog::apply);
    connect(add, &QPushButton::clicked, this, [this]() {
        Curve c;
        c.id = m_ctx->show->nextFreeCurve();
        c.name = tr("Curve %1").arg(c.id);
        m_ctx->show->setCurve(c);
        m_current = c.id;
        refreshList();
    });
    connect(remove, &QPushButton::clicked, this, [this]() {
        if (!m_current)
            return;
        m_ctx->show->deleteCurve(m_current);
        m_current = 0;
        refreshList();
    });
    refreshList();
}

void CurvesDialog::refreshList()
{
    m_updating = true;
    const QMap<int, Curve> &curves = m_ctx->show->curves();
    m_list->setRowCount(int(curves.size()));
    int row = 0, select = 0;
    for (const Curve &c : curves) {
        m_list->setItem(row, 0, new QTableWidgetItem(QString::number(c.id)));
        m_list->setItem(row, 1, new QTableWidgetItem(c.name));
        if (c.id == m_current)
            select = row;
        ++row;
    }
    m_updating = false;
    if (!curves.isEmpty()) {
        m_list->setCurrentCell(select, 1);
        showCurve(m_list->item(select, 0)->text().toInt());
    } else {
        showCurve(0);
    }
}

void CurvesDialog::showCurve(int id)
{
    m_current = id;
    const Curve *c = m_ctx->show->curve(id);
    m_updating = true;
    for (QWidget *w : std::initializer_list<QWidget *>{m_name, m_shape, m_from, m_to, m_snap})
        w->setEnabled(c);
    if (c) {
        m_name->setText(c->name);
        m_shape->setCurrentIndex(m_shape->findData(int(c->shape)));
        m_from->setValue(c->from * 100.0);
        m_to->setValue(c->to * 100.0);
        m_snap->setValue(c->snapAt * 100.0);
        m_preview->setCurve(*c);
        int uses = 0;
        for (const Fixture &f : m_ctx->show->fixtures())
            uses += f.curves.values().contains(id) ? 1 : 0;
        m_uses->setText(uses ? tr("Used by %1").arg(countOf(uses, tr("fixture"), tr("fixtures"))) : tr("Not used yet"));
    }
    const bool snap = c && c->shape == Curve::Shape::Snap;
    m_snap->setVisible(snap);
    m_snapLabel->setVisible(snap);
    m_updating = false;
}

void CurvesDialog::apply()
{
    if (m_updating || !m_current)
        return;
    const Curve *cur = m_ctx->show->curve(m_current);
    if (!cur)
        return;
    Curve c = *cur;
    c.name = m_name->text().trimmed().isEmpty() ? c.name : m_name->text().trimmed();
    c.shape = Curve::Shape(m_shape->currentData().toInt());
    c.from = m_from->value() / 100.0;
    c.to = m_to->value() / 100.0;
    c.snapAt = m_snap->value() / 100.0;
    m_ctx->show->setCurve(c);
    if (QTableWidgetItem *it = m_list->item(m_list->currentRow(), 1))
        it->setText(c.name);
    m_preview->setCurve(c);
    const bool snap = c.shape == Curve::Shape::Snap;
    m_snap->setVisible(snap);
    m_snapLabel->setVisible(snap);
}

FixtureCurvesDialog::FixtureCurvesDialog(AppContext *ctx, const QVector<int> &fids, QWidget *parent) : QDialog(parent)
{
    setWindowTitle(fids.size() == 1 ? tr("Curves of fixture %1").arg(fids.first())
                                    : tr("Curves of %1").arg(countOf(int(fids.size()), tr("fixture"), tr("fixtures"))));
    resize(460, 480);
    Show *show = ctx->show;
    // Every attribute the fixtures have (their subfixtures' too), intensity first.
    QStringList attrs;
    for (int fid : fids)
        for (int id : QVector<int>{fid} + show->cellsOf(fid))
            if (const FixtureMode *m = show->fixtureMode(id))
                for (const ChannelDef &c : m->channels)
                    if (!attrs.contains(c.attribute))
                        attrs << c.attribute;
    attrs.removeAll(QStringLiteral("Dimmer"));
    attrs.prepend(QStringLiteral("Dimmer"));
    auto *v = new QVBoxLayout(this);
    auto *table = new QTableWidget(int(attrs.size()), 2, this);
    table->setHorizontalHeaderLabels({tr("Attribute"), tr("Curve")});
    table->verticalHeader()->hide();
    table->horizontalHeader()->setStretchLastSection(true);
    table->setColumnWidth(0, 180);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setShowGrid(false);
    for (int r = 0; r < attrs.size(); ++r) {
        const QString a = attrs[r];
        table->setItem(r, 0, new QTableWidgetItem(a == QLatin1String("Dimmer") ? tr("Intensity") : attributeLabel(a)));
        auto *combo = new QComboBox(table);
        combo->addItem(tr("Linear (none)"), 0);
        for (const Curve &c : show->curves())
            combo->addItem(QStringLiteral("%1  %2").arg(c.id).arg(c.name), c.id);
        // What the first fixture has; several that differ show the first's.
        const Curve *now = show->curveFor(fids.first(), a);
        combo->setCurrentIndex(std::max(0, combo->findData(now ? now->id : 0)));
        connect(combo, &QComboBox::activated, this, [show, fids, a, combo]() {
            show->setFixtureCurve(fids, a, combo->currentData().toInt());
        });
        table->setCellWidget(r, 1, combo);
    }
    v->addWidget(table, 1);
    auto *close = new QDialogButtonBox(QDialogButtonBox::Close, this);
    v->addWidget(close);
    connect(close, &QDialogButtonBox::rejected, this, &QDialog::accept);
}

} // namespace lumora
