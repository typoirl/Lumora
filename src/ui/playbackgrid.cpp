// SPDX-License-Identifier: GPL-3.0-or-later
#include "playbackgrid.h"

#include "appcontext.h"
#include "media.h"
#include "quickedit.h"
#include "theme.h"
#include "uiutil.h"

#include <QComboBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QStackedLayout>
#include <QVBoxLayout>

#include <cmath>

namespace lumora {

namespace {
const QList<int> kPools = {1, 2, 3, 4, 5, 6, 7, kPresetTypeAll};

// A color's arrow or cross is drawn in black or white, whichever reads on it.
QColor inkOn(const QColor &c)
{
    return c.isValid() && c.lightnessF() > 0.55 ? QColor(0x10, 0x10, 0x10) : QColor(0xf4, 0xf4, 0xf4);
}
} // namespace

// The grid itself, painted: preset headings along the top (a name over an arrow tile), group
// labels down the left, a cell for each.
class GridCanvas : public QWidget {
public:
    GridCanvas(AppContext *ctx, QWidget *parent) : QWidget(parent), m_ctx(ctx)
    {
        setMouseTracking(true);
        setAttribute(Qt::WA_OpaquePaintEvent);
        onShowChanged(this, ctx->show, [this](Show::Parts p) {
            // A preset, its gobo or the fixture types changed: draw the pictures again.
            if (p & (Show::PresetsPart | Show::ImagesPart | Show::PatchPart | Show::GroupsPart))
                m_images.clear();
            if (p & (Show::ExecutorsPart | Show::PresetsPart | Show::GroupsPart | Show::ImagesPart | Show::PatchPart))
                update();
        });
    }
    void setLayout(const PlaybackGrid::Layout &l)
    {
        m_l = l;
        m_images.clear();
        update();
    }

protected:
    int cols() const { return std::max(1, m_l.presetTo - m_l.presetFrom + 1); }
    QString groupName(int id) const
    {
        const Group *g = m_ctx->show->group(id);
        return g && !g->name.isEmpty() ? g->name : tr("Group %1").arg(id);
    }
    int rows() const { return std::max(1, m_l.groupTo - m_l.groupFrom + 1); }
    // The arrow tiles (a preset on every group) only with more than one group to play it on.
    bool heads() const { return rows() > 1; }
    // The cell size that fits, the label column and heading row around it.
    void metrics(int *cell, int *labelW, int *headH) const
    {
        // As wide as the longest group name needs (and no wider).
        int lw = 40;
        const QFontMetrics fm(theme::uiFont(10, QFont::DemiBold));
        for (int g = m_l.groupFrom; g <= m_l.groupTo; ++g)
            lw = std::max(lw, fm.horizontalAdvance(groupName(g)) + 22);
        lw = std::min(lw, std::max(60, width() / 3));
        const int avW = (width() - lw - 16) / cols();
        const int avH = (height() - 16 - 18) / (rows() + (heads() ? 1 : 0));
        int c = std::clamp(std::min(avW, avH), 22, 110);
        *cell = c;
        *labelW = lw;
        *headH = heads() ? c + 18 : 18;   // the name, over the arrow tile when there is one
    }
    QRect cellRect(int row, int col) const   // row -1: the heading tiles; col -1: the labels
    {
        int c, lw, hh;
        metrics(&c, &lw, &hh);
        const int x0 = 8 + lw, y0 = 8 + hh;
        if (row < 0)
            return QRect(x0 + col * c, 8 + 18, c - 3, c - 3);
        if (col < 0)
            return QRect(8, y0 + row * c, lw - 6, c - 3);
        return QRect(x0 + col * c, y0 + row * c, c - 3, c - 3);
    }
    void hitTest(const QPoint &p, int *row, int *col) const
    {
        *row = -2;
        *col = -2;
        for (int r = heads() ? -1 : 0; r < rows(); ++r)
            for (int c = -1; c < cols(); ++c)
                if ((r >= 0 || c >= 0) && cellRect(r, c).contains(p)) {
                    *row = r;
                    *col = c;
                    return;
                }
    }
    QVector<int> withCells(const QVector<int> &fids) const
    {
        QVector<int> out = fids;
        for (int fid : fids)
            out += m_ctx->show->cellsOf(fid);
        return out;
    }
    // A gobo as the row's group shows it (their own fixture types' pictures), kept until a
    // preset, a group or the patch changes.
    QImage goboOf(const Preset &p, const Group &g)
    {
        const qint64 key = (qint64(g.id) << 32) | quint32(p.id);
        auto it = m_images.find(key);
        if (it == m_images.end())
            it = m_images.insert(key, presetImage(m_ctx->show, p, withCells(g.fixtures)));
        return *it;
    }

    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.fillRect(rect(), QColor(0x14, 0x17, 0x1c));
        Show *show = m_ctx->show;
        int cs, lw, hh;
        metrics(&cs, &lw, &hh);
        const bool color = m_l.presetType == int(Feature::Color);

        // Headings: the preset's name over a tile with an arrow (tap: every group).
        for (int c = 0; c < cols(); ++c) {
            const Preset *pr = show->preset(m_l.presetType, m_l.presetFrom + c);
            const QRect t = cellRect(-1, c);
            p.setPen(pr ? theme::text : theme::faint);
            const QString name = pr ? (pr->name.isEmpty() ? QString::number(pr->id) : pr->name) : QString::number(m_l.presetFrom + c);
            // The name whole where a smaller size fits it (Sea Green over a narrow tile).
            int pt = cs >= 50 ? 8 : 7;
            p.setFont(theme::uiFont(pt));
            while (pt > 5 && p.fontMetrics().horizontalAdvance(name) > t.width() + 4)
                p.setFont(theme::uiFont(--pt));
            p.drawText(QRect(t.left() - 2, 8, t.width() + 4, 17), Qt::AlignHCenter | Qt::AlignBottom,
                       p.fontMetrics().elidedText(name, Qt::ElideRight, t.width() + 4));
            if (!heads())
                continue;   // one group: just the names over its row
            const QColor sw = pr ? presetSwatch(*pr) : QColor();
            p.setPen(Qt::NoPen);
            if (!sw.isValid() && color && pr && !pr->effects.isEmpty()) {
                QLinearGradient grad(t.topLeft(), t.topRight());
                for (int k = 0; k <= 6; ++k)
                    grad.setColorAt(k / 6.0, QColor::fromHsvF(k / 6.0 * 0.83, 1.0, 1.0));
                p.setBrush(grad);
            } else {
                p.setBrush(sw.isValid() ? sw : theme::raised);
            }
            p.drawRect(t);
            if (pr) {
                // A down arrow.
                const QColor ink = sw.isValid() ? inkOn(sw) : theme::text;
                const QPointF cpt = QRectF(t).center();
                const double a = t.width() * 0.22;
                p.setPen(QPen(ink, std::max(2.0, t.width() / 16.0), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                p.drawLine(QPointF(cpt.x(), cpt.y() - a), QPointF(cpt.x(), cpt.y() + a));
                p.drawLine(QPointF(cpt.x() - a * 0.7, cpt.y() + a * 0.3), QPointF(cpt.x(), cpt.y() + a));
                p.drawLine(QPointF(cpt.x() + a * 0.7, cpt.y() + a * 0.3), QPointF(cpt.x(), cpt.y() + a));
            }
        }
        // Group labels down the left (tap: let the row go).
        for (int r = 0; r < rows(); ++r) {
            const Group *g = show->group(m_l.groupFrom + r);
            const QRect t = cellRect(r, -1);
            const bool any = g && show->gridActive(g->id, m_l.presetType);
            p.setPen(QPen(any ? theme::live : theme::line, 1));
            p.setBrush(theme::panel);
            p.drawRoundedRect(QRectF(t).adjusted(0.5, 0.5, -0.5, -0.5), 4, 4);
            p.setFont(theme::uiFont(10, QFont::DemiBold));
            p.setPen(g ? theme::text : theme::faint);
            p.drawText(t.adjusted(8, 0, -4, 0), Qt::AlignVCenter | Qt::AlignLeft,
                       p.fontMetrics().elidedText(groupName(m_l.groupFrom + r), Qt::ElideRight, t.width() - 12));
        }
        // Cells.
        for (int r = 0; r < rows(); ++r) {
            const Group *g = show->group(m_l.groupFrom + r);
            const int active = g ? show->gridActive(g->id, m_l.presetType) : 0;
            for (int c = 0; c < cols(); ++c) {
                const Preset *pr = show->preset(m_l.presetType, m_l.presetFrom + c);
                const QRect t = cellRect(r, c);
                if (!pr || !g) {
                    p.setPen(QPen(theme::line, 1, Qt::DotLine));
                    p.setBrush(Qt::NoBrush);
                    p.drawRect(QRectF(t).adjusted(0.5, 0.5, -0.5, -0.5));
                    continue;
                }
                const QColor sw = presetSwatch(*pr);
                if (color || sw.isValid()) {
                    p.setPen(Qt::NoPen);
                    if (sw.isValid()) {
                        p.setBrush(sw);
                    } else if (!pr->effects.isEmpty()) {   // a color effect: a rainbow
                        QLinearGradient grad(t.topLeft(), t.bottomRight());
                        for (int k = 0; k <= 6; ++k)
                            grad.setColorAt(k / 6.0, QColor::fromHsvF(k / 6.0 * 0.83, 1.0, 1.0));
                        p.setBrush(grad);
                    } else {
                        p.setBrush(theme::raised);
                    }
                    p.drawRect(t);
                    if (!sw.isValid()) {
                        p.setFont(theme::uiFont(7));
                        p.setPen(QColor(0x10, 0x10, 0x10));
                        p.drawText(t.adjusted(2, 2, -2, -2), Qt::AlignCenter | Qt::TextWordWrap, pr->name);
                    }
                } else {
                    p.setPen(QPen(theme::line, 1));
                    p.setBrush(theme::raised);
                    p.drawRoundedRect(QRectF(t).adjusted(0.5, 0.5, -0.5, -0.5), 4, 4);
                    const QImage img = m_l.presetType == int(Feature::Gobo) ? goboOf(*pr, *g) : QImage();
                    QRect textRect = t.adjusted(3, 2, -3, -2);
                    if (!img.isNull()) {
                        const int sz = int(t.height() * 0.62);
                        p.drawPixmap(QRect(t.center().x() - sz / 2, t.top() + 3, sz, sz), goboPixmap(img, sz));
                        textRect.setTop(t.top() + 3 + sz);
                    }
                    p.setFont(theme::uiFont(cs >= 56 ? 8 : 7));
                    p.setPen(theme::text);
                    p.drawText(textRect, (img.isNull() ? Qt::AlignCenter : Qt::AlignHCenter | Qt::AlignTop) | Qt::TextWordWrap,
                               pr->name.isEmpty() ? QString::number(pr->id) : pr->name);
                }
                // Loaded (Load, then Take): a blue frame; a playing cell marked to let go, dashed.
                const int pending = show->gridPending(g->id, m_l.presetType);
                if (pending == pr->id || (pending < 0 && active == pr->id)) {
                    p.setBrush(Qt::NoBrush);
                    p.setPen(QPen(QColor(0x3d, 0x8b, 0xff), 3, pending < 0 ? Qt::DashLine : Qt::SolidLine));
                    p.drawRect(QRectF(t).adjusted(1.5, 1.5, -1.5, -1.5));
                    if (pending > 0) {
                        const double d = t.width() * 0.3;
                        p.setPen(Qt::NoPen);
                        p.setBrush(QColor(0x3d, 0x8b, 0xff));
                        p.drawEllipse(QRectF(QRectF(t).center().x() - d / 2, QRectF(t).center().y() - d / 2, d, d));
                    }
                }
                if (active == pr->id) {
                    // The indicator: a dark disc with a cross in the cell's color.
                    const QColor ink = sw.isValid() ? sw : theme::live;
                    const double d = t.width() * 0.62;
                    const QRectF disc(QRectF(t).center().x() - d / 2, QRectF(t).center().y() - d / 2, d, d);
                    p.setPen(QPen(QColor(0x0c, 0x0c, 0x0c), 1));
                    p.setBrush(QColor(0x0c, 0x0c, 0x0c));
                    p.drawEllipse(disc);
                    const double a = d * 0.2;
                    const QPointF cpt = disc.center();
                    // A dark color's cross would vanish on the disc: those get a light one.
                    const double luma = 0.299 * ink.redF() + 0.587 * ink.greenF() + 0.114 * ink.blueF();
                    p.setPen(QPen(luma < 0.35 ? theme::text : ink, std::max(2.0, d / 9.0), Qt::SolidLine, Qt::RoundCap));
                    p.drawLine(cpt + QPointF(-a, -a), cpt + QPointF(a, a));
                    p.drawLine(cpt + QPointF(-a, a), cpt + QPointF(a, -a));
                }
            }
        }
    }

    void mousePressEvent(QMouseEvent *ev) override
    {
        if (ev->button() != Qt::LeftButton)
            return;
        int r, c;
        hitTest(ev->position().toPoint(), &r, &c);
        Show *show = m_ctx->show;
        if (r >= 0 && c >= 0) {
            const int g = m_l.groupFrom + r, pid = m_l.presetFrom + c;
            if (show->group(g) && show->preset(m_l.presetType, pid))
                show->gridPress(g, m_l.presetType, pid);
        } else if (r == -1 && c >= 0) {
            // A heading: that preset on every group; again (all on it already), every group lets go.
            const int pid = m_l.presetFrom + c;
            if (!show->preset(m_l.presetType, pid))
                return;
            bool all = true;
            for (int g = m_l.groupFrom; g <= m_l.groupTo; ++g)
                if (show->group(g) && show->gridActive(g, m_l.presetType) != pid)
                    all = false;
            for (int g = m_l.groupFrom; g <= m_l.groupTo; ++g)
                if (show->group(g)) {
                    if (all)
                        show->gridRelease(g, m_l.presetType);
                    else if (show->gridActive(g, m_l.presetType) != pid)
                        show->gridPress(g, m_l.presetType, pid);
                }
        } else if (c == -1 && r >= 0) {
            show->gridRelease(m_l.groupFrom + r, m_l.presetType);
        }
        update();
    }

    bool event(QEvent *ev) override
    {
        if (ev->type() == QEvent::ToolTip) {
            auto *he = static_cast<QHelpEvent *>(ev);
            int r, c;
            hitTest(he->pos(), &r, &c);
            QString tip;
            const Preset *pr = c >= 0 ? m_ctx->show->preset(m_l.presetType, m_l.presetFrom + c) : nullptr;
            const Group *g = r >= 0 ? m_ctx->show->group(m_l.groupFrom + r) : nullptr;
            if (pr && g)
                tip = tr("%1 at %2 (Tap Again to Release)").arg(g->name, pr->name);
            else if (pr && r == -1)
                tip = tr("%1 on Every Group").arg(pr->name);
            else if (g && c == -1)
                tip = tr("Release %1").arg(g->name);
            if (!tip.isEmpty())
                setToolTip(tip);
        }
        return QWidget::event(ev);
    }

private:
    AppContext *m_ctx;
    PlaybackGrid::Layout m_l;
    QHash<qint64, QImage> m_images;
};

// ===========================================================================

PlaybackGrid::PlaybackGrid(AppContext *ctx, QWidget *parent) : QWidget(parent), m_ctx(ctx)
{
    m_stack = new QStackedLayout(this);
    m_canvas = new GridCanvas(ctx, this);

    // Setting it up: which groups and which presets.
    m_setup = new QWidget(this);
    auto *v = new QVBoxLayout(m_setup);
    v->setContentsMargins(18, 14, 18, 14);
    auto *title = new QLabel(tr("Playback Grid"), m_setup);
    title->setProperty("role", "title");
    v->addWidget(title);
    auto *help = new QLabel(tr("Groups go down the side and presets across the top. Tap a cell to play that group at that preset; "
                               "tap it again to let it go. It uses no executor or sequence."),
                            m_setup);
    help->setWordWrap(true);
    help->setProperty("role", "muted");
    v->addWidget(help);
    auto *form = new QFormLayout;
    auto range = [this](QSpinBox **from, QSpinBox **to) {
        auto *row = new QHBoxLayout;
        *from = new QSpinBox(m_setup);
        *to = new QSpinBox(m_setup);
        for (QSpinBox *s : {*from, *to})
            s->setRange(1, 9999);
        row->addWidget(*from);
        row->addWidget(new QLabel(tr("Thru"), m_setup));
        row->addWidget(*to);
        row->addStretch(1);
        return row;
    };
    form->addRow(tr("Groups"), range(&m_gFrom, &m_gTo));
    m_pool = new QComboBox(m_setup);
    for (int t : kPools)
        m_pool->addItem(presetTypeName(t), t);
    form->addRow(tr("Preset Pool"), m_pool);
    form->addRow(tr("Presets"), range(&m_pFrom, &m_pTo));
    v->addLayout(form);
    auto *make = new QPushButton(tr("Make the Grid"), m_setup);
    make->setProperty("role", "primary");
    auto *row = new QHBoxLayout;
    row->addWidget(make);
    row->addStretch(1);
    v->addLayout(row);
    v->addStretch(1);
    connect(make, &QPushButton::clicked, this, &PlaybackGrid::applySetup);
    // Picking a pool fills in its presets.
    connect(m_pool, &QComboBox::activated, this, [this]() {
        const auto &ps = m_ctx->show->presets(m_pool->currentData().toInt());
        if (!ps.isEmpty()) {
            m_pFrom->setValue(ps.first().id);
            m_pTo->setValue(std::min(ps.last().id, ps.first().id + 23));
        }
    });

    m_stack->addWidget(m_setup);
    m_stack->addWidget(m_canvas);
    // A new grid: the show's groups and its color presets, to start from.
    const auto groups = ctx->show->groups();
    if (!groups.isEmpty()) {
        m_layout.groupFrom = groups.firstKey();
        m_layout.groupTo = std::min(groups.lastKey(), groups.firstKey() + 11);
    }
    const auto &colors = ctx->show->presets(int(Feature::Color));
    if (!colors.isEmpty()) {
        m_layout.presetFrom = colors.first().id;
        m_layout.presetTo = std::min(colors.last().id, colors.first().id + 15);
    }
    showSetup(true);
}

void PlaybackGrid::showSetup(bool on)
{
    m_gFrom->setValue(m_layout.groupFrom);
    m_gTo->setValue(m_layout.groupTo);
    m_pool->setCurrentIndex(std::max(0, m_pool->findData(m_layout.presetType)));
    m_pFrom->setValue(m_layout.presetFrom);
    m_pTo->setValue(m_layout.presetTo);
    m_canvas->setLayout(m_layout);
    m_stack->setCurrentWidget(on ? m_setup : static_cast<QWidget *>(m_canvas));
}

void PlaybackGrid::applySetup()
{
    m_layout.groupFrom = std::min(m_gFrom->value(), m_gTo->value());
    m_layout.groupTo = std::max(m_gFrom->value(), m_gTo->value());
    m_layout.presetType = m_pool->currentData().toInt();
    m_layout.presetFrom = std::min(m_pFrom->value(), m_pTo->value());
    m_layout.presetTo = std::max(m_pFrom->value(), m_pTo->value());
    m_configured = true;
    showSetup(false);
    panelStateChanged(this);
}

QJsonObject PlaybackGrid::saveOptions() const
{
    if (!m_configured)
        return {};
    return {{"groupFrom", m_layout.groupFrom}, {"groupTo", m_layout.groupTo}, {"pool", m_layout.presetType},
            {"presetFrom", m_layout.presetFrom}, {"presetTo", m_layout.presetTo}};
}

void PlaybackGrid::loadOptions(const QJsonObject &o)
{
    if (!o.contains("groupFrom"))
        return;
    m_layout.groupFrom = std::max(1, o["groupFrom"].toInt(1));
    m_layout.groupTo = std::clamp(o["groupTo"].toInt(m_layout.groupFrom), m_layout.groupFrom, m_layout.groupFrom + 199);
    m_layout.presetType = o["pool"].toInt(int(Feature::Color));
    m_layout.presetFrom = std::max(1, o["presetFrom"].toInt(1));
    m_layout.presetTo = std::clamp(o["presetTo"].toInt(m_layout.presetFrom), m_layout.presetFrom, m_layout.presetFrom + 199);
    m_configured = true;
    showSetup(false);
}

void PlaybackGrid::buildOptions(QuickEditor *editor)
{
    auto changed = [this]() {
        m_configured = true;
        showSetup(false);
        panelStateChanged(this);
    };
    editor->addNumber(tr("Groups From"), 1, 9999, m_layout.groupFrom, [this, changed](int n) {
        m_layout.groupFrom = n;
        m_layout.groupTo = std::max(m_layout.groupTo, n);
        changed();
    });
    editor->addNumber(tr("Groups Thru"), 1, 9999, m_layout.groupTo, [this, changed](int n) {
        m_layout.groupTo = std::max(n, m_layout.groupFrom);
        changed();
    });
    QStringList pools;
    for (int t : kPools)
        pools << presetTypeName(t);
    editor->addSegmented(tr("Preset Pool"), pools, std::max(0, int(kPools.indexOf(m_layout.presetType))), [this, changed](int i) {
        m_layout.presetType = kPools.value(i, int(Feature::Color));
        changed();
    });
    editor->addNumber(tr("Presets From"), 1, 9999, m_layout.presetFrom, [this, changed](int n) {
        m_layout.presetFrom = n;
        m_layout.presetTo = std::max(m_layout.presetTo, n);
        changed();
    });
    editor->addNumber(tr("Presets Thru"), 1, 9999, m_layout.presetTo, [this, changed](int n) {
        m_layout.presetTo = std::max(n, m_layout.presetFrom);
        changed();
    });
}

// ===========================================================================

PlaybackControls::PlaybackControls(AppContext *ctx, QWidget *parent) : QWidget(parent), m_ctx(ctx)
{
    // The controls sit in blocks that rearrange with the window's width (side by side when
    // there's room, one under another when there isn't), and scroll if it's smaller still.
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    m_scroll = new QScrollArea(this);
    m_scroll->setWidgetResizable(true);
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    outer->addWidget(m_scroll);
    m_body = new QWidget(m_scroll);
    m_scroll->setWidget(m_body);
    m_grid = new QGridLayout(m_body);
    m_grid->setContentsMargins(14, 12, 14, 12);
    m_grid->setHorizontalSpacing(22);
    m_grid->setVerticalSpacing(10);

    const QString names[4] = {tr("Fade From"), tr("Fade To"), tr("Delay From"), tr("Delay To")};
    const QColor colors[4] = {QColor(0x3d, 0xd6, 0x5a), QColor(0x3d, 0xd6, 0x5a), QColor(0xf0, 0x8a, 0x24), QColor(0xf0, 0x8a, 0x24)};
    auto roundStyle = [](const QColor &c) {
        return QStringLiteral("QPushButton#gridTime { background: #0c0d10; border: 1px solid %1; border-radius: 18px; padding: 0px; min-height: 36px; max-height: 36px; min-width: 36px; color: %2; font-weight: 600; }"
                              "QPushButton#gridTime:checked { background: %2; color: #0c0d10; }")
            .arg(theme::line.name(), c.name());
    };
    const int labelW = QFontMetrics(font()).horizontalAdvance(tr("Delay From ›")) + 8;
    for (int r = 0; r < 4; ++r) {
        auto *block = new QWidget(m_body);
        auto *h = new QHBoxLayout(block);
        h->setContentsMargins(0, 0, 0, 0);
        h->setSpacing(8);
        auto *label = new QLabel(names[r] + QStringLiteral(" ›"), block);
        label->setProperty("role", "muted");
        label->setFixedWidth(labelW);
        label->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        h->addWidget(label);
        for (double v : {0.0, 1.0, 3.0}) {
            auto *b = new QPushButton(QString::number(v), block);
            b->setCheckable(true);
            b->setFixedSize(38, 38);
            b->setObjectName(QStringLiteral("gridTime"));
            b->setStyleSheet(roundStyle(colors[r]));
            b->setToolTip(tr("%1: %2 s").arg(names[r]).arg(v));
            m_rows[r].presets << b;
            h->addWidget(b);
            connect(b, &QPushButton::clicked, this, [this, r, v]() {
                Show::GridTiming t = m_ctx->show->gridTiming();
                double *field[4] = {&t.fadeFrom, &t.fadeTo, &t.delayFrom, &t.delayTo};
                *field[r] = v;
                m_ctx->show->setGridTiming(t);
            });
        }
        auto *custom = new QPushButton(tr("…"), block);
        custom->setCheckable(true);
        custom->setFixedSize(64, 38);
        custom->setObjectName(QStringLiteral("gridTime"));
        custom->setStyleSheet(roundStyle(colors[r]));
        custom->setToolTip(tr("Another Time for %1").arg(names[r]));
        m_rows[r].custom = custom;
        h->addWidget(custom);
        connect(custom, &QPushButton::clicked, this, [this, r, names]() {
            Show::GridTiming t = m_ctx->show->gridTiming();
            double *field[4] = {&t.fadeFrom, &t.fadeTo, &t.delayFrom, &t.delayTo};
            bool ok = false;
            const double v = QInputDialog::getDouble(this, names[r], tr("Seconds"), *field[r], 0.0, 3600.0, 2, &ok);
            if (ok) {
                *field[r] = v;
                m_ctx->show->setGridTiming(t);
            }
            refresh();
        });
        m_blocks[r] = block;
    }
    {
        auto *block = new QWidget(m_body);
        auto *h = new QHBoxLayout(block);
        h->setContentsMargins(0, 0, 0, 0);
        h->setSpacing(8);
        auto *spreadLabel = new QLabel(tr("Spread ›"), block);
        spreadLabel->setProperty("role", "muted");
        spreadLabel->setFixedWidth(labelW);
        spreadLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        h->addWidget(spreadLabel);
        m_spread = new QComboBox(block);
        m_spread->setMinimumWidth(200);
        h->addWidget(m_spread, 1);
        connect(m_spread, &QComboBox::activated, this, [this]() {
            Show::GridTiming t = m_ctx->show->gridTiming();
            t.spreadId = m_spread->currentData().toInt();
            m_ctx->show->setGridTiming(t);
        });
        m_blocks[4] = block;
    }

    // Load (blue): taps pick cells without changing the stage; then Take (green) plays them all
    // at once, Cancel (red) forgets them. Release All beside them.
    auto boxStyle = [](const QString &bg, const QString &border) {
        return QStringLiteral("QPushButton { background: %1; border: 1px solid %2; border-radius: 4px; color: %3; font-weight: 600; }"
                              "QPushButton:hover { border-color: %3; }")
            .arg(bg, border, theme::text.name());
    };
    {
        auto *block = new QWidget(m_body);
        auto *h = new QHBoxLayout(block);
        h->setContentsMargins(0, 0, 0, 0);
        h->setSpacing(8);
        m_load = new QPushButton(tr("Load"), block);
        m_take = new QPushButton(tr("Take"), block);
        m_cancel = new QPushButton(tr("Cancel"), block);
        auto *off = new QPushButton(tr("Release All"), block);
        m_load->setStyleSheet(boxStyle(QStringLiteral("#1f4f9a"), QStringLiteral("#2d66bf")));
        m_take->setStyleSheet(boxStyle(QStringLiteral("#1f7a3a"), QStringLiteral("#2a9a4b")));
        m_cancel->setStyleSheet(boxStyle(QStringLiteral("#8a2f2f"), QStringLiteral("#a83c3c")));
        off->setStyleSheet(boxStyle(QStringLiteral("#6e2a2a"), QStringLiteral("#8a3a3a")));
        m_load->setToolTip(tr("Pick cells in the playback grids without changing the stage, then Take them all at once"));
        m_take->setToolTip(tr("Play every loaded cell at once (with the fades, delays and spread)"));
        m_cancel->setToolTip(tr("Forget the loaded cells"));
        off->setToolTip(tr("Every playback grid cell lets go, with the fades, delays and spread"));
        for (QPushButton *b : {m_load, m_take, m_cancel, off}) {
            b->setMinimumSize(100, 48);
            h->addWidget(b);
        }
        h->addStretch(1);
        connect(m_load, &QPushButton::clicked, this, [this]() { m_ctx->show->setGridLoading(true); });
        connect(m_take, &QPushButton::clicked, this, [this]() { m_ctx->show->gridTake(); });
        connect(m_cancel, &QPushButton::clicked, this, [this]() { m_ctx->show->setGridLoading(false); });
        connect(off, &QPushButton::clicked, this, [this]() { m_ctx->show->gridReleaseAll(); });
        m_blocks[5] = block;
    }
    onShowChanged(this, ctx->show, [this](Show::Parts p) {
        if (p & (Show::SettingsPart | Show::SpreadsPart | Show::ExecutorsPart))
            refresh();
    });
    refresh();
    relayout();
}

QSize PlaybackControls::sizeHint() const
{
    return QSize(760, 230);
}

void PlaybackControls::resizeEvent(QResizeEvent *ev)
{
    QWidget::resizeEvent(ev);
    relayout();
}

void PlaybackControls::relayout()
{
    // Wide: Fade From and To, then Delay From and To, side by side, the spread under them and the
    // buttons to the right. Medium: the buttons under it all. Narrow: one block a row.
    const int avail = width() - 28 - 14;   // the margins, and room for a scroll bar
    const int time = m_blocks[0]->sizeHint().width();
    const int actions = m_blocks[5]->sizeHint().width();
    const int gap = m_grid->horizontalSpacing();
    const int mode = avail >= 2 * time + actions + 2 * gap ? 2 : avail >= 2 * time + gap ? 1 : 0;
    if (mode == m_mode)
        return;
    m_mode = mode;
    for (QWidget *b : m_blocks)
        m_grid->removeWidget(b);
    for (int c = 0; c < 4; ++c)
        m_grid->setColumnStretch(c, 0);
    for (int r = 0; r < 8; ++r)
        m_grid->setRowStretch(r, 0);
    if (mode >= 1) {
        m_grid->addWidget(m_blocks[0], 0, 0);
        m_grid->addWidget(m_blocks[1], 0, 1);
        m_grid->addWidget(m_blocks[2], 1, 0);
        m_grid->addWidget(m_blocks[3], 1, 1);
        m_grid->addWidget(m_blocks[4], 2, 0, 1, 2);
        if (mode == 2) {
            m_grid->addWidget(m_blocks[5], 0, 3, 2, 1, Qt::AlignRight | Qt::AlignTop);
            m_grid->setColumnStretch(2, 1);
            m_grid->setRowStretch(3, 1);
        } else {
            m_grid->addWidget(m_blocks[5], 3, 0, 1, 2, Qt::AlignLeft);
            m_grid->setColumnStretch(2, 1);
            m_grid->setRowStretch(4, 1);
        }
    } else {
        for (int i = 0; i < 6; ++i)
            m_grid->addWidget(m_blocks[i], i, 0, Qt::AlignLeft);
        m_grid->setColumnStretch(1, 1);
        m_grid->setRowStretch(6, 1);
    }
}

void PlaybackControls::refresh()
{
    const Show::GridTiming &t = m_ctx->show->gridTiming();
    const double values[4] = {t.fadeFrom, t.fadeTo, t.delayFrom, t.delayTo};
    for (int r = 0; r < 4; ++r) {
        bool matched = false;
        const double presets[3] = {0.0, 1.0, 3.0};
        for (int i = 0; i < 3; ++i) {
            const bool on = std::fabs(values[r] - presets[i]) < 1e-6;
            m_rows[r].presets[i]->setChecked(on);
            matched = matched || on;
        }
        m_rows[r].custom->setChecked(!matched);
        m_rows[r].custom->setText(matched ? tr("…") : formatSeconds(values[r]));
    }
    const bool loading = m_ctx->show->gridLoading();
    m_load->setVisible(!loading);
    m_take->setVisible(loading);
    m_cancel->setVisible(loading);
    QStringList items{tr("None (Whole Group)")};
    for (const Spread &sp : m_ctx->show->spreads())
        items << QStringLiteral("%1  %2").arg(sp.id).arg(sp.name.isEmpty() ? sp.summary() : sp.name);
    if (items != m_spreadItems) {   // rebuilt only when the pool changes
        m_spreadItems = items;
        m_spread->clear();
        m_spread->addItem(items.first(), 0);
        int i = 1;
        for (const Spread &sp : m_ctx->show->spreads())
            m_spread->addItem(items[i++], sp.id);
    }
    m_spread->setCurrentIndex(std::max(0, m_spread->findData(t.spreadId)));
}

} // namespace lumora
