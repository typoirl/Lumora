// SPDX-License-Identifier: GPL-3.0-or-later
#include "show.h"

#include <QRandomGenerator>

#include "commandline.h"

#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>
#include <QSignalBlocker>

#include <algorithm>
#include <cmath>

namespace lumora {

namespace {
constexpr double kEps = 1e-4;
int execKey(int page, int number) { return page * 1000 + number; }
} // namespace

Show::Show(QObject *parent) : QObject(parent)
{
    resetRateMasters();
    resetImages();
}

void Show::resetRateMasters()
{
    m_rateMasters.clear();
    for (int i = 1; i <= RateMaster::kCount; ++i)
        m_rateMasters.append(RateMaster::defaultFor(i));
}

void Show::setName(const QString &n)
{
    m_name = n;
    notifyChanged(SettingsPart);
}

void Show::clearShow()
{
    m_name = QStringLiteral("Untitled Show");
    m_library.clearShowTypes();
    m_fixtures.clear();
    m_cells.clear();
    m_groups.clear();
    m_presets.clear();
    m_sequences.clear();
    m_effects.clear();
    m_shapes.clear();
    m_progEffects.clear();
    m_executors.clear();
    resetRateMasters();
    m_macros.clear();
    m_plots.clear();
    m_curves = Curve::builtIns();
    m_grid.clear();
    m_gridTiming = GridTiming();
    resetImages();
    m_macroRuns.clear();
    m_macroVars.clear();
    m_lastGoSequence = 0;
    m_selection.clear();
    m_programmer.clear();
    m_defaults.clear();
    m_lastOutput.clear();
    m_extra = QJsonObject();
    m_page = 1;
    m_pageNames.clear();
    m_views.clear();
    m_spreads.clear();
    m_activeSpread = Spread();
    m_activeSpreadY = Spread::none(Spread::Axis::Y);
    m_spreadXOn = m_spreadYOn = true;
    m_selGrid.clear();
    m_gridCursor = QPoint();
    m_parked.clear();
    m_lastSelection.clear();
    m_stepList.clear();
    m_stepIndex = -1;
    m_selectedSequence = 1;
    m_grandMaster = 1.0;
    m_blackout = m_highlight = false;
    m_progFadeOn = false;
    m_progFadeTime = 2.0;
    m_defaultCueFade = 2.0;
    m_defaultCueDelay = 0.0;
    notifyChanged(AllParts);
}

// ===========================================================================
// Patch
// ===========================================================================

const Fixture *Show::fixture(int fid) const
{
    const QMap<int, Fixture> &map = isCellId(fid) ? m_cells : m_fixtures;
    auto it = map.constFind(fid);
    return it == map.constEnd() ? nullptr : &it.value();
}

QVector<int> Show::cellsOf(int master) const
{
    QVector<int> out;
    for (auto it = m_cells.lowerBound(cellId(master, 1)); it != m_cells.constEnd() && it->master == master; ++it)
        out << it.key();
    return out;
}

QVector<int> Show::fixtureIds() const
{
    QVector<int> out;
    out.reserve(m_fixtures.size() + m_cells.size());
    for (auto it = m_fixtures.constBegin(); it != m_fixtures.constEnd(); ++it) {
        out << it.key();
        out << cellsOf(it.key());
    }
    return out;
}

QVector<int> Show::childrenOf(int fid) const
{
    QVector<int> out;
    if (!isCellId(fid)) {   // the heads (or pixels)
        for (auto it = m_cells.lowerBound(cellId(fid, 1)); it != m_cells.constEnd() && it->master == fid; ++it)
            if (it->sub == 0)
                out << it.key();
        return out;
    }
    // A head's subs follow it directly.
    auto it = m_cells.constFind(fid);
    if (it == m_cells.constEnd() || it->sub != 0)
        return out;
    for (++it; it != m_cells.constEnd() && it->master == masterOf(fid) && it->sub != 0; ++it)
        out << it.key();
    return out;
}

QString Show::idText(int fid) const
{
    if (!isCellId(fid))
        return QString::number(fid);
    const Fixture *f = fixture(fid);
    if (!f)
        return QStringLiteral("%1.%2").arg(masterOf(fid)).arg(cellOf(fid));
    return f->sub ? QStringLiteral("%1.%2.%3").arg(f->master).arg(f->head).arg(f->sub)
                  : QStringLiteral("%1.%2").arg(f->master).arg(f->head);
}

int Show::parseId(const QString &text) const
{
    const QStringList parts = text.trimmed().split('.');
    if (parts.isEmpty() || parts.size() > 3)
        return 0;
    QVector<int> n;
    for (const QString &p : parts) {
        bool ok = false;
        const int v = p.toInt(&ok);
        if (!ok || v < (n.isEmpty() ? 1 : 0))
            return 0;
        n << v;
    }
    if (n[0] > kMaxFixtureId)
        return 0;
    if (n.size() == 1)
        return n[0];
    const int head = n[1], sub = n.size() > 2 ? n[2] : 0;
    if (head < 1)
        return 0;
    const FixtureMode *full = nullptr;
    if (const Fixture *f = fixture(n[0]))
        if (const FixtureType *t = m_library.find(f->typeId))
            full = t->mode(f->mode);
    if (full && full->cellCount) {
        const int slot = full->partSlot(head, sub);
        return slot > 0 ? cellId(n[0], slot) : 0;
    }
    // Not patched (or no subfixtures): a single level, written as the slot.
    return sub == 0 && head < kCellsPerFixture ? cellId(n[0], head) : 0;
}

QVector<int> Show::expandMasters(const QVector<int> &fids) const
{
    QVector<int> out;
    for (int fid : fids) {
        const FixtureMode *own = fixtureMode(fid);
        const QVector<int> children = own && own->channels.isEmpty() ? childrenOf(fid) : QVector<int>();
        if (children.isEmpty())
            out << fid;
        else
            out << expandMasters(children);   // a head with no channels of its own: its subs
    }
    return out;
}

void Show::rebuildCells()
{
    m_cells.clear();
    for (const Fixture &f : m_fixtures) {
        const FixtureType *t = m_library.find(f.typeId);
        const FixtureMode *m = t ? t->mode(f.mode) : nullptr;
        if (!m)
            continue;
        for (int slot = 1; slot <= m->cellCount; ++slot) {
            const QPair<int, int> path = m->partPath(slot);
            Fixture cell = f;
            cell.fid = cellId(f.fid, slot);
            cell.name = f.name;   // subfixtures go by their fixture's name
            cell.master = f.fid;
            cell.cell = slot;
            cell.head = path.first;
            cell.sub = path.second;
            cell.parent = path.second ? cellId(f.fid, m->partSlot(path.first, 0)) : f.fid;
            m_cells.insert(cell.fid, cell);
        }
    }
}

const FixtureType *Show::fixtureType(int fid) const
{
    const Fixture *f = fixture(fid);
    return f ? m_library.find(f->typeId) : nullptr;
}

const FixtureMode *Show::fixtureMode(int fid) const
{
    const Fixture *f = fixture(fid);
    const FixtureType *t = f ? m_library.find(f->typeId) : nullptr;
    const FixtureMode *m = t ? t->mode(f->mode) : nullptr;
    return m ? m->part(f->cell) : nullptr;   // pixel fixtures: the master's or the cell's channels
}

QStringList Show::fixtureAttributes(int fid) const
{
    const FixtureMode *m = fixtureMode(fid);
    return m ? m->attributes() : QStringList();
}

bool Show::fixtureHas(int fid, const QString &attribute) const
{
    const FixtureMode *m = fixtureMode(fid);
    if (!m)
        return false;
    if (attribute == QLatin1String("Dimmer") && m->virtualDimmer)
        return true;
    return m->channel(attribute) != nullptr;
}

double Show::defaultValue(int fid, const QString &attribute) const
{
    auto f = m_defaults.constFind(fid);
    if (f != m_defaults.constEnd()) {
        auto a = f->constFind(attribute);
        if (a != f->constEnd())
            return resolveValue(fid, attribute, a.value());
    }
    return typeDefault(fid, attribute);
}

double Show::typeDefault(int fid, const QString &attribute) const
{
    const FixtureMode *m = fixtureMode(fid);
    if (!m)
        return 0.0;
    if (const ChannelDef *c = m->channel(attribute))
        return c->defaultValue;
    return 0.0;
}

const ChannelDef *Show::channelOf(int fid, const QString &attribute) const
{
    const FixtureMode *m = fixtureMode(fid);
    return m ? m->channel(attribute) : nullptr;
}

double Show::clampValue(int fid, const QString &attribute, double value) const
{
    if (const ChannelDef *c = channelOf(fid, attribute))
        return std::clamp(value, c->minValue(), c->maxValue());
    if (isAngle(attribute))
        return std::clamp(value, -defaultAngleSpan(attribute) / 2, defaultAngleSpan(attribute) / 2);
    return std::clamp(value, 0.0, 1.0);
}

double Show::valueSpan(int fid, const QString &attribute) const
{
    if (const ChannelDef *c = channelOf(fid, attribute))
        return c->span();
    return isAngle(attribute) ? defaultAngleSpan(attribute) : 1.0;
}

int Show::nextFreeFid() const
{
    return m_fixtures.isEmpty() ? 1 : m_fixtures.lastKey() + 1;
}

int Show::nextFreeAddress(int universe, int footprint) const
{
    int addr = 1;
    bool moved = true;
    while (moved && addr + footprint - 1 <= 512) {
        moved = false;
        for (const Fixture &f : m_fixtures) {
            if (f.universe != universe || !f.patched())
                continue;
            const FixtureMode *m = fixtureMode(f.fid);
            int fp = m ? m->footprint : 1;
            if (addr <= f.address + fp - 1 && f.address <= addr + footprint - 1) {
                addr = f.address + fp;
                moved = true;
            }
        }
    }
    return addr + footprint - 1 <= 512 ? addr : -1;
}

int Show::footprintOf(const Fixture &f) const
{
    const FixtureType *t = m_library.find(f.typeId);
    const FixtureMode *m = t ? t->mode(f.mode) : nullptr;
    return m ? std::max(1, m->footprint) : 1;
}

bool Show::layOut(QVector<Fixture> &list, int universe, int address, QString *error) const
{
    QSet<int> moving;
    for (const Fixture &f : list)
        moving.insert(f.fid);
    // What's taken, per universe: [first, last] slot ranges.
    QHash<int, QVector<QPair<int, int>>> taken;
    for (const Fixture &f : m_fixtures)
        if (f.patched() && !moving.contains(f.fid))
            taken[f.universe].append({f.address, f.address + footprintOf(f) - 1});
    int u = std::max(1, universe), addr = std::clamp(address, 1, 512);
    for (Fixture &f : list) {
        const int fp = footprintOf(f);
        if (fp > 512) {
            if (error)
                *error = tr("Fixture %1 needs %2 channels: more than a universe").arg(f.fid).arg(fp);
            return false;
        }
        bool placed = false;
        while (!placed) {
            if (addr + fp - 1 > 512) {   // doesn't fit: the next universe, from the top
                ++u;
                addr = 1;
            }
            if (u > kMaxUniverses) {
                if (error)
                    *error = tr("Ran out of universes at fixture %1").arg(f.fid);
                return false;
            }
            placed = true;
            for (const auto &r : std::as_const(taken[u]))
                if (addr <= r.second && r.first <= addr + fp - 1) {
                    addr = r.second + 1;
                    placed = false;
                    break;
                }
        }
        f.universe = u;
        f.address = addr;
        taken[u].append({addr, addr + fp - 1});
        addr += fp;
    }
    return true;
}

QString Show::addressConflict(const Fixture &nf) const
{
    return conflictIn(m_fixtures, nf);
}

QString Show::conflictIn(const QMap<int, Fixture> &patch, const Fixture &nf) const
{
    const FixtureType *t = m_library.find(nf.typeId);
    const FixtureMode *nm = t ? t->mode(nf.mode) : nullptr;
    if (!nm)
        return tr("Unknown fixture type %1").arg(nf.typeId);
    if (!nf.mode.isEmpty() && nm->name != nf.mode)
        return tr("%1 has no mode \"%2\"").arg(t->name, nf.mode);
    if (!nf.patched())
        return QString();   // unpatched fixtures can be programmed, they just don't output
    if (nf.universe < 1 || nf.universe > kMaxUniverses)
        return tr("Universe %1 is out of range (1–%2)").arg(nf.universe).arg(kMaxUniverses);
    if (nf.address < 1 || nf.address + nm->footprint - 1 > 512)
        return tr("Address %1 with footprint %2 doesn't fit in a universe").arg(nf.address).arg(nm->footprint);
    for (const Fixture &f : patch) {
        if (f.fid == nf.fid || f.universe != nf.universe || !f.patched())
            continue;
        const FixtureType *ft = m_library.find(f.typeId);
        const FixtureMode *m = ft ? ft->mode(f.mode) : nullptr;
        int fp = m ? m->footprint : 1;
        if (nf.address <= f.address + fp - 1 && f.address <= nf.address + nm->footprint - 1)
            return tr("Overlaps fixture %1 (%2.%3)").arg(f.fid).arg(f.universe).arg(f.address, 3, 10, QChar('0'));
    }
    return QString();
}

bool Show::addFixture(const Fixture &f, QString *error)
{
    if (f.fid <= 0 || f.fid > kMaxFixtureId || m_fixtures.contains(f.fid)) {
        if (error)
            *error = f.fid > kMaxFixtureId ? tr("Fixture IDs go up to %1").arg(kMaxFixtureId)
                                           : tr("Fixture ID %1 is already used").arg(f.fid);
        return false;
    }
    QString conflict = addressConflict(f);
    if (!conflict.isEmpty()) {
        if (error)
            *error = conflict;
        return false;
    }
    Fixture copy = f;
    adoptType(f.typeId);
    if (copy.mode.isEmpty())
        copy.mode = m_library.find(f.typeId)->modes.first().name;
    if (copy.name.isEmpty())
        copy.name = QStringLiteral("%1 %2").arg(m_library.find(f.typeId)->shortName).arg(f.fid);
    copy.master = copy.cell = copy.head = copy.sub = copy.parent = 0;
    m_fixtures.insert(f.fid, copy);
    rebuildCells();
    notifyChanged(PatchPart);
    return true;
}

bool Show::importFixtureFile(const QString &path, QString *error, QString *typeId)
{
    if (!m_library.importFile(path, error, typeId))
        return false;
    notifyChanged(PatchPart);
    return true;
}

Show::Snapshot Show::snapshot() const
{
    Snapshot s;
    s.library = m_library;
    s.name = m_name;
    s.fixtures = m_fixtures;
    s.groups = m_groups;
    s.presets = m_presets;
    s.sequences = m_sequences;
    s.effects = m_effects;
    s.shapes = m_shapes;
    s.progEffects = m_progEffects;
    // Its own copy at once: the show's executors are held by reference while playbacks start and
    // stop (and those emit changes that take snapshots); sharing the data would leave such a
    // reference pointing into the snapshot after the next write.
    s.executors = m_executors;
    s.executors.detach();
    s.rateMasters = m_rateMasters;
    s.macros = m_macros;
    s.images = m_images;
    s.curves = m_curves;
    s.selection = m_selection;
    s.parked = m_parked;
    s.programmer = m_programmer;
    s.defaults = m_defaults;
    s.extra = m_extra;
    s.pageNames = m_pageNames;
    s.views = m_views;
    s.spreads = m_spreads;
    s.activeSpread = m_activeSpread;
    s.activeSpreadY = m_activeSpreadY;
    s.spreadXOn = m_spreadXOn;
    s.spreadYOn = m_spreadYOn;
    s.selGrid = m_selGrid;
    s.gridCursor = m_gridCursor;
    s.progFadeOn = m_progFadeOn;
    s.progFadeTime = m_progFadeTime;
    s.cueFade = m_defaultCueFade;
    s.cueDelay = m_defaultCueDelay;
    return s;
}

bool Show::Snapshot::sameData(const Snapshot &o) const
{
    return library.sharesDataWith(o.library) && name == o.name && fixtures.isSharedWith(o.fixtures) && groups.isSharedWith(o.groups)
           && presets.isSharedWith(o.presets) && sequences.isSharedWith(o.sequences) && effects.isSharedWith(o.effects)
           && shapes.isSharedWith(o.shapes) && progEffects.isSharedWith(o.progEffects) && macros.isSharedWith(o.macros) && images.isSharedWith(o.images) && curves.isSharedWith(o.curves)
           && selection.isSharedWith(o.selection) && parked.isSharedWith(o.parked) && programmer.isSharedWith(o.programmer)
           && defaults.isSharedWith(o.defaults) && extra == o.extra && pageNames.isSharedWith(o.pageNames)
           && views.isSharedWith(o.views) && spreads.isSharedWith(o.spreads) && selGrid.isSharedWith(o.selGrid)
           && gridCursor == o.gridCursor && spreadXOn == o.spreadXOn && spreadYOn == o.spreadYOn
           && activeSpread.toJson() == o.activeSpread.toJson() && activeSpreadY.toJson() == o.activeSpreadY.toJson()
           && progFadeOn == o.progFadeOn && progFadeTime == o.progFadeTime && cueFade == o.cueFade && cueDelay == o.cueDelay;
}

void Show::restore(const Snapshot &s)
{
    // Keep what's running: each executor's playback, fader and held buttons, where it still exists.
    QMap<int, Executor> executors = s.executors;
    for (auto it = executors.begin(); it != executors.end(); ++it) {
        auto now = m_executors.constFind(it.key());
        if (now == m_executors.constEnd()) {
            it->state = std::make_shared<PlaybackState>();
            continue;
        }
        it->fader = now->fader;
        it->flashHeld = now->flashHeld;
        it->tempHeld = now->tempHeld;
        it->swopHeld = now->swopHeld;
        it->flashStartedPlayback = now->flashStartedPlayback;
        for (int b = 0; b < 3; ++b)
            it->buttonDown[b] = now->buttonDown[b];
        it->state = it->sequenceId == now->sequenceId ? now->state : std::make_shared<PlaybackState>();
    }
    // Rate masters keep their live tempo: only names, colors and settings come back.
    QVector<RateMaster> masters = m_rateMasters;
    for (int i = 0; i < masters.size() && i < s.rateMasters.size(); ++i) {
        const RateMaster &o = s.rateMasters[i];
        masters[i].name = o.name;
        masters[i].color = o.color;
        masters[i].button = o.button;
        masters[i].key = o.key;
        if (masters[i].mode != o.mode) {
            masters[i].mode = o.mode;
            masters[i].value = o.value;
        }
    }
    m_library = s.library;
    m_name = s.name;
    m_fixtures = s.fixtures;
    m_groups = s.groups;
    m_presets = s.presets;
    m_sequences = s.sequences;
    m_effects = s.effects;
    m_shapes = s.shapes;
    m_progEffects = s.progEffects;
    m_executors = executors;
    m_rateMasters = masters;
    m_macros = s.macros;
    m_images = s.images;
    m_curves = s.curves;
    m_selection = s.selection;
    m_parked = s.parked;
    m_programmer = s.programmer;
    m_defaults = s.defaults;
    m_extra = s.extra;
    m_pageNames = s.pageNames;
    m_views = s.views;
    m_spreads = s.spreads;
    m_activeSpread = s.activeSpread;
    m_activeSpreadY = s.activeSpreadY;
    m_spreadXOn = s.spreadXOn;
    m_spreadYOn = s.spreadYOn;
    m_selGrid = s.selGrid;
    m_gridCursor = s.gridCursor;
    m_progFadeOn = s.progFadeOn;
    m_progFadeTime = s.progFadeTime;
    m_defaultCueFade = s.cueFade;
    m_defaultCueDelay = s.cueDelay;
    rebuildCells();
    linkPlaybacks();
    // A cue list that lost cues: its playback stays on the last one there is.
    for (Executor &e : m_executors) {
        const Sequence *sq = sequence(e.sequenceId);
        if (e.pb().cueIndex >= 0 && (!sq || e.pb().cueIndex >= sq->cues.size()))
            e.pb().cueIndex = sq && !sq->cues.isEmpty() ? int(sq->cues.size()) - 1 : -1;
    }
    notifyChanged(Parts(AllParts) & ~Parts(PlotsPart));
}

void Show::restorePlots(const QMap<int, Plot> &plots)
{
    m_plots = plots;
    notifyChanged(PlotsPart);
}

QStringList Show::typeIdsInShow() const
{
    QSet<QString> ids;
    for (const Fixture &f : m_fixtures)
        if (!f.typeId.isEmpty() && m_library.find(f.typeId))
            ids.insert(f.typeId);
    for (const FixtureType &t : m_library.showTypes())
        ids.insert(t.id);
    return QStringList(ids.begin(), ids.end());
}

void Show::adoptType(const QString &typeId)
{
    if (!m_library.isShowType(typeId))
        if (const FixtureType *t = m_library.find(typeId))
            m_library.addToShow(*t);
}

void Show::updateFixtureType(const FixtureType &type)
{
    m_library.addToShow(type);   // edits belong to this show
    const FixtureType *t = m_library.find(type.id);
    for (Fixture &f : m_fixtures)
        if (f.typeId == type.id && t && !t->modes.isEmpty() && t->mode(f.mode)->name != f.mode)
            f.mode = t->modes.first().name;
    rebuildCells();
    notifyChanged(PatchPart | ProgrammerPart);
}

bool Show::updateFixture(const Fixture &f, QString *error)
{
    return updateFixtures({f}, error);
}

bool Show::updateFixtures(const QVector<Fixture> &list, QString *error)
{
    QMap<int, Fixture> next = m_fixtures;
    for (Fixture f : list) {
        if (!m_fixtures.contains(f.fid)) {
            if (error)
                *error = tr("No fixture %1").arg(f.fid);
            return false;
        }
        const FixtureType *t = m_library.find(f.typeId);
        if (!t) {
            if (error)
                *error = tr("Unknown fixture type %1").arg(f.typeId);
            return false;
        }
        if (f.mode.isEmpty() || !t->mode(f.mode) || t->mode(f.mode)->name != f.mode)
            f.mode = t->modes.first().name;
        next[f.fid] = f;
    }
    // Validate against the patch as it will be, so fixtures can swap or shift together.
    for (const Fixture &f : list) {
        const QString conflict = conflictIn(next, next[f.fid]);
        if (!conflict.isEmpty()) {
            if (error)
                *error = tr("Fixture %1: %2").arg(f.fid).arg(conflict);
            return false;
        }
    }
    m_fixtures = next;
    for (const Fixture &f : list)
        adoptType(f.typeId);
    rebuildCells();
    notifyChanged(PatchPart | ProgrammerPart);
    return true;
}

void Show::removeFixture(int fid)
{
    const QVector<int> gone = QVector<int>{fid} + cellsOf(fid);
    if (!m_fixtures.remove(fid))
        return;
    rebuildCells();
    for (int id : gone) {
        m_selection.removeAll(id);
        m_stepList.removeAll(id);
        m_lastSelection.removeAll(id);
        m_parked.remove(id);
        m_programmer.remove(id);
        m_defaults.remove(id);
        for (Group &g : m_groups)
            g.fixtures.removeAll(id);
    }
    notifyChanged(PatchPart | GroupsPart | ProgrammerPart);
}

// ===========================================================================
// Groups
// ===========================================================================

const Group *Show::group(int id) const
{
    auto it = m_groups.constFind(id);
    return it == m_groups.constEnd() ? nullptr : &it.value();
}

bool Show::storeGroup(int id, const QString &name, StoreMode mode)
{
    if (m_selection.isEmpty()) {
        emit message(tr("Nothing selected to store in Group %1").arg(id));
        return false;
    }
    const Group *old = group(id);
    if (!old)
        mode = StoreMode::Overwrite;
    Group g = m_groups.value(id);
    g.id = id;
    if (mode == StoreMode::Remove) {
        // The selection comes out of the group (and out of its layout).
        const bool hasGrid = g.grid.size() == g.fixtures.size();
        for (int i = int(g.fixtures.size()) - 1; i >= 0; --i)
            if (m_selection.contains(g.fixtures[i])) {
                g.fixtures.removeAt(i);
                if (hasGrid)
                    g.grid.removeAt(i);
            }
        if (g.fixtures.isEmpty()) {
            deleteGroup(id);
            return true;
        }
    } else if (mode == StoreMode::Merge) {
        // The selection's new fixtures join the group: in its row when it's one row, else in a
        // new row under its layout.
        const bool hasGrid = g.grid.size() == g.fixtures.size();
        const QVector<QPoint> sel = selectionGrid(m_selection);
        int below = -1;
        for (const QPoint &pt : g.grid)
            below = std::max(below, pt.y());
        int col = 0;
        for (int i = 0; i < m_selection.size(); ++i) {
            const int fid = m_selection[i];
            if (g.fixtures.contains(fid))
                continue;
            g.fixtures << fid;
            if (hasGrid)
                g.grid << QPoint(i < sel.size() ? sel[i].x() : col, below + 1 + (i < sel.size() ? sel[i].y() : 0));
            ++col;
        }
    } else {
        g.fixtures = m_selection;
        // Its matrix layout, unless it's simply one row in order.
        g.grid = selectionGrid(m_selection);
    }
    bool oneRow = true;
    for (int i = 0; i < g.grid.size(); ++i)
        oneRow = oneRow && g.grid[i] == QPoint(i, 0);
    if (oneRow)
        g.grid.clear();
    if (!name.isEmpty())
        g.name = name;
    if (g.name.isEmpty())
        g.name = tr("Group %1").arg(id);
    m_groups.insert(id, g);
    notifyChanged(GroupsPart);
    return true;
}

void Show::setGroup(const Group &g)
{
    m_groups.insert(g.id, g);
    notifyChanged(GroupsPart);
}

void Show::deleteGroup(int id)
{
    if (m_groups.remove(id))
        notifyChanged(GroupsPart | SequencesPart | ExecutorsPart);
}

// ===========================================================================
// Presets
// ===========================================================================

const QMap<int, Preset> &Show::presets(int type) const
{
    static const QMap<int, Preset> empty;
    auto it = m_presets.constFind(type);
    return it == m_presets.constEnd() ? empty : it.value();
}

const Preset *Show::preset(int type, int id) const
{
    auto t = m_presets.constFind(type);
    if (t == m_presets.constEnd())
        return nullptr;
    auto p = t->constFind(id);
    return p == t->constEnd() ? nullptr : &p.value();
}

bool Show::storePreset(int type, int id, StoreMode mode, const QString &name, std::optional<PresetScope> scope)
{
    if (type < 1 || type > kPresetTypeAll)
        return false;
    if (mode == StoreMode::Remove)
        return removeFromPreset(type, id);
    Preset p;
    const bool existed = preset(type, id) != nullptr;
    if (mode == StoreMode::Merge && existed)
        p = *preset(type, id);
    p.type = type;
    p.id = id;
    if (!name.isEmpty())
        p.name = name;
    const PresetScope layer = scope ? *scope : defaultPresetLayer(type);
    if (mode == StoreMode::Overwrite) {
        p.universal.clear();
        p.perType.clear();
        p.perFixture.clear();
    }

    // Write one layer. For Universal and Global the first fixture (in selection order) with a
    // value sets it.
    bool any = false;
    QVector<QPair<int, QString>> stored;
    QSet<QString> universalSet;
    QSet<QString> typeSet;
    QVector<int> order = m_selection;
    for (auto f = m_programmer.begin(); f != m_programmer.end(); ++f)
        if (!order.contains(f.key()))
            order << f.key();
    for (int fid : order) {
        auto f = m_programmer.constFind(fid);
        if (f == m_programmer.constEnd())
            continue;
        const Fixture *fx = fixture(fid);
        const QString typeId = fx ? fx->typeId : QString();
        for (auto a = f->begin(); a != f->end(); ++a) {
            if (type != kPresetTypeAll && int(featureOf(a.key())) != type)
                continue;
            const double v = resolveValue(fid, a.key(), a.value());
            if (layer == PresetScope::Fixture) {
                p.perFixture[fid][a.key()] = v;
            } else if (layer == PresetScope::Universal) {
                if (!universalSet.contains(a.key())) {
                    p.universal.insert(a.key(), v);
                    universalSet.insert(a.key());
                }
            } else {
                const QString typeKey = typeId + '\n' + a.key();
                if (!typeId.isEmpty() && !typeSet.contains(typeKey)) {
                    p.perType[typeId].insert(a.key(), v);
                    typeSet.insert(typeKey);
                }
            }
            stored.append({fid, a.key()});
            any = true;
        }
    }
    // Running effects that drive this preset's feature go into the preset too (without fixtures).
    if (mode == StoreMode::Overwrite)
        p.effects.clear();
    // Their spread (phase layout) goes with them, and the preset's layer says where they play:
    // Universal on whatever the preset is applied to, Global on fixtures of the same types,
    // Selective on these fixtures.
    for (const EffectInstance &inst : m_progEffects) {
        const Effect *e = effect(inst.effectId);
        if (!e || (type != kPresetTypeAll && !e->features().contains(static_cast<Feature>(type))))
            continue;
        EffectInstance spec = inst;
        if (layer == PresetScope::Fixture) {
            spec.scope = EffectInstance::Selective;
        } else if (layer == PresetScope::Type) {
            spec.scope = EffectInstance::Global;
            for (int fid : inst.fixtures)
                if (const Fixture *fx = fixture(fid); fx && !spec.types.contains(fx->typeId))
                    spec.types << fx->typeId;
            spec.fixtures.clear();
        } else {
            spec.scope = EffectInstance::Universal;
            spec.fixtures.clear();
        }
        for (int i = p.effects.size() - 1; i >= 0; --i)
            if (p.effects[i].effectId == spec.effectId && p.effects[i].scope == spec.scope)
                p.effects.removeAt(i);
        p.effects.append(spec);
        any = true;
    }
    if (!any) {
        emit message(tr("No %1 values in the programmer to store").arg(presetTypeName(type)));
        return false;
    }
    if (p.name.isEmpty() && type == int(Feature::Color))
        p.name = colorName();   // picked from the color picker
    if (p.name.isEmpty())
        p.name = tr("%1 %2").arg(presetTypeName(type)).arg(id);
    m_presets[type].insert(id, p);

    // The programmer now references the preset it just created.
    for (const auto &s : stored) {
        ValueRef &r = m_programmer[s.first][s.second];
        r.presetType = type;
        r.presetId = id;
    }
    notifyChanged(PresetsPart | ProgrammerPart);
    return true;
}

bool Show::removeFromPreset(int type, int id)
{
    // The programmer's fixtures and attributes come out of every layer of the preset, and its
    // running effects out of the preset's effects. Nothing left: the preset goes.
    const Preset *cur = preset(type, id);
    if (!cur)
        return false;
    Preset p = *cur;
    bool any = false;
    for (auto f = m_programmer.cbegin(); f != m_programmer.cend(); ++f) {
        const Fixture *fx = fixture(f.key());
        for (auto a = f->cbegin(); a != f->cend(); ++a) {
            if (p.perFixture.contains(f.key()) && p.perFixture[f.key()].remove(a.key())) {
                any = true;
                if (p.perFixture[f.key()].isEmpty())
                    p.perFixture.remove(f.key());
            }
            if (fx && p.perType.contains(fx->typeId) && p.perType[fx->typeId].remove(a.key())) {
                any = true;
                if (p.perType[fx->typeId].isEmpty())
                    p.perType.remove(fx->typeId);
            }
            if (p.universal.remove(a.key()))
                any = true;
        }
    }
    for (const EffectInstance &inst : m_progEffects)
        for (int i = int(p.effects.size()) - 1; i >= 0; --i)
            if (p.effects[i].effectId == inst.effectId) {
                p.effects.removeAt(i);
                any = true;
            }
    if (!any) {
        emit message(tr("Nothing in the programmer is in Preset %1").arg(presetRef(type, id)));
        return false;
    }
    if (p.universal.isEmpty() && p.perType.isEmpty() && p.perFixture.isEmpty() && p.effects.isEmpty())
        deletePreset(type, id);
    else
        setPreset(p);
    return true;
}

void Show::setPreset(const Preset &p)
{
    m_presets[p.type].insert(p.id, p);
    notifyChanged(PresetsPart | ProgrammerPart);
}

void Show::deletePreset(int type, int id)
{
    if (m_presets[type].remove(id))
        notifyChanged(PresetsPart | ProgrammerPart | SequencesPart);
}

bool Show::resolvePreset(int type, int id, int fid, const QString &attribute, double *out) const
{
    const Preset *p = preset(type, id);
    return p && presetValue(*p, fid, attribute, out);
}

bool Show::presetValue(const Preset &p, int fid, const QString &attribute, double *out) const
{
    const Fixture *f = fixture(fid);
    return p.lookup(fid, f ? f->typeId : QString(), attribute, out);
}

// ===========================================================================
// Programmer
// ===========================================================================

void Show::select(const QVector<int> &fids, SelectMode mode)
{
    m_stepList.clear();
    m_stepIndex = -1;
    if (mode == SelectMode::Replace) {
        rememberSelection();
        m_selection.clear();
        m_selGrid.clear();
        m_gridCursor = QPoint();
    }
    for (int fid : expandMasters(fids)) {
        if (!hasFixture(fid))
            continue;
        if (mode == SelectMode::Remove) {
            m_selection.removeAll(fid);
            m_selGrid.remove(fid);
        } else if (!m_selection.contains(fid)) {
            m_selection.append(fid);
            m_selGrid.insert(fid, m_gridCursor);   // along X, in the row being filled
            m_gridCursor.rx()++;
        }
    }
    if (m_selection.isEmpty())
        m_gridCursor = QPoint();
    notifyChanged(ProgrammerPart);
}

void Show::putProgrammer(int fid, const QString &attribute, ValueRef r)
{
    // A new value keeps the attribute's individual fade and delay.
    AttrValues &attrs = m_programmer[fid];
    if (!r.hasTiming()) {
        const auto old = attrs.constFind(attribute);
        if (old != attrs.constEnd()) {
            r.fade = old->fade;
            r.delay = old->delay;
        }
    }
    attrs[attribute] = r;
}

void Show::selectGroup(int id, SelectMode mode)
{
    const Group *g = group(id);
    if (!g)
        return;
    if (mode == SelectMode::Remove || g->grid.size() != g->fixtures.size()) {
        select(g->fixtures, mode);
        return;
    }
    // A group with a matrix layout keeps it: on rows of its own after what's selected.
    if (mode == SelectMode::Replace)
        select({}, SelectMode::Replace);
    int top = m_gridCursor.y() + (m_gridCursor.x() > 0 ? 1 : 0);
    int minX = INT_MAX, minY = INT_MAX, maxY = 0;
    for (const QPoint &p : g->grid) {
        minX = std::min(minX, p.x());
        minY = std::min(minY, p.y());
    }
    QPoint last;
    bool any = false;
    for (int i = 0; i < g->fixtures.size(); ++i) {
        const int fid = g->fixtures[i];
        if (!hasFixture(fid) || m_selection.contains(fid))
            continue;
        const QPoint at(g->grid[i].x() - minX, top + g->grid[i].y() - minY);
        m_selection.append(fid);
        m_selGrid.insert(fid, at);
        maxY = std::max(maxY, at.y());
        if (!any || at.y() > last.y() || (at.y() == last.y() && at.x() > last.x()))
            last = at;
        any = true;
    }
    if (any)
        m_gridCursor = QPoint(last.x() + 1, last.y());
    m_stepList.clear();
    m_stepIndex = -1;
    notifyChanged(ProgrammerPart);
}

QVector<QPoint> Show::selectionGrid(const QVector<int> &fids) const
{
    QVector<QPoint> out;
    out.reserve(fids.size());
    for (int fid : fids)
        out << m_selGrid.value(fid);
    return out;
}

void Show::nextY()
{
    if (m_gridCursor.x() > 0)
        m_gridCursor = QPoint(0, m_gridCursor.y() + 1);
    notifyChanged(ProgrammerPart);
}

void Show::setGridCursor(const QPoint &at)
{
    m_gridCursor = QPoint(std::max(0, at.x()), std::max(0, at.y()));
    notifyChanged(ProgrammerPart);
}

void Show::placeInGrid(const QVector<int> &fids, const QPoint &at)
{
    QPoint p(std::max(0, at.x()), std::max(0, at.y()));
    for (int fid : fids) {
        if (!m_selGrid.contains(fid))
            continue;
        for (auto it = m_selGrid.begin(); it != m_selGrid.end(); ++it)   // whoever's there moves to where this was
            if (it.key() != fid && it.value() == p && !fids.contains(it.key()))
                it.value() = m_selGrid.value(fid);
        m_selGrid[fid] = p;
        p.rx()++;
    }
    m_gridCursor = p;
    notifyChanged(ProgrammerPart);
}

void Show::fillGridArea(const QPoint &from, const QPoint &to)
{
    const int x0 = std::max(0, std::min(from.x(), to.x())), x1 = std::max(0, std::max(from.x(), to.x()));
    const int y0 = std::max(0, std::min(from.y(), to.y()));
    const int width = x1 - x0 + 1;
    for (int i = 0; i < m_selection.size(); ++i)
        m_selGrid[m_selection[i]] = QPoint(x0 + i % width, y0 + i / width);
    const int n = int(m_selection.size());
    m_gridCursor = QPoint(x0 + n % width, y0 + n / width);
    notifyChanged(ProgrammerPart);
}

void Show::moveInGrid(const QVector<int> &fidsIn, const QPoint &offsetIn)
{
    QVector<int> fids;
    for (int fid : fidsIn)
        if (m_selGrid.contains(fid) && !fids.contains(fid))
            fids << fid;
    if (fids.isEmpty() || offsetIn.isNull())
        return;
    QPoint offset = offsetIn;
    for (int fid : fids) {   // not past the top or left edge
        const QPoint g = m_selGrid.value(fid);
        offset.setX(std::max(offset.x(), -g.x()));
        offset.setY(std::max(offset.y(), -g.y()));
    }
    if (offset.isNull())
        return;
    // Dropped onto other fixtures, they stack: one place in the selection order (the same step
    // for Next, the same phase and time along the matrix).
    for (int fid : fids)
        m_selGrid[fid] += offset;
    notifyChanged(ProgrammerPart);
}

QVector<QVector<int>> Show::selectionPlaces(const QVector<int> &fids) const
{
    QVector<QVector<int>> places;
    QHash<QPoint, int> at;
    for (int fid : fids) {
        const auto g = m_selGrid.constFind(fid);
        if (g == m_selGrid.constEnd()) {
            places.append(QVector<int>{fid});
            continue;
        }
        const auto p = at.constFind(*g);
        if (p != at.constEnd()) {
            places[*p] << fid;
        } else {
            at.insert(*g, int(places.size()));
            places.append(QVector<int>{fid});
        }
    }
    return places;
}

int Show::shuffleSelection()
{
    QVector<int> &list = m_stepList.isEmpty() ? m_selection : m_stepList;
    if (list.size() < 2)
        return int(list.size());
    QVector<QPoint> places;   // the places, in the order they are now
    for (int fid : list)
        places << m_selGrid.value(fid);
    std::shuffle(list.begin(), list.end(), *QRandomGenerator::global());
    for (int i = 0; i < list.size(); ++i)
        m_selGrid[list[i]] = places[i];
    if (!m_stepList.isEmpty()) {   // stepping: start again from the whole (shuffled) selection
        m_selection = m_stepList;
        m_stepIndex = -1;
    }
    notifyChanged(ProgrammerPart);
    return int(list.size());
}

void Show::resetGrid()
{
    m_selGrid.clear();
    for (int i = 0; i < m_selection.size(); ++i)
        m_selGrid.insert(m_selection[i], QPoint(i, 0));
    m_gridCursor = QPoint(int(m_selection.size()), 0);
    notifyChanged(ProgrammerPart);
}

void Show::setAttribute(const QString &attribute, double value)
{
    for (int fid : workingSelection())
        if (fixtureHas(fid, attribute))
            putProgrammer(fid, attribute, ValueRef{clampValue(fid, attribute, value), 0, 0});
    notifyChanged(ProgrammerPart);
}

void Show::setAttribute(int fid, const QString &attribute, double value)
{
    if (!fixtureHas(fid, attribute))
        return;
    putProgrammer(fid, attribute, ValueRef{clampValue(fid, attribute, value), 0, 0});
    notifyChanged(ProgrammerPart);
}

void Show::nudgeAttribute(const QString &attribute, double delta)
{
    for (int fid : workingSelection()) {
        if (!fixtureHas(fid, attribute))
            continue;
        double base;
        auto f = m_programmer.constFind(fid);
        if (f != m_programmer.constEnd() && f->contains(attribute))
            base = resolveValue(fid, attribute, f->value(attribute));
        else
            base = m_lastOutput.value(fid).value(attribute, defaultValue(fid, attribute));
        putProgrammer(fid, attribute, ValueRef{clampValue(fid, attribute, base + delta * valueSpan(fid, attribute)), 0, 0});
    }
    notifyChanged(ProgrammerPart);
}

int Show::flip(const QVector<int> &fidsIn)
{
    const QVector<int> fids = fidsIn.isEmpty() ? workingSelection() : fidsIn;
    auto current = [this](int fid, const QString &a) {
        auto f = m_programmer.constFind(fid);
        if (f != m_programmer.constEnd() && f->contains(a))
            return resolveValue(fid, a, f->value(a));
        return m_lastOutput.value(fid).value(a, defaultValue(fid, a));
    };
    int n = 0;
    for (int fid : fids) {
        const ChannelDef *pan = channelOf(fid, QStringLiteral("Pan"));
        const ChannelDef *tilt = channelOf(fid, QStringLiteral("Tilt"));
        if (!pan || !tilt)
            continue;
        // Pointing the same way: pan half a turn round (whichever way stays in range), tilt
        // mirrored through straight up.
        const double p = current(fid, QStringLiteral("Pan")), t = current(fid, QStringLiteral("Tilt"));
        auto fits = [](const ChannelDef *c, double v) { return v >= c->minValue() - 1e-6 && v <= c->maxValue() + 1e-6; };
        const bool up = fits(pan, p + 180.0), down = fits(pan, p - 180.0);
        const double nt = -t;
        if ((!up && !down) || !fits(tilt, nt))
            continue;   // no room to go round
        // Of the two ways round, the one nearer the middle of the range.
        const double np = up && down ? (std::abs(p + 180.0) <= std::abs(p - 180.0) ? p + 180.0 : p - 180.0)
                                     : (up ? p + 180.0 : p - 180.0);
        putProgrammer(fid, QStringLiteral("Pan"), ValueRef{np, 0, 0});
        putProgrammer(fid, QStringLiteral("Tilt"), ValueRef{nt, 0, 0});
        ++n;
    }
    if (n)
        notifyChanged(ProgrammerPart);
    return n;
}

bool Show::applyPreset(int type, int id)
{
    const Preset *p = preset(type, id);
    if (!p)
        return false;
    if (m_selection.isEmpty()) {
        emit message(tr("Select fixtures before applying a preset"));
        return false;
    }
    const QStringList attrs = p->attributes();
    bool any = false;
    QHash<int, QSet<Feature>> stomped;   // fixture -> features the preset gave a value
    for (int fid : workingSelection()) {
        for (const QString &a : attrs) {
            double v;
            if (fixtureHas(fid, a) && presetValue(*p, fid, a, &v)) {
                putProgrammer(fid, a, ValueRef{v, type, id});
                stomped[fid].insert(featureOf(a));
                any = true;
            }
        }
    }
    // Stomp: a preset's values stop the programmer's effects on those features of
    // those fixtures (the preset's own effects go back on just below).
    for (int i = m_progEffects.size() - 1; i >= 0; --i) {
        EffectInstance &inst = m_progEffects[i];
        const Effect *e = effect(inst.effectId);
        if (!e)
            continue;
        const QList<Feature> features = e->features();
        for (int k = inst.fixtures.size() - 1; k >= 0; --k) {
            const QSet<Feature> fs = stomped.value(inst.fixtures[k]);
            for (Feature f : features)
                if (fs.contains(f)) {
                    inst.fixtures.removeAt(k);
                    break;
                }
        }
        if (inst.fixtures.isEmpty())
            m_progEffects.removeAt(i);
    }
    for (const EffectInstance &spec : p->effects)
        any |= applyEffectInstance(spec, presetEffectFixtures(spec, workingSelection()));
    notifyChanged(ProgrammerPart);
    return any;
}

QHash<QString, double> Show::colorSnapshot() const
{
    QHash<QString, double> snap;
    for (auto f = m_programmer.begin(); f != m_programmer.end(); ++f)
        for (auto a = f->begin(); a != f->end(); ++a)
            if (featureOf(a.key()) == Feature::Color)
                snap.insert(QString::number(f.key()) + '\n' + a.key(), resolveValue(f.key(), a.key(), a.value()));
    return snap;
}

void Show::setColorName(const QString &name)
{
    m_colorName = name;
    m_colorSnapshot = name.isEmpty() ? QHash<QString, double>() : colorSnapshot();
}

QString Show::colorName() const
{
    if (m_colorName.isEmpty() || m_colorSnapshot.isEmpty())
        return QString();
    const QHash<QString, double> now = colorSnapshot();
    if (now.size() != m_colorSnapshot.size())
        return QString();
    for (auto it = now.begin(); it != now.end(); ++it) {
        auto was = m_colorSnapshot.constFind(it.key());
        if (was == m_colorSnapshot.constEnd() || std::abs(*was - it.value()) > 1e-6)
            return QString();
    }
    return m_colorName;
}

void Show::removeProgrammerValues(const QVector<int> &fids)
{
    for (int fid : fids)
        m_programmer.remove(fid);
    removeEffectsFrom(fids);
    notifyChanged(ProgrammerPart);
}

void Show::clearSelection()
{
    rememberSelection();
    m_selection.clear();
    m_stepList.clear();
    m_stepIndex = -1;
    m_activeSpread = Spread();   // spreads belong to the selection
    m_activeSpreadY = Spread::none(Spread::Axis::Y);
    m_selGrid.clear();
    m_gridCursor = QPoint();
    notifyChanged(ProgrammerPart);
}

void Show::clearProgrammer()
{
    m_programmer.clear();
    m_progEffects.clear();
    notifyChanged(ProgrammerPart | EffectsPart);
}

void Show::clearAll()
{
    rememberSelection();
    m_selection.clear();
    m_stepList.clear();
    m_stepIndex = -1;
    m_activeSpread = Spread();
    m_activeSpreadY = Spread::none(Spread::Axis::Y);
    m_selGrid.clear();
    m_gridCursor = QPoint();
    m_programmer.clear();
    m_progEffects.clear();
    notifyChanged(ProgrammerPart | EffectsPart);
}

QString Show::clearStep()
{
    if (!m_selection.isEmpty()) {
        clearSelection();
        return tr("Selection cleared");
    }
    clearProgrammer();
    return tr("Programmer cleared");
}

void Show::rememberSelection()
{
    const QVector<int> &whole = m_stepList.isEmpty() ? m_selection : m_stepList;
    if (!whole.isEmpty())
        m_lastSelection = whole;
}

QString Show::stepSelection(int direction)
{
    if (m_stepList.isEmpty()) {
        if (selectionPlaces(m_selection).size() < 2)
            return m_selection.isEmpty() ? tr("Select fixtures first, then Next steps through them")
                                         : m_selection.size() == 1 ? tr("Only one fixture is selected")
                                                                   : tr("The selected fixtures are stacked in one place");
        m_stepList = m_selection;
        m_stepIndex = -1;
    }
    // A step is a place in the selection matrix: fixtures stacked there step together.
    const QVector<QVector<int>> places = selectionPlaces(m_stepList);
    const int n = int(places.size());
    // -1 (the whole selection) sits between the last and the first.
    m_stepIndex += direction > 0 ? 1 : -1;
    if (m_stepIndex >= n)
        m_stepIndex = -1;
    else if (m_stepIndex < -1)
        m_stepIndex = n - 1;
    m_selection = m_stepIndex < 0 ? m_stepList : places[m_stepIndex];
    notifyChanged(ProgrammerPart);
    if (m_stepIndex < 0)
        return tr("All %1 fixtures").arg(m_stepList.size());
    QStringList ids;
    for (int fid : places[m_stepIndex])
        ids << idText(fid);
    return tr("Fixture %1  (%2 of %3)").arg(ids.join(QStringLiteral(" + "))).arg(m_stepIndex + 1).arg(n);
}

QString Show::wholeSelection()
{
    if (m_stepList.isEmpty())
        return tr("%1 selected").arg(m_selection.size());
    m_selection = m_stepList;
    m_stepList.clear();
    m_stepIndex = -1;
    notifyChanged(ProgrammerPart);
    return tr("All %1 fixtures").arg(m_selection.size());
}

bool Show::reselectLast()
{
    QVector<int> last;
    for (int fid : m_lastSelection)
        if (hasFixture(fid))
            last << fid;
    if (last.isEmpty())
        return false;
    const QVector<int> now = m_stepList.isEmpty() ? m_selection : m_stepList;
    m_selection = last;
    m_stepList.clear();
    m_stepIndex = -1;
    if (!now.isEmpty())
        m_lastSelection = now;
    notifyChanged(ProgrammerPart);
    return true;
}

QVector<int> Show::withSubfixtures(const QVector<int> &fids) const
{
    QVector<int> out;
    for (int fid : fids) {
        if (!out.contains(fid))
            out << fid;
        for (int c : cellsOf(fid))
            if (!out.contains(c))
                out << c;
    }
    return out;
}

QStringList Show::matchingAttributes(int fid, const QString &attribute, int feature) const
{
    QStringList out;
    const FixtureMode *m = fixtureMode(fid);
    if (!m)
        return out;
    for (const ChannelDef &c : m->channels) {
        if (!attribute.isEmpty() && c.attribute.compare(attribute, Qt::CaseInsensitive) != 0
            && attributeLabel(c.attribute).compare(attribute, Qt::CaseInsensitive) != 0)
            continue;
        if (feature && int(featureOf(c.attribute)) != feature)
            continue;
        if (!out.contains(c.attribute))
            out << c.attribute;
    }
    return out;
}

int Show::park(const QVector<int> &fids, const QString &attribute, int feature)
{
    int n = 0;
    for (int fid : withSubfixtures(fids))
        for (const QString &a : matchingAttributes(fid, attribute, feature)) {
            // Where it is on stage right now.
            const double v = m_lastOutput.value(fid).value(a, defaultValue(fid, a));
            m_parked[fid][a] = v;
            ++n;
        }
    if (n)
        notifyChanged(ParkPart);
    return n;
}

int Show::unpark(const QVector<int> &fids, const QString &attribute, int feature)
{
    int n = 0;
    const QVector<int> targets = fids.isEmpty() ? QVector<int>(m_parked.keyBegin(), m_parked.keyEnd()) : withSubfixtures(fids);
    for (int fid : targets) {
        auto f = m_parked.find(fid);
        if (f == m_parked.end())
            continue;
        for (auto a = f->begin(); a != f->end();) {
            const bool match = (attribute.isEmpty() || a.key().compare(attribute, Qt::CaseInsensitive) == 0
                                || attributeLabel(a.key()).compare(attribute, Qt::CaseInsensitive) == 0)
                               && (!feature || int(featureOf(a.key())) == feature);
            if (match) {
                a = f->erase(a);
                ++n;
            } else {
                ++a;
            }
        }
        if (f->isEmpty())
            m_parked.erase(f);
    }
    if (n)
        notifyChanged(ParkPart);
    return n;
}

bool Show::storeDefaults(StoreMode mode)
{
    if (m_programmer.isEmpty()) {
        emit message(tr("Programmer is empty: set the values to rest at first"));
        return false;
    }
    if (mode == StoreMode::Overwrite)
        m_defaults.clear();
    for (auto f = m_programmer.begin(); f != m_programmer.end(); ++f)
        for (auto a = f->begin(); a != f->end(); ++a)
            m_defaults[f.key()][a.key()] = a.value();
    notifyChanged(SettingsPart | ProgrammerPart);
    return true;
}

void Show::clearDefaults(const QVector<int> &fids)
{
    if (fids.isEmpty())
        m_defaults.clear();
    else
        for (int fid : fids)
            m_defaults.remove(fid);
    notifyChanged(SettingsPart | ProgrammerPart);
}

int Show::home(const QVector<int> &fidsIn, const QStringList &attributes)
{
    QVector<int> fids = fidsIn;
    if (fids.isEmpty())
        fids = fixtureIds();
    int n = 0;
    for (int fid : fids) {
        const FixtureMode *m = fixtureMode(fid);
        if (!m)
            continue;
        for (const QString &a : m->attributes()) {
            if (!attributes.isEmpty() && !attributes.contains(a))
                continue;
            // Keep a stored default's preset reference; otherwise the plain value.
            ValueRef r;
            auto f = m_defaults.constFind(fid);
            if (f != m_defaults.constEnd() && f->contains(a))
                r = f->value(a);
            else
                r.value = typeDefault(fid, a);
            putProgrammer(fid, a, r);
            ++n;
        }
    }
    if (n)
        notifyChanged(ProgrammerPart);
    return n;
}

double Show::resolveValue(int fid, const QString &attribute, const ValueRef &v) const
{
    double out;
    if (v.isPreset() && resolvePreset(v.presetType, v.presetId, fid, attribute, &out))
        return out;
    return v.value;
}

RawTable Show::programmerOutput() const
{
    RawTable out;
    for (auto f = m_programmer.begin(); f != m_programmer.end(); ++f)
        for (auto a = f->begin(); a != f->end(); ++a)
            out[f.key()][a.key()] = resolveValue(f.key(), a.key(), a.value());
    return out;
}

// ===========================================================================
// Sequences, cues, blueprints
// ===========================================================================

const Sequence *Show::sequence(int id) const
{
    auto it = m_sequences.constFind(id);
    return it == m_sequences.constEnd() ? nullptr : &it.value();
}

Sequence *Show::sequenceMutable(int id)
{
    auto it = m_sequences.find(id);
    return it == m_sequences.end() ? nullptr : &it.value();
}

Sequence &Show::ensureSequence(int id)
{
    auto it = m_sequences.find(id);
    if (it == m_sequences.end()) {
        Sequence s;
        s.id = id;
        s.name = tr("Sequence %1").arg(id);
        it = m_sequences.insert(id, s);
        notifyChanged(SequencesPart);
    }
    return it.value();
}

void Show::setSequence(const Sequence &s)
{
    m_sequences.insert(s.id, s);
    notifyChanged(SequencesPart | ExecutorsPart);
}

void Show::deleteSequence(int id)
{
    if (!m_sequences.remove(id))
        return;
    for (Executor &e : m_executors)
        if (e.sequenceId == id) {
            e.sequenceId = 0;
            e.state = std::make_shared<PlaybackState>();
        }
    notifyChanged(SequencesPart | ExecutorsPart);
}

void Show::setSelectedSequence(int id)
{
    m_selectedSequence = id;
    notifyChanged(SequencesPart);
}

bool Show::storeCue(int sequenceId, double number, StoreMode mode, double *storedNumber)
{
    Sequence &s = ensureSequence(sequenceId);
    if (number < 0)
        number = s.cues.isEmpty() ? 1.0 : std::floor(s.cues.last().number) + 1.0;

    int idx = s.indexOf(number);
    if (mode == StoreMode::Remove) {
        // The programmer's fixtures and attributes, and its effects, come out of the cue.
        if (idx < 0)
            return false;
        Cue &c = s.cues[idx];
        for (auto f = m_programmer.cbegin(); f != m_programmer.cend(); ++f) {
            if (!c.values.contains(f.key()))
                continue;
            for (auto a = f->cbegin(); a != f->cend(); ++a)
                c.values[f.key()].remove(a.key());
            if (c.values[f.key()].isEmpty())
                c.values.remove(f.key());
        }
        for (const EffectInstance &inst : m_progEffects)
            for (int i = int(c.effects.size()) - 1; i >= 0; --i)
                if (c.effects[i].effectId == inst.effectId)
                    c.effects.removeAt(i);
        if (storedNumber)
            *storedNumber = number;
        notifyChanged(SequencesPart | ExecutorsPart);
        return true;
    }
    Cue cue;
    if (idx >= 0) {
        cue = s.cues[idx];
        if (mode == StoreMode::Overwrite) {
            cue.values.clear();
            cue.blueprints.clear();
            cue.effects.clear();
        }
    } else {
        cue.number = number;
        cue.name = tr("Cue %1").arg(cue.displayNumber());
        cue.fade = m_defaultCueFade;
        cue.delay = m_defaultCueDelay;
    }
    for (auto f = m_programmer.begin(); f != m_programmer.end(); ++f)
        for (auto a = f->begin(); a != f->end(); ++a)
            cue.values[f.key()][a.key()] = a.value();
    for (const EffectInstance &inst : m_progEffects) {
        for (int i = cue.effects.size() - 1; i >= 0; --i)
            if (cue.effects[i].effectId == inst.effectId)
                cue.effects.removeAt(i);
        cue.effects.append(inst);
    }
    s.insertSorted(cue);
    if (storedNumber)
        *storedNumber = number;
    notifyChanged(SequencesPart | ExecutorsPart);
    return true;
}

bool Show::addEmptyCue(int sequenceId, double number, double *storedNumber)
{
    Sequence &s = ensureSequence(sequenceId);
    if (number < 0)
        number = s.cues.isEmpty() ? 1.0 : std::floor(s.cues.last().number) + 1.0;
    if (s.indexOf(number) >= 0)
        return false;
    Cue cue;
    cue.number = number;
    cue.name = tr("Cue %1").arg(cue.displayNumber());
    cue.fade = m_defaultCueFade;
    cue.delay = m_defaultCueDelay;
    s.insertSorted(cue);
    if (storedNumber)
        *storedNumber = number;
    notifyChanged(SequencesPart | ExecutorsPart);
    return true;
}

bool Show::deleteCue(int sequenceId, double number)
{
    Sequence *s = sequenceMutable(sequenceId);
    if (!s)
        return false;
    int idx = s->indexOf(number);
    if (idx < 0)
        return false;
    s->cues.removeAt(idx);
    for (Executor &e : m_executors)
        if (e.sequenceId == sequenceId && e.pb().cueIndex >= s->cues.size())
            e.pb().cueIndex = s->cues.size() - 1;
    notifyChanged(SequencesPart | ExecutorsPart);
    return true;
}

bool Show::addBlueprintLine(int sequenceId, double number, const BlueprintLine &line)
{
    Sequence &s = ensureSequence(sequenceId);
    int idx = s.indexOf(number);
    if (idx < 0) {
        Cue c;
        c.number = number;
        c.name = tr("Cue %1").arg(c.displayNumber());
        c.fade = m_defaultCueFade;
        c.delay = m_defaultCueDelay;
        s.insertSorted(c);
        idx = s.indexOf(number);
    }
    s.cues[idx].blueprints.append(line);
    notifyChanged(SequencesPart);
    return true;
}

QVector<int> Show::blueprintFixtures(const BlueprintLine &line, QVector<QPoint> *grid) const
{
    QVector<int> out;
    QVector<QPoint> places;
    const Group *g = group(line.groupId);
    if (!g)
        return out;
    const bool hasGrid = g->grid.size() == g->fixtures.size();
    const int every = std::max(1, line.every);
    for (int i = 0; i < g->fixtures.size(); ++i)
        if (i % every == line.offset % every && hasFixture(g->fixtures[i])) {
            out.append(g->fixtures[i]);
            places << (hasGrid ? g->grid[i] : QPoint(int(places.size()), 0));
        }
    // The line's spread works along its axis of the group's layout.
    if (const Spread *m = spread(line.spreadId))
        out = applySpreads(m->onX ? m : nullptr, m->onY ? m : nullptr, out, &places);
    if (grid)
        *grid = places;
    return out;
}

TimingTable Show::cueTiming(const Cue &cue) const
{
    TimingTable out;
    for (const BlueprintLine &line : cue.blueprints) {
        if (line.fadeTimes.isEmpty() && line.delayTimes.isEmpty())
            continue;
        const Spread *m = spread(line.spreadId);
        QVector<QPoint> grid;
        const QVector<int> fids = blueprintFixtures(line, &grid);
        // Across the group's layout, or down it, by the line's spread (blocks, wings, direction).
        const QVector<double> frac = gridTimeFractions(m && m->onX ? m : nullptr, m && m->onY ? m : nullptr, fids, grid);
        QStringList attrs;
        for (const PresetRef &ref : line.presets)
            if (const Preset *p = preset(ref.first, ref.second))
                for (const QString &a : p->attributes())
                    if (!attrs.contains(a))
                        attrs << a;
        if (line.dimmer >= 0 && !attrs.contains(QStringLiteral("Dimmer")))
            attrs << QStringLiteral("Dimmer");
        attrs << QStringLiteral("*");   // the line's effects
        for (int i = 0; i < fids.size(); ++i) {
            AttrTiming t;
            if (!line.fadeTimes.isEmpty())
                t.fade = alongPoints(line.fadeTimes, frac[i]);
            if (!line.delayTimes.isEmpty())
                t.delay = alongPoints(line.delayTimes, frac[i]);
            for (const QString &a : attrs)
                if (a == QLatin1String("*") || fixtureHas(fids[i], a))
                    out[fids[i]][a] = t;
        }
    }
    // The cue's own values with individual times win, as their values do.
    for (auto f = cue.values.begin(); f != cue.values.end(); ++f)
        for (auto a = f->begin(); a != f->end(); ++a) {
            if (!a->hasTiming())
                continue;
            const AttrTiming t{a->fade, a->delay};
            out[f.key()][a.key()] = t;
            if (!out[f.key()].contains(QStringLiteral("*")))   // its effects fade with its values
                out[f.key()][QStringLiteral("*")] = t;
        }
    return out;
}

int Show::dimmerPresetFor(double level, bool create)
{
    level = std::clamp(level, 0.0, 1.0);
    const int dimmer = int(Feature::Dimmer);
    for (const Preset &p : m_presets.value(dimmer))
        if (p.perFixture.isEmpty() && p.perType.isEmpty() && p.universal.size() == 1 && p.universal.contains("Dimmer")
            && std::fabs(p.universal.value("Dimmer") - level) < 0.0005)
            return p.id;
    if (!create)
        return 0;
    int id = 1;
    while (m_presets.value(dimmer).contains(id))
        ++id;
    Preset p;
    p.type = dimmer;
    p.id = id;
    p.name = level >= 0.9995 ? tr("Full") : level <= 0.0005 ? tr("Out") : QStringLiteral("%1%").arg(std::lround(level * 100));
    p.universal.insert("Dimmer", level);
    m_presets[dimmer].insert(id, p);
    notifyChanged(PresetsPart);
    return id;
}

RawTable Show::evaluateCue(const Cue &cue) const
{
    RawTable out;
    for (const BlueprintLine &line : cue.blueprints) {
        const QVector<int> fids = blueprintFixtures(line);
        for (const PresetRef &ref : line.presets) {
            const Preset *p = preset(ref.first, ref.second);
            if (!p)
                continue;
            const QStringList attrs = p->attributes();
            for (int fid : fids)
                for (const QString &a : attrs) {
                    double v;
                    if (fixtureHas(fid, a) && presetValue(*p, fid, a, &v))
                        out[fid][a] = v;
                }
        }
        if (line.dimmer >= 0)
            for (int fid : fids)
                if (fixtureHas(fid, "Dimmer"))
                    out[fid]["Dimmer"] = line.dimmer;
    }
    for (auto f = cue.values.begin(); f != cue.values.end(); ++f)
        for (auto a = f->begin(); a != f->end(); ++a)
            out[f.key()][a.key()] = resolveValue(f.key(), a.key(), a.value());
    return out;
}

RawTable Show::trackedState(const Sequence &s, int index) const
{
    RawTable out;
    if (index < 0 || index >= s.cues.size())
        return out;
    const int first = s.tracking ? 0 : index;
    for (int i = first; i <= index; ++i) {
        RawTable c = evaluateCue(s.cues[i]);
        for (auto f = c.begin(); f != c.end(); ++f)
            for (auto a = f->begin(); a != f->end(); ++a)
                out[f.key()][a.key()] = a.value();
    }
    return out;
}

QMap<int, QHash<QString, PresetRef>> Show::trackedPresets(const Sequence &s, int index) const
{
    QMap<int, QHash<QString, PresetRef>> out;
    if (index < 0 || index >= s.cues.size())
        return out;
    for (int i = s.tracking ? 0 : index; i <= index; ++i) {
        const Cue &cue = s.cues[i];
        // Same order as evaluateCue: blueprint presets, blueprint dimmer, then the cue's own values.
        for (const BlueprintLine &line : cue.blueprints) {
            const QVector<int> fids = blueprintFixtures(line);
            for (const PresetRef &ref : line.presets) {
                const Preset *p = preset(ref.first, ref.second);
                if (!p)
                    continue;
                const QStringList attrs = p->attributes();
                for (int fid : fids)
                    for (const QString &a : attrs) {
                        double v;
                        if (fixtureHas(fid, a) && presetValue(*p, fid, a, &v))
                            out[fid][a] = ref;
                    }
            }
            if (line.dimmer >= 0)
                for (int fid : fids)
                    if (fixtureHas(fid, "Dimmer"))
                        out[fid]["Dimmer"] = PresetRef(0, 0);
        }
        for (auto f = cue.values.begin(); f != cue.values.end(); ++f)
            for (auto a = f->begin(); a != f->end(); ++a)
                out[f.key()][a.key()] = a->isPreset() ? PresetRef(a->presetType, a->presetId) : PresetRef(0, 0);
    }
    return out;
}

int Show::removeFromCue(int sequenceId, double number, const QVector<int> &fids)
{
    Sequence *s = sequenceMutable(sequenceId);
    int idx = s ? s->indexOf(number) : -1;
    if (idx < 0)
        return 0;
    int removed = 0;
    for (int fid : fids)
        removed += s->cues[idx].values.remove(fid);
    if (removed)
        notifyChanged(SequencesPart);
    return removed;
}

bool Show::renumberSequence(int from, int to)
{
    if (from == to || !m_sequences.contains(from) || m_sequences.contains(to) || to <= 0)
        return false;
    Sequence s = m_sequences.take(from);
    s.id = to;
    m_sequences.insert(to, s);
    for (Executor &e : m_executors)
        if (e.sequenceId == from)
            e.sequenceId = to;
    if (m_selectedSequence == from)
        m_selectedSequence = to;
    notifyChanged(SequencesPart | ExecutorsPart);
    return true;
}

bool Show::buildCue(int sequenceId, double number)
{
    Sequence *s = sequenceMutable(sequenceId);
    if (!s)
        return false;
    int idx = s->indexOf(number);
    if (idx < 0)
        return false;
    Cue &cue = s->cues[idx];
    if (cue.blueprints.isEmpty())
        return false;
    // Blueprint output becomes hard values; preset references are kept so the cue still follows preset edits.
    ValueTable built;
    for (const BlueprintLine &line : cue.blueprints) {
        const QVector<int> fids = blueprintFixtures(line);
        for (const PresetRef &ref : line.presets) {
            const Preset *p = preset(ref.first, ref.second);
            if (!p)
                continue;
            for (int fid : fids)
                for (const QString &a : p->attributes()) {
                    double v;
                    if (fixtureHas(fid, a) && presetValue(*p, fid, a, &v))
                        built[fid][a] = ValueRef{v, ref.first, ref.second};
                }
        }
        if (line.dimmer >= 0)
            for (int fid : fids)
                if (fixtureHas(fid, "Dimmer"))
                    built[fid]["Dimmer"] = ValueRef{line.dimmer, 0, 0};
    }
    // A line's spread times become the values' own individual times.
    const TimingTable times = cueTiming(cue);
    for (auto f = built.begin(); f != built.end(); ++f) {
        const QHash<QString, AttrTiming> ft = times.value(f.key());
        for (auto a = f->begin(); a != f->end(); ++a) {
            const auto t = ft.constFind(a.key());
            if (t != ft.constEnd()) {
                a->fade = t->fade;
                a->delay = t->delay;
            }
        }
    }
    // Existing hard values win, as they did during playback.
    for (auto f = cue.values.begin(); f != cue.values.end(); ++f)
        for (auto a = f->begin(); a != f->end(); ++a)
            built[f.key()][a.key()] = a.value();
    cue.values = built;
    cue.blueprints.clear();
    notifyChanged(SequencesPart);
    return true;
}

// ===========================================================================
// Effects
// ===========================================================================

const Effect *Show::effect(int id) const
{
    auto it = m_effects.constFind(id);
    return it == m_effects.constEnd() ? nullptr : &it.value();
}

void Show::setEffect(const Effect &e)
{
    Effect copy = e;
    if (copy.spreadId < 0)
        copy.spreadId = spreadForLayout(copy.ownLayout(), QString());
    m_effects.insert(copy.id, copy);
    notifyChanged(EffectsPart);
}

int Show::spreadForLayout(const Spread &layout, const QString &name)
{
    auto same = [](const Spread &a, const Spread &b) {
        return a.every == b.every && a.offset == b.offset && a.blocks == b.blocks && a.groups == b.groups && a.wings == b.wings
               && a.direction == b.direction && std::fabs(a.phaseFrom - b.phaseFrom) < 1e-6 && std::fabs(a.phaseTo - b.phaseTo) < 1e-6;
    };
    for (const Spread &m : m_spreads)
        if (same(m, layout))
            return m.id;
    Spread m = layout;
    m.id = 1;
    while (m_spreads.contains(m.id))
        ++m.id;
    if (!name.isEmpty()) {
        m.name = name;
    } else {
        QStringList parts;
        parts << (layout.phaseTo == layout.phaseFrom ? tr("Together") : tr("Chase %1°").arg(layout.phaseTo - layout.phaseFrom));
        if (layout.blocks > 1)
            parts << tr("Blocks %1").arg(layout.blocks);
        if (layout.groups > 0)
            parts << tr("Groups %1").arg(layout.groups);
        if (layout.wings > 1)
            parts << tr("Wings %1").arg(layout.wings);
        if (layout.direction != SpreadDirection::Forward)
            parts << spreadDirectionName(layout.direction);
        m.name = parts.join(QStringLiteral(" · "));
    }
    m_spreads.insert(m.id, m);
    notifyChanged(SpreadsPart);
    return m.id;
}

void Show::deleteEffect(int id)
{
    if (!m_effects.remove(id))
        return;
    removeEffect(id);
    notifyChanged(EffectsPart | SequencesPart);
}

QStringList Show::blueprintProblems(const BlueprintLine &line) const
{
    QStringList out;
    if (line.groupId && !m_groups.contains(line.groupId))
        out << tr("Group %1 was deleted").arg(line.groupId);
    for (const PresetRef &r : line.presets)
        if (!preset(r.first, r.second))
            out << tr("Preset %1 was deleted").arg(presetRef(r.first, r.second));
    for (int id : line.effects)
        if (!m_effects.contains(id))
            out << tr("Effect %1 was deleted").arg(id);
    if (line.spreadId && !m_spreads.contains(line.spreadId))
        out << tr("Spread %1 was deleted").arg(line.spreadId);
    return out;
}

QStringList Show::cueProblems(const Cue &cue) const
{
    QStringList out;
    for (int i = 0; i < cue.blueprints.size(); ++i)
        for (const QString &p : blueprintProblems(cue.blueprints[i]))
            out << tr("Blueprint line %1: %2").arg(i + 1).arg(p);
    QSet<PresetRef> missing;
    for (const AttrValues &attrs : cue.values)
        for (const ValueRef &v : attrs)
            if (v.isPreset() && !preset(v.presetType, v.presetId))
                missing.insert({v.presetType, v.presetId});
    for (const PresetRef &r : missing)
        out << tr("Values use Preset %1, which was deleted").arg(presetRef(r.first, r.second));
    for (const EffectInstance &e : cue.effects)
        if (!m_effects.contains(e.effectId))
            out << tr("Effect %1 was deleted").arg(e.effectId);
    return out;
}

bool Show::renumberEffect(int from, int to)
{
    if (from == to || !m_effects.contains(from) || m_effects.contains(to) || to < 1)
        return false;
    Effect e = m_effects.take(from);
    e.id = to;
    m_effects.insert(to, e);
    auto fix = [&](QVector<EffectInstance> &list) {
        for (EffectInstance &i : list)
            if (i.effectId == from)
                i.effectId = to;
    };
    for (auto &pool : m_presets)
        for (Preset &p : pool)
            fix(p.effects);
    for (Sequence &sq : m_sequences)
        for (Cue &c : sq.cues) {
            fix(c.effects);
            for (BlueprintLine &r : c.blueprints)
                for (int &id : r.effects)
                    if (id == from)
                        id = to;
        }
    fix(m_progEffects);
    notifyChanged(EffectsPart | PresetsPart | SequencesPart | ProgrammerPart);
    return true;
}

bool Show::renumberPreset(int type, int from, int to)
{
    auto &pool = m_presets[type];
    if (from == to || !pool.contains(from) || pool.contains(to) || to < 1)
        return false;
    Preset p = pool.take(from);
    p.id = to;
    pool.insert(to, p);
    auto fixTable = [&](ValueTable &table) {
        for (auto &attrs : table)
            for (ValueRef &v : attrs)
                if (v.presetType == type && v.presetId == from)
                    v.presetId = to;
    };
    for (Sequence &sq : m_sequences)
        for (Cue &c : sq.cues) {
            fixTable(c.values);
            for (BlueprintLine &r : c.blueprints)
                for (PresetRef &ref : r.presets)
                    if (ref.first == type && ref.second == from)
                        ref.second = to;
        }
    for (Effect &e : m_effects)
        for (EffectLayer &l : e.layers)
            for (EffectPoint &pt : l.points)
                if (pt.kind == EffectPoint::Preset && pt.presetType == type && pt.presetId == from)
                    pt.presetId = to;
    fixTable(m_programmer);
    fixTable(m_defaults);
    notifyChanged(PresetsPart | SequencesPart | EffectsPart | ProgrammerPart);
    return true;
}

namespace {
template <typename Table>
Table remapKeys(const Table &t, const QMap<int, int> &map)
{
    Table out;
    for (auto it = t.begin(); it != t.end(); ++it)
        out.insert(map.value(it.key(), it.key()), it.value());
    return out;
}
void remapList(QVector<int> &list, const QMap<int, int> &map)
{
    for (int &fid : list)
        fid = map.value(fid, fid);
}
} // namespace

bool Show::renumberFixtures(const QMap<int, int> &oldToNew, QString *error)
{
    QMap<int, int> map;
    for (auto it = oldToNew.begin(); it != oldToNew.end(); ++it)
        if (it.key() != it.value() && m_fixtures.contains(it.key()))
            map.insert(it.key(), it.value());
    if (map.isEmpty())
        return true;
    QSet<int> taken;
    for (int fid : m_fixtures.keys())
        if (!map.contains(fid))
            taken.insert(fid);
    for (int to : map) {
        if (to < 1 || to > kMaxFixtureId || taken.contains(to)) {
            if (error)
                *error = to < 1 ? tr("IDs start at 1")
                                : to > kMaxFixtureId ? tr("Fixture IDs go up to %1").arg(kMaxFixtureId)
                                                     : tr("ID %1 is already used").arg(to);
            return false;
        }
        taken.insert(to);
    }
    QMap<int, Fixture> fixtures;
    for (Fixture f : m_fixtures) {
        f.fid = map.value(f.fid, f.fid);
        fixtures.insert(f.fid, f);
    }
    // Cells move with their master: 101.3 becomes 205.3.
    for (const Fixture &c : std::as_const(m_cells))
        if (map.contains(c.master))
            map.insert(c.fid, cellId(map.value(c.master), c.cell));
    m_fixtures = fixtures;
    rebuildCells();
    for (Group &g : m_groups)
        remapList(g.fixtures, map);
    for (auto &pool : m_presets)
        for (Preset &p : pool) {
            p.perFixture = remapKeys(p.perFixture, map);
            for (EffectInstance &e : p.effects)
                remapList(e.fixtures, map);
        }
    for (Sequence &sq : m_sequences)
        for (Cue &c : sq.cues) {
            c.values = remapKeys(c.values, map);
            for (EffectInstance &e : c.effects)
                remapList(e.fixtures, map);
        }
    for (EffectInstance &e : m_progEffects)
        remapList(e.fixtures, map);
    for (Executor &e : m_executors) {
        e.pb().from = remapKeys(e.pb().from, map);
        e.pb().to = remapKeys(e.pb().to, map);
        e.pb().current = remapKeys(e.pb().current, map);
    }
    remapList(m_selection, map);
    remapList(m_stepList, map);
    remapList(m_lastSelection, map);
    m_parked = remapKeys(m_parked, map);
    m_programmer = remapKeys(m_programmer, map);
    m_defaults = remapKeys(m_defaults, map);
    m_lastOutput = remapKeys(m_lastOutput, map);
    notifyChanged(PatchPart | GroupsPart | PresetsPart | SequencesPart | ProgrammerPart | EffectsPart);
    return true;
}

bool Show::renumberGroup(int from, int to)
{
    if (from == to || !m_groups.contains(from) || m_groups.contains(to) || to < 1)
        return false;
    Group g = m_groups.take(from);
    g.id = to;
    m_groups.insert(to, g);
    for (Sequence &sq : m_sequences)
        for (Cue &c : sq.cues)
            for (BlueprintLine &r : c.blueprints)
                if (r.groupId == from)
                    r.groupId = to;
    notifyChanged(GroupsPart | SequencesPart);
    return true;
}

int Show::nextFreeEffectId() const
{
    int id = 1;
    while (m_effects.contains(id))
        ++id;
    return id;
}

const Shape *Show::shape(int id) const
{
    auto it = m_shapes.constFind(id);
    return it == m_shapes.constEnd() ? nullptr : &it.value();
}

void Show::setShape(const Shape &s)
{
    m_shapes.insert(s.id, s);
    notifyChanged(EffectsPart);
}

int Show::nextFreeShapeId() const
{
    int id = 1;
    while (m_shapes.contains(id))
        ++id;
    return id;
}

bool Show::applyEffect(int effectId, double rate, double size, double spread)
{
    const Effect *e = effect(effectId);
    if (!e)
        return false;
    const QVector<int> sel = workingSelection();
    if (sel.isEmpty()) {
        emit message(tr("Select fixtures before running an effect"));
        return false;
    }
    const QList<Feature> features = e->features();
    // One effect per feature per fixture: the new one takes these fixtures from older ones.
    for (int i = m_progEffects.size() - 1; i >= 0; --i) {
        EffectInstance &other = m_progEffects[i];
        const Effect *oe = effect(other.effectId);
        bool overlaps = other.effectId == effectId;
        if (oe)
            for (Feature f : oe->features())
                overlaps |= features.contains(f);
        if (!overlaps)
            continue;
        for (int fid : sel)
            other.fixtures.removeAll(fid);
        if (other.fixtures.isEmpty())
            m_progEffects.removeAt(i);
    }
    EffectInstance inst;
    inst.effectId = effectId;
    inst.fixtures = sel;
    inst.grid = selectionGrid(sel);
    if (const Spread *x = liveSpread(Spread::Axis::X)) {   // the spreads lay the effect out
        inst.hasLayout = true;
        inst.layout = *x;
    }
    if (const Spread *y = liveSpread(Spread::Axis::Y)) {
        inst.hasLayoutY = true;
        inst.layoutY = *y;
    }
    inst.rate = rate;
    inst.size = size;
    inst.spread = spread;
    m_progEffects.append(inst);
    notifyChanged(ProgrammerPart | EffectsPart);
    return true;
}

QVector<int> Show::presetEffectFixtures(const EffectInstance &spec, const QVector<int> &candidates) const
{
    QVector<int> out;
    for (int fid : candidates) {
        if (spec.scope == EffectInstance::Selective && !spec.fixtures.contains(fid))
            continue;
        if (spec.scope == EffectInstance::Global) {
            const Fixture *fx = fixture(fid);
            if (!fx || !spec.types.contains(fx->typeId))
                continue;
        }
        out << fid;
    }
    return out;
}

bool Show::applyEffectInstance(const EffectInstance &spec, const QVector<int> &fids)
{
    const Effect *e = effect(spec.effectId);
    if (!e || fids.isEmpty())
        return false;
    const QList<Feature> features = e->features();
    for (int i = m_progEffects.size() - 1; i >= 0; --i) {
        EffectInstance &other = m_progEffects[i];
        const Effect *oe = effect(other.effectId);
        bool overlaps = other.effectId == spec.effectId;
        if (oe)
            for (Feature f : oe->features())
                overlaps |= features.contains(f);
        if (!overlaps)
            continue;
        for (int fid : fids)
            other.fixtures.removeAll(fid);
        if (other.fixtures.isEmpty())
            m_progEffects.removeAt(i);
    }
    EffectInstance inst = spec;
    inst.fixtures = fids;
    inst.scope = EffectInstance::Universal;
    inst.types.clear();
    inst.grid = selectionGrid(fids);
    if (const Spread *x = liveSpread(Spread::Axis::X); x && !inst.hasLayout) {   // the preset's own spread wins
        inst.hasLayout = true;
        inst.layout = *x;
    }
    if (const Spread *y = liveSpread(Spread::Axis::Y); y && !inst.hasLayoutY) {
        inst.hasLayoutY = true;
        inst.layoutY = *y;
    }
    m_progEffects.append(inst);
    notifyChanged(ProgrammerPart | EffectsPart);
    return true;
}

void Show::setProgrammerEffect(int index, const EffectInstance &inst)
{
    if (index < 0 || index >= m_progEffects.size())
        return;
    m_progEffects[index] = inst;
    notifyChanged(ProgrammerPart | EffectsPart);
}

void Show::removeProgrammerEffect(int index)
{
    if (index < 0 || index >= m_progEffects.size())
        return;
    m_progEffects.removeAt(index);
    notifyChanged(ProgrammerPart | EffectsPart);
}

void Show::removeEffectsFrom(const QVector<int> &fids)
{
    for (int i = m_progEffects.size() - 1; i >= 0; --i) {
        for (int fid : fids)
            m_progEffects[i].fixtures.removeAll(fid);
        if (m_progEffects[i].fixtures.isEmpty())
            m_progEffects.removeAt(i);
    }
    notifyChanged(ProgrammerPart | EffectsPart);
}

void Show::removeEffect(int effectId)
{
    for (int i = m_progEffects.size() - 1; i >= 0; --i)
        if (m_progEffects[i].effectId == effectId)
            m_progEffects.removeAt(i);
    notifyChanged(ProgrammerPart | EffectsPart);
}

QVector<EffectInstance> Show::cueEffects(const Cue &cue) const
{
    QVector<EffectInstance> out = cue.effects;
    for (const BlueprintLine &line : cue.blueprints) {
        QVector<QPoint> lineGrid;
        const QVector<int> fids = blueprintFixtures(line, &lineGrid);
        if (fids.isEmpty())
            continue;
        const Spread *m = spread(line.spreadId);
        auto placeOf = [&](const QVector<int> &these) {
            QVector<QPoint> out;
            for (int fid : these)
                out << lineGrid.value(int(fids.indexOf(fid)));
            return out;
        };
        auto layOut = [&](EffectInstance &inst) {
            inst.grid = placeOf(inst.fixtures);
            if (!m)
                return;
            if (m->onY) {
                inst.hasLayoutY = true;
                inst.layoutY = *m;
            }
            if (m->onX) {
                inst.hasLayout = true;
                inst.layout = *m;
            }
        };
        // Effects stored in the line's presets play on the line's fixtures (as far as each
        // preset's layer reaches), with their own spread unless the line gives one.
        for (const auto &ref : line.presets) {
            const Preset *pr = preset(ref.first, ref.second);
            if (!pr)
                continue;
            for (const EffectInstance &spec : pr->effects) {
                EffectInstance inst = spec;
                inst.fixtures = presetEffectFixtures(spec, fids);
                if (inst.fixtures.isEmpty())
                    continue;
                inst.scope = EffectInstance::Universal;
                inst.types.clear();
                layOut(inst);
                out.append(inst);
            }
        }
        for (int id : line.effects) {
            EffectInstance inst;
            inst.effectId = id;
            inst.fixtures = fids;
            layOut(inst);   // on the group's layout, by the line's spread
            out.append(inst);
        }
    }
    return out;
}

// ===========================================================================
// Executors and playback
// ===========================================================================

void Show::setPage(int page)
{
    m_page = std::max(1, page);
    notifyChanged(ExecutorsPart);
}

QString Show::pageLabel(int page) const
{
    const QString n = m_pageNames.value(page);
    return n.isEmpty() ? tr("Page %1").arg(page) : n;
}

void Show::setPageName(int page, const QString &name)
{
    if (page < 1)
        return;
    if (name.trimmed().isEmpty())
        m_pageNames.remove(page);
    else
        m_pageNames.insert(page, name.trimmed());
    notifyChanged(ExecutorsPart);
}

QList<int> Show::pages() const
{
    QSet<int> set{m_page, 1};
    for (auto it = m_pageNames.begin(); it != m_pageNames.end(); ++it)
        set.insert(it.key());
    for (const Executor &e : m_executors)
        set.insert(e.page);
    QList<int> out = set.values();
    std::sort(out.begin(), out.end());
    return out;
}

Executor *Show::executor(int page, int number)
{
    auto it = m_executors.find(execKey(page, number));
    return it == m_executors.end() ? nullptr : &it.value();
}

Executor &Show::ensureExecutor(int page, int number)
{
    auto it = m_executors.find(execKey(page, number));
    if (it == m_executors.end()) {
        Executor e;
        e.page = page;
        e.number = number;
        if (executorKind(number) == ExecKind::Encoder)
            e.buttons[0] = ButtonFn::Toggle;   // the push: on and off
        // Faders and buttons: one key, Go.
        it = m_executors.insert(execKey(page, number), e);
    }
    return it.value();
}

QList<Executor *> Show::allExecutors()
{
    QList<Executor *> out;
    for (Executor &e : m_executors)
        out << &e;
    return out;
}

bool Show::assignSequence(int sequenceId, int page, int number)
{
    ensureSequence(sequenceId);
    Executor &e = ensureExecutor(page, number);
    if (e.sequenceId != sequenceId)
        e.state = std::make_shared<PlaybackState>();
    e.sequenceId = sequenceId;
    e.rateMaster = 0;
    e.inhibitGroup = 0;
    linkPlaybacks();
    notifyChanged(ExecutorsPart);
    return true;
}

bool Show::assignInhibitGroup(int groupId, int page, int number)
{
    if (!group(groupId) || number < 200)
        return false;
    Executor &e = ensureExecutor(page, number);
    if (e.sequenceId && e.pb().isOn())
        off(e, true);
    e.state = std::make_shared<PlaybackState>();
    e.sequenceId = 0;
    e.rateMaster = 0;
    e.inhibitGroup = groupId;
    e.fader = 1.0;
    if (executorKind(number, &e) == ExecKind::Button)
        e.kind = ExecKind::Fader;   // a 400 set as a button gets its fader back
    linkPlaybacks();
    notifyChanged(ExecutorsPart);
    return true;
}

QHash<int, double> Show::inhibitFactors() const
{
    QHash<int, double> out;
    for (const Executor &e : m_executors) {
        if (!e.inhibitGroup || e.fader >= 1.0)
            continue;
        const Group *g = group(e.inhibitGroup);
        if (!g)
            continue;
        for (int fid : g->fixtures) {
            auto it = out.find(fid);
            if (it == out.end())
                out.insert(fid, e.fader);
            else
                *it *= e.fader;
        }
    }
    return out;
}

// ---- Rate masters -------------------------------------------------------------

const RateMaster *Show::rateMaster(int id) const
{
    return id >= 1 && id <= m_rateMasters.size() ? &m_rateMasters[id - 1] : nullptr;
}

void Show::setRateMaster(const RateMaster &m)
{
    if (m.id < 1 || m.id > m_rateMasters.size())
        return;
    m_rateMasters[m.id - 1] = m;
    for (Executor &e : m_executors)
        if (e.rateMaster == m.id)
            e.fader = m.faderPosition();
    notifyChanged(EffectsPart | ExecutorsPart);
}

bool Show::assignRateMaster(int id, int page, int number)
{
    const RateMaster *m = rateMaster(id);
    if (!m)
        return false;
    Executor &e = ensureExecutor(page, number);
    if (e.sequenceId && e.pb().isOn())
        off(e, true);
    e.state = std::make_shared<PlaybackState>();
    e.sequenceId = 0;
    e.rateMaster = id;
    e.inhibitGroup = 0;
    e.fader = m->faderPosition();
    linkPlaybacks();
    notifyChanged(ExecutorsPart);
    return true;
}

void Show::tapRateMaster(int id)
{
    if (forwarded(QStringLiteral("rateTap"), nullptr, {{"id", id}}))
        return;
    if (id < 1 || id > m_rateMasters.size())
        return;
    RateMaster m = m_rateMasters[id - 1];
    if (m.tap(QDateTime::currentMSecsSinceEpoch()))
        m.frozen = false;
    setRateMaster(m);
}

void Show::resetRateMaster(int id)
{
    if (forwarded(QStringLiteral("rateReset"), nullptr, {{"id", id}}))
        return;
    if (const RateMaster *cur = rateMaster(id)) {
        RateMaster m = *cur;
        m.value = m.defaultValue();
        m.frozen = false;
        setRateMaster(m);
    }
}

void Show::pressRateMasterKey(int id)
{
    if (const RateMaster *m = rateMaster(id)) {
        if (m->keyLearns())
            tapRateMaster(id);
        else
            resetRateMaster(id);
    }
}

void Show::toggleRateMasterFreeze(int id)
{
    if (forwarded(QStringLiteral("rateFreeze"), nullptr, {{"id", id}}))
        return;
    if (const RateMaster *cur = rateMaster(id)) {
        RateMaster m = *cur;
        m.frozen = !m.frozen;
        setRateMaster(m);
    }
}

void Show::linkPlaybacks()
{
    // One playback per sequence: the running one if any, so a second executor joins in.
    QHash<int, std::shared_ptr<PlaybackState>> bySeq;
    for (Executor &e : m_executors)
        if (e.sequenceId && e.pb().isOn() && !bySeq.contains(e.sequenceId))
            bySeq.insert(e.sequenceId, e.state);
    for (Executor &e : m_executors) {
        if (!e.sequenceId)
            continue;
        std::shared_ptr<PlaybackState> &shared = bySeq[e.sequenceId];
        if (!shared)
            shared = e.state;
        e.state = shared;
    }
}

QList<Executor *> Show::executorsOf(int sequenceId)
{
    QList<Executor *> out;
    for (Executor &e : m_executors)
        if (sequenceId && e.sequenceId == sequenceId)
            out << &e;
    return out;
}

bool Show::anySwopHeld() const
{
    for (const Executor &e : m_executors)
        if (e.swopHeld && e.pb().isOn())
            return true;
    return false;
}

bool Show::setExecutorKind(int page, int number, ExecKind kind)
{
    if (!executorKindAssignable(number))
        return false;
    Executor &e = ensureExecutor(page, number);
    if (e.kind == kind)
        return true;
    e.kind = kind;
    if (kind == ExecKind::Fader) {
        e.buttons[0] = ButtonFn::Go;   // a fader's three keys
        e.buttons[1] = ButtonFn::GoBack;
        e.buttons[2] = ButtonFn::Off;
    } else {
        e.buttons[0] = kind == ExecKind::Button ? ButtonFn::Go : ButtonFn::Toggle;
        if (kind == ExecKind::Button) {
            e.fader = 1.0;   // nothing to pull it down with
            e.faderFn = FaderFn::Master;
        }
    }
    notifyChanged(ExecutorsPart);
    return true;
}

void Show::unassign(int page, int number)
{
    if (Executor *e = executor(page, number)) {
        e->sequenceId = 0;
        e->rateMaster = 0;
        e->inhibitGroup = 0;
        e->state = std::make_shared<PlaybackState>();   // the sequence plays on elsewhere
        notifyChanged(ExecutorsPart);
    }
}

bool Show::moveExecutor(int fromPage, int fromNumber, int toPage, int toNumber, bool copy)
{
    const Executor *src = executor(fromPage, fromNumber);
    if (!src || src->isEmpty() || (fromPage == toPage && fromNumber == toNumber))
        return false;
    Executor moved = *src;
    moved.page = toPage;
    moved.number = toNumber;
    moved.flashHeld = moved.tempHeld = moved.swopHeld = false;
    for (bool &d : moved.buttonDown)
        d = false;
    if (!copy) {
        const auto there = m_executors.constFind(execKey(toPage, toNumber));
        if (there != m_executors.constEnd() && !there->isEmpty()) {
            Executor back = *there;   // swap: what was there goes where this came from
            back.page = fromPage;
            back.number = fromNumber;
            m_executors.insert(execKey(fromPage, fromNumber), back);
        } else {
            m_executors.remove(execKey(fromPage, fromNumber));
        }
    }
    m_executors.insert(execKey(toPage, toNumber), moved);
    linkPlaybacks();
    notifyChanged(ExecutorsPart);
    return true;
}

Executor *Show::executorForSequence(int sequenceId)
{
    for (Executor &e : m_executors)
        if (e.page == m_page && e.sequenceId == sequenceId)
            return &e;
    for (Executor &e : m_executors)
        if (e.sequenceId == sequenceId)
            return &e;
    return nullptr;
}

double Show::cueValueLookupFrom(const Executor &e, int fid, const QString &attr) const
{
    auto f = e.pb().current.constFind(fid);
    if (f != e.pb().current.constEnd() && f->contains(attr))
        return f->value(attr);
    if (isIntensity(attr))
        return 0.0;
    auto o = m_lastOutput.constFind(fid);
    if (o != m_lastOutput.constEnd() && o->contains(attr))
        return o->value(attr);
    return defaultValue(fid, attr);
}

void Show::startFade(Executor &e, int targetIndex, double fade, double delay, bool individual)
{
    const Sequence *s = sequence(e.sequenceId);
    if (!s || targetIndex < 0 || targetIndex >= s->cues.size())
        return;
    PlaybackState &pb = e.pb();
    RawTable to = trackedState(*s, targetIndex);
    RawTable from = pb.current;
    for (auto f = to.begin(); f != to.end(); ++f)
        for (auto a = f->begin(); a != f->end(); ++a)
            if (!from.value(f.key()).contains(a.key()))
                from[f.key()][a.key()] = cueValueLookupFrom(e, f.key(), a.key());
    pb.from = from;
    pb.to = to;
    pb.fromCueIndex = pb.cueIndex;
    pb.cueIndex = targetIndex;
    // The cue's macro runs as it starts.
    if (const int m = s->cues[targetIndex].macro; m > 0 && macro(m))
        QMetaObject::invokeMethod(this, [this, m]() { goMacro(m); }, Qt::QueuedConnection);
    pb.fadeTime = std::max(0.0, fade);
    pb.delayTime = std::max(0.0, delay);
    pb.timing = individual ? cueTiming(s->cues[targetIndex]) : TimingTable();
    pb.duration = pb.fadeTime + pb.delayTime;
    for (const auto &f : std::as_const(pb.timing))
        for (const AttrTiming &t : f)
            pb.duration = std::max(pb.duration, (t.delay >= 0 ? t.delay : pb.delayTime) + (t.fade >= 0 ? t.fade : pb.fadeTime));
    pb.elapsed = 0.0;
    pb.fading = true;
    pb.paused = false;
    pb.goingOff = false;
    pb.xfadeTarget = -1;
    pb.sinceGo = 0.0;
    pb.stamp = ++m_stamp;
    // Its note, for the playback notes window: kept until a cue with a note of its own starts.
    if (const Cue &c = s->cues[targetIndex]; !c.notes.trimmed().isEmpty())
        setLastNote({c.notes.trimmed(), s->id, s->name, c.displayNumber(), c.name, ++m_noteStamp});
    notifyChanged(ExecutorsPart);
}

void Show::setLastNote(const CueNote &n)
{
    m_lastNote = n;
    emit noteShown();
}

void Show::go(Executor &e)
{
    if (forwarded(QStringLiteral("go"), &e))
        return;
    const Sequence *s = sequence(e.sequenceId);
    if (!s || s->cues.isEmpty())
        return;
    m_lastGoSequence = s->id;
    if (e.pb().paused && e.pb().fading) {   // Go resumes a paused fade
        e.pb().paused = false;
        notifyChanged(ExecutorsPart);
        return;
    }
    if (const int loaded = e.pb().loadedIndex; loaded >= 0) {
        // Load: this Go fires the loaded cue, in its own fade.
        e.pb().loadedIndex = -1;
        if (loaded < s->cues.size()) {
            startFade(e, loaded, s->cues[loaded].fade, s->cues[loaded].delay);
            return;
        }
    }
    int next = e.pb().cueIndex + 1;
    if (next >= s->cues.size()) {
        if (!s->wrap) {
            // Go on the last cue with the Off line waiting for Go: that Go turns it off.
            if (s->offTrigger == CueTrigger::Go && e.pb().isOn() && !e.pb().goingOff)
                off(e);
            return;
        }
        next = 0;
    }
    startFade(e, next, s->cues[next].fade, s->cues[next].delay);
}

void Show::goBack(Executor &e)
{
    if (forwarded(QStringLiteral("goBack"), &e))
        return;
    const Sequence *s = sequence(e.sequenceId);
    if (!s || e.pb().cueIndex <= 0)
        return;
    int prev = e.pb().cueIndex - 1;
    startFade(e, prev, std::min(s->cues[prev].fade, 2.0), 0.0, false);
}

void Show::gotoCue(Executor &e, int index, bool useFade)
{
    if (forwarded(QStringLiteral("goto"), &e, {{"cue", index}, {"useFade", useFade}}))
        return;
    const Sequence *s = sequence(e.sequenceId);
    if (!s || index < 0 || index >= s->cues.size())
        return;
    startFade(e, index, useFade ? s->cues[index].fade : 0.0, useFade ? s->cues[index].delay : 0.0, useFade);
}

void Show::gotoCue(Executor &e, int index, double fade)
{
    if (forwarded(QStringLiteral("gotoFade"), &e, {{"cue", index}, {"fade", fade}}))
        return;
    const Sequence *s = sequence(e.sequenceId);
    if (!s || index < 0 || index >= s->cues.size())
        return;
    startFade(e, index, std::max(0.0, fade), 0.0, false);
}

void Show::off(Executor &e, bool immediately)
{
    if (forwarded(QStringLiteral("off"), &e, {{"now", immediately}}))
        return;
    // The sequence's Off line: fade out (intensity down, the rest holds) over its time.
    const Sequence *s = sequence(e.sequenceId);
    if (!immediately && s && e.pb().isOn() && !e.pb().goingOff && (s->offFade > 0 || s->offDelay > 0)) {
        PlaybackState &pb = e.pb();
        pb.from = pb.current;
        pb.to.clear();
        pb.fromCueIndex = pb.cueIndex;
        pb.fadeTime = s->offFade;
        pb.delayTime = s->offDelay;
        pb.timing.clear();
        pb.duration = s->offFade + s->offDelay;
        pb.elapsed = 0.0;
        pb.fading = true;
        pb.paused = false;
        pb.xfadeTarget = -1;
        pb.goingOff = true;
        notifyChanged(ExecutorsPart);
        return;
    }
    quint64 stamp = e.pb().stamp;
    const int loaded = e.pb().loadedIndex;   // a loaded cue waits for the next Go
    e.pb() = PlaybackState();
    e.pb().stamp = stamp;
    e.pb().loadedIndex = loaded;
    e.flashStartedPlayback = false;
    notifyChanged(ExecutorsPart);
}

void Show::loadCue(Executor &e, int cueIndex)
{
    if (forwarded(QStringLiteral("load"), &e, {{"cue", cueIndex}}))
        return;
    const Sequence *s = sequence(e.sequenceId);
    e.pb().loadedIndex = s && cueIndex >= 0 && cueIndex < s->cues.size() ? cueIndex : -1;
    notifyChanged(ExecutorsPart);
}

void Show::togglePause(Executor &e)
{
    if (forwarded(QStringLiteral("pause"), &e))
        return;
    if (!e.pb().fading)
        return;
    e.pb().paused = !e.pb().paused;
    notifyChanged(ExecutorsPart);
}

void Show::releaseFlash(Executor &e, bool useOffTime)
{
    // Flash and Swop let go at once; Temp goes out with the sequence's Off line times.
    if (e.flashStartedPlayback && !e.flashHeld && !e.tempHeld && !e.swopHeld)
        off(e, !useOffTime);
}

void Show::pressButton(Executor &e, int button, bool down)
{
    if (button >= 0 && button <= 2 && forwarded(QStringLiteral("button"), &e, {{"button", button}, {"down", down}})) {
        e.buttonDown[button] = down;   // lit here at once; the primary's playback follows
        return;
    }
    if (button < 0 || button > 2)
        return;
    e.buttonDown[button] = down;
    if (e.inhibitGroup) {   // an inhibit master's keys do nothing (its fader is the point)
        notifyChanged(ExecutorsPart);
        return;
    }
    if (e.rateMaster) {
        // A rate master's keys: Learn (tap tempo), Reset or Freeze, as set on the executor.
        if (down) {
            switch (e.rateKeys[button]) {
            case RateKey::Learn: tapRateMaster(e.rateMaster); break;
            case RateKey::Reset: resetRateMaster(e.rateMaster); break;
            case RateKey::Freeze: toggleRateMasterFreeze(e.rateMaster); break;
            case RateKey::None: break;
            }
        }
        notifyChanged(ExecutorsPart);
        return;
    }
    const ButtonFn fn = e.buttons[button];
    auto startForHold = [&]() {
        if (!e.pb().isOn()) {
            gotoCue(e, 0, false);
            e.flashStartedPlayback = true;
        }
    };
    switch (fn) {
    case ButtonFn::Go:
        if (down) go(e);
        break;
    case ButtonFn::GoBack:
        if (down) goBack(e);
        break;
    case ButtonFn::Pause:
        if (down) togglePause(e);
        break;
    case ButtonFn::Flash:
        e.flashHeld = down;
        if (down) startForHold(); else releaseFlash(e);
        break;
    case ButtonFn::Temp: {
        // Like Flash, but in and out with the times: the first cue's fade, then the Off line's.
        // With a Temp fader on the sequence, the key takes it all the way while held; letting
        // go turns it off and the Temp fader back to 0, until the fader is moved or the key
        // pressed again.
        e.tempHeld = down;
        QList<Executor *> tempFaders;
        for (Executor *x : executorsOf(e.sequenceId))
            if (x->faderFn == FaderFn::Temp && executorKind(x->number, x) == ExecKind::Fader)
                tempFaders << x;
        if (down) {
            if (!e.pb().isOn() || e.pb().goingOff) {
                // With a Temp fader the takeover itself fades (in the cue's time), so the cue's
                // values are there at once; where it showed, partway out, it carries on from.
                const double shown = e.pb().goingOff ? e.pb().tempShown : -1.0;
                gotoCue(e, 0, tempFaders.isEmpty());
                if (!tempFaders.isEmpty())
                    e.pb().tempShown = shown;
                e.flashStartedPlayback = true;
            } else if (!tempFaders.isEmpty()) {
                e.flashStartedPlayback = true;   // up on the fader: the key's release still ends it
            }
        } else if (!tempFaders.isEmpty()) {
            // Let go: out in the Off line's times, whatever the fader said; the fader is back at 0
            // until it's moved (or the key pressed) again.
            for (Executor *x : tempFaders)
                x->fader = 0.0;
            if (e.flashStartedPlayback && !e.flashHeld && !e.swopHeld)
                off(e, false);
        } else {
            releaseFlash(e, true);
        }
        break;
    }
    case ButtonFn::Swop:
        e.swopHeld = down;
        if (down) startForHold(); else releaseFlash(e);
        break;
    case ButtonFn::Toggle:
        if (down) {
            if (e.pb().isOn()) off(e); else go(e);
        }
        break;
    case ButtonFn::On:
        if (down && !e.pb().isOn()) go(e);
        break;
    case ButtonFn::Off:
        if (down) off(e);
        break;
    case ButtonFn::Top:   // back to the first cue, in its fade
        if (down) gotoCue(e, 0, true);
        break;
    case ButtonFn::Load:   // the same list: the picked cue waits for the next Go
        if (down && sequence(e.sequenceId))
            emit loadRequested(e.page, e.number);
        break;
    case ButtonFn::Goto:   // the screens show the cue list to pick from
        if (down && sequence(e.sequenceId))
            emit gotoRequested(e.page, e.number);
        break;
    case ButtonFn::Select:
        if (down) {
            QVector<int> fids;
            const Sequence *s = sequence(e.sequenceId);
            if (s) {
                RawTable st = trackedState(*s, std::max(0, e.pb().cueIndex));
                fids = st.keys().toVector();
            }
            select(fids);
        }
        break;
    case ButtonFn::None:
        break;
    }
    notifyChanged(ExecutorsPart);
}

void Show::setFader(Executor &e, double v)
{
    if (forwarded(QStringLiteral("fader"), &e, {{"value", v}})) {
        e.fader = std::clamp(v, 0.0, 1.0);   // the fader stays where it's pushed while the primary follows
        notifyChanged(ExecutorsPart);
        return;
    }
    v = std::clamp(v, 0.0, 1.0);
    if (e.inhibitGroup) {   // an inhibit master: the level is all there is
        e.fader = v;
        notifyChanged(ExecutorsPart);
        return;
    }
    if (e.rateMaster) {
        if (const RateMaster *cur = rateMaster(e.rateMaster)) {
            RateMaster m = *cur;
            m.setFromFader(v);
            m_rateMasters[m.id - 1] = m;
            for (Executor &x : m_executors)
                if (x.rateMaster == m.id)
                    x.fader = v;
            notifyChanged(EffectsPart | ExecutorsPart);
        }
        return;
    }
    const double old = e.fader;
    e.fader = v;
    const Sequence *s = sequence(e.sequenceId);

    if (e.faderFn == FaderFn::XFade) {
        if (!s || s->cues.isEmpty())
            return;
        if (!e.pb().isOn()) {
            gotoCue(e, 0, false);
            e.pb().xfadeStart = old;
        }
        double prog = std::fabs(v - e.pb().xfadeStart);
        if (e.pb().xfadeTarget < 0 && prog > kEps) {
            int next = e.pb().cueIndex + 1;
            if (next >= s->cues.size())
                next = s->wrap ? 0 : -1;
            if (next < 0)
                return;
            double start = e.pb().xfadeStart;
            // The fader runs the whole fade: individual times keep their proportions.
            if (cueTiming(s->cues[next]).isEmpty())
                startFade(e, next, 1.0, 0.0, false);
            else
                startFade(e, next, s->cues[next].fade, s->cues[next].delay);
            e.pb().xfadeTarget = next;
            e.pb().xfadeStart = start;
        }
        if (e.pb().xfadeTarget >= 0) {
            e.pb().elapsed = prog;
            if (prog >= 1.0 - kEps) {
                e.pb().elapsed = 1.0;
                e.pb().xfadeTarget = -1;
                e.pb().xfadeStart = v > 0.5 ? 1.0 : 0.0;
            }
        }
        notifyChanged(ExecutorsPart);
        return;
    }

    // Master faders of one sequence move together (it's one playback).
    if (e.faderFn == FaderFn::Master && e.sequenceId)
        for (Executor *o : executorsOf(e.sequenceId))
            if (o != &e && o->faderFn == FaderFn::Master && executorKind(o->number, o) == ExecKind::Fader)
                o->fader = v;

    // Master / Temp: optional auto start and stop
    const bool temp = e.faderFn == FaderFn::Temp;
    bool keyHeld = false;   // a Flash, Temp or Swop key on the sequence keeps it on
    for (const Executor *x : executorsOf(e.sequenceId))
        keyHeld |= x->flashHeld || x->tempHeld || x->swopHeld;
    if (temp && v > kEps && e.pb().goingOff && s && !s->cues.isEmpty()) {
        // Moved by hand while a Temp key's Off fade runs: the fader takes over from there.
        gotoCue(e, std::clamp(e.pb().cueIndex, 0, int(s->cues.size()) - 1), false);
    } else if ((e.autoStart || temp) && old <= kEps && v > kEps && !e.pb().isOn() && s && !s->cues.isEmpty()) {
        gotoCue(e, 0, false);
    } else if ((e.autoStop || temp) && v <= kEps && e.pb().isOn() && !keyHeld) {
        off(e, true);
    }
    notifyChanged(ExecutorsPart);
}

// ===========================================================================
// Masters
// ===========================================================================

void Show::setGrandMaster(double v)
{
    if (forwarded(QStringLiteral("grandMaster"), nullptr, {{"value", v}})) {
        m_grandMaster = std::clamp(v, 0.0, 1.0);
        notifyChanged(SettingsPart);
        return;
    }
    m_grandMaster = std::clamp(v, 0.0, 1.0);
    notifyChanged(SettingsPart);
}

void Show::setBlackout(bool on)
{
    if (forwarded(QStringLiteral("blackout"), nullptr, {{"on", on}}))
        return;
    m_blackout = on;
    notifyChanged(SettingsPart);
}

void Show::setHighlight(bool on)
{
    m_highlight = on;
    notifyChanged(SettingsPart);
}

void Show::setLowlightOn(bool on)
{
    m_lowlightOn = on;
    notifyChanged(SettingsPart);
}

void Show::setLowlightPreset(PresetRef ref)
{
    m_lowlightPreset = ref;
    notifyChanged(SettingsPart | PresetsPart);
}

QVector<int> Show::lowlit() const
{
    QVector<int> out;
    if (!m_highlight || !m_lowlightOn || m_stepList.isEmpty() || m_stepIndex < 0)
        return out;
    for (int fid : m_stepList)
        if (!m_selection.contains(fid))
            out << fid;
    return out;
}

void Show::setDefaultCueTimes(double fade, double delay)
{
    m_defaultCueFade = std::clamp(fade, 0.0, 3600.0);
    m_defaultCueDelay = std::clamp(delay, 0.0, 3600.0);
    notifyChanged(SettingsPart);
}

void Show::setProgFade(bool on, double seconds)
{
    m_progFadeOn = on;
    if (seconds >= 0)
        m_progFadeTime = std::min(seconds, 600.0);
    notifyChanged(SettingsPart);
}

// ===========================================================================
// Persistence
// ===========================================================================

QJsonValue Show::sectionValue(const QString &k) const
{
    auto array = [](const auto &pool) {
        QJsonArray a;
        for (const auto &item : pool)
            a.append(item.toJson());
        return a;
    };
    if (k == QLatin1String("fixtureTypes")) {
        // Every fixture type the show uses or brought in, so the file opens anywhere.
        QSet<QString> typeIds;
        for (const Fixture &f : m_fixtures)
            typeIds.insert(f.typeId);
        for (const FixtureType &t : m_library.showTypes())
            typeIds.insert(t.id);
        QStringList sorted(typeIds.begin(), typeIds.end());
        sorted.sort();
        QJsonArray types;
        for (const QString &id : sorted)
            if (const FixtureType *t = m_library.find(id))
                types.append(t->toJson());
        return types;
    }
    if (k == QLatin1String("patch")) return array(m_fixtures);
    if (k == QLatin1String("groups")) return array(m_groups);
    if (k == QLatin1String("presets")) {
        QJsonArray presets;
        for (const auto &pool : m_presets)
            for (const Preset &p : pool)
                presets.append(p.toJson());
        return presets;
    }
    if (k == QLatin1String("sequences")) return array(m_sequences);
    if (k == QLatin1String("executors")) {
        QJsonArray executors;
        for (const Executor &e : m_executors)
            if (!e.isEmpty() || e.kind != ExecKind::Fader)
                executors.append(e.toJson());
        return executors;
    }
    if (k == QLatin1String("defaults")) return valueTableToJson(m_defaults);
    if (k == QLatin1String("effects")) return array(m_effects);
    if (k == QLatin1String("shapes")) return array(m_shapes);
    if (k == QLatin1String("pages")) {
        QJsonArray pages;
        for (auto it = m_pageNames.begin(); it != m_pageNames.end(); ++it)
            pages.append(QJsonObject{{"page", it.key()}, {"name", it.value()}});
        return pages;
    }
    if (k == QLatin1String("views")) return array(m_views);
    if (k == QLatin1String("spreads")) return array(m_spreads);
    if (k == QLatin1String("rateMasters")) {
        QJsonArray rateMasters;
        for (const RateMaster &m : m_rateMasters)
            if (m.toJson() != RateMaster::defaultFor(m.id).toJson())   // only what differs from a new show
                rateMasters.append(m.toJson());
        return rateMasters;
    }
    if (k == QLatin1String("macros")) return array(m_macros);
    if (k == QLatin1String("plots")) return array(m_plots);
    if (k == QLatin1String("images")) return array(m_images);
    if (k == QLatin1String("curves")) return array(m_curves);
    if (k == QLatin1String("parked")) {
        QJsonArray parked;
        for (auto f = m_parked.begin(); f != m_parked.end(); ++f)
            for (auto a = f->begin(); a != f->end(); ++a)
                parked.append(QJsonObject{{"fixture", f.key()}, {"attribute", a.key()}, {"value", a.value()}});
        return parked;
    }
    if (k == QLatin1String("name")) return m_name;
    if (k == QLatin1String("settings"))
        return QJsonObject{{"page", m_page}, {"grandMaster", m_grandMaster},
                           {"selectedSequence", m_selectedSequence},
                           {"progFade", m_progFadeOn}, {"progFadeTime", m_progFadeTime},
                           {"cueFade", m_defaultCueFade}, {"cueDelay", m_defaultCueDelay},
                           {"lowlight", m_lowlightOn},
                           {"lowlightPreset", QJsonArray{m_lowlightPreset.first, m_lowlightPreset.second}}};
    if (m_extra.contains(k))
        return m_extra[k];
    return QJsonValue::Undefined;
}

QJsonObject Show::toJson() const
{
    static const QStringList keys = {"name", "fixtureTypes", "patch", "groups", "presets", "sequences", "executors", "defaults",
                                     "effects", "shapes", "pages", "views", "spreads", "parked", "rateMasters", "macros",
                                     "plots", "images", "curves", "settings"};
    QJsonObject o{{"format", "lumora-show"}, {"version", 2}};
    for (const QString &k : keys)
        o[k] = sectionValue(k);
    for (auto it = m_extra.begin(); it != m_extra.end(); ++it)
        o[it.key()] = it.value();
    return o;
}

bool Show::fromJson(const QJsonObject &o, QString *error)
{
    if (o["format"].toString() != QLatin1String("lumora-show")) {
        if (error)
            *error = tr("Not a Lumora show file");
        return false;
    }
    clearShow();
    m_name = o["name"].toString(m_name);
    for (const QJsonValue &v : o["fixtureTypes"].toArray()) {
        FixtureType t = FixtureType::fromJson(v.toObject());
        if (!t.id.isEmpty())
            m_library.addToShow(t);   // the show's own copy wins over the shipped library
    }
    for (const QJsonValue &v : o["patch"].toArray()) {
        Fixture f = Fixture::fromJson(v.toObject());
        if (m_library.find(f.typeId) && f.fid > 0 && f.fid <= kMaxFixtureId)
            m_fixtures.insert(f.fid, f);
    }
    rebuildCells();
    QHash<int, QPair<QVector<double>, QVector<double>>> spreadTimes;   // a.7.1.10 kept times in spreads
    for (const QJsonValue &v : o["spreads"].toArray()) {
        const QJsonObject so = v.toObject();
        const Spread m = Spread::fromJson(so);
        if (m.id > 0)
            m_spreads.insert(m.id, m);
        QVector<double> f, d;
        if (so.contains("fadeFrom"))
            f = {so["fadeFrom"].toDouble(), so["fadeTo"].toDouble()};
        if (so.contains("delayFrom"))
            d = {so["delayFrom"].toDouble(), so["delayTo"].toDouble()};
        if (!f.isEmpty() || !d.isEmpty())
            spreadTimes.insert(m.id, {f, d});
    }
    for (const QJsonValue &v : o["parked"].toArray()) {
        const QJsonObject po = v.toObject();
        const int fid = po["fixture"].toInt();
        if (hasFixture(fid))
            m_parked[fid][po["attribute"].toString()] = po["value"].toDouble();
    }
    for (const QJsonValue &v : o["groups"].toArray()) {
        Group g = Group::fromJson(v.toObject());
        m_groups.insert(g.id, g);
    }
    for (const QJsonValue &v : o["presets"].toArray()) {
        Preset p = Preset::fromJson(v.toObject());
        m_presets[p.type].insert(p.id, p);
    }
    for (const QJsonValue &v : o["sequences"].toArray()) {
        Sequence s = Sequence::fromJson(v.toObject());
        m_sequences.insert(s.id, s);
    }
    for (const QJsonValue &v : o["effects"].toArray()) {
        Effect e = Effect::fromJson(v.toObject());
        if (e.spreadId < 0) {   // older shows: each effect references the pool spread for its layout
            const QSignalBlocker quiet(this);
            e.spreadId = spreadForLayout(e.ownLayout(), QString());
        }
        m_effects.insert(e.id, e);
    }
    for (const QJsonValue &v : o["shapes"].toArray()) {
        Shape sh = Shape::fromJson(v.toObject());
        m_shapes.insert(sh.id, sh);
    }
    for (const QJsonValue &v : o["executors"].toArray()) {
        Executor e = Executor::fromJson(v.toObject());
        m_executors.insert(execKey(e.page, e.number), e);
    }
    for (const QJsonValue &v : o["rateMasters"].toArray()) {
        const RateMaster m = RateMaster::fromJson(v.toObject());
        m_rateMasters[m.id - 1] = m;
    }
    for (const QJsonValue &v : o["plots"].toArray()) {
        const Plot p = Plot::fromJson(v.toObject());
        if (p.id > 0)
            m_plots.insert(p.id, p);
    }
    // The image pool. Shows from before it start with the built-in symbols, and the pictures
    // their plots kept go into the pool.
    if (o.contains("images")) {
        m_images.clear();
        for (const QJsonValue &v : o["images"].toArray()) {
            const PoolImage img = PoolImage::fromJson(v.toObject());
            if (img.id > 0 && !img.data.isEmpty())
                m_images.insert(img.id, img);
        }
    }
    imagesIntoPool();
    // Curves (shows from before them have the built-in ones).
    if (o.contains("curves")) {
        m_curves.clear();
        for (const QJsonValue &v : o["curves"].toArray()) {
            const Curve c = Curve::fromJson(v.toObject());
            if (c.id > 0)
                m_curves.insert(c.id, c);
        }
    }
    for (const QJsonValue &v : o["macros"].toArray()) {
        const Macro m = Macro::fromJson(v.toObject());
        if (m.id > 0)
            m_macros.insert(m.id, m);
    }
    m_defaults = valueTableFromJson(o["defaults"].toObject());
    for (const QJsonValue &v : o["pages"].toArray())
        m_pageNames.insert(v["page"].toInt(), v["name"].toString());
    for (const QJsonValue &v : o["views"].toArray()) {
        StoredView sv = StoredView::fromJson(v.toObject());
        if (sv.id > 0)
            m_views.insert(sv.id, sv);
    }
    // Spreads used to carry fade and delay ranges: those are the lines' own times now.
    if (!spreadTimes.isEmpty())
        for (Sequence &seq : m_sequences)
            for (Cue &c : seq.cues)
                for (BlueprintLine &l : c.blueprints)
                    if (spreadTimes.contains(l.spreadId)) {
                        if (l.fadeTimes.isEmpty())
                            l.fadeTimes = spreadTimes[l.spreadId].first;
                        if (l.delayTimes.isEmpty())
                            l.delayTimes = spreadTimes[l.spreadId].second;
                    }
    // Blueprint lines used to carry their own dimmer level; that's a universal Dimmer preset now.
    // Added last, so it still wins over the line's other presets.
    {
        const QSignalBlocker quiet(this);
        for (Sequence &seq : m_sequences)
            for (Cue &c : seq.cues)
                for (BlueprintLine &l : c.blueprints)
                    if (l.dimmer >= 0) {
                        l.presets.append({int(Feature::Dimmer), dimmerPresetFor(l.dimmer, true)});
                        l.dimmer = -1.0;
                    }
    }
    // Shows from before version 2 kept pan and tilt as 0..1 of the DMX range: degrees now.
    if (o["version"].toInt(1) < 2)
        anglesToDegrees();
    QJsonObject settings = o["settings"].toObject();
    m_page = settings["page"].toInt(1);
    m_grandMaster = settings["grandMaster"].toDouble(1.0);
    m_selectedSequence = settings["selectedSequence"].toInt(1);
    m_progFadeOn = settings["progFade"].toBool(false);
    m_progFadeTime = settings["progFadeTime"].toDouble(2.0);
    m_defaultCueFade = settings["cueFade"].toDouble(2.0);
    m_defaultCueDelay = settings["cueDelay"].toDouble(0.0);
    m_lowlightOn = settings["lowlight"].toBool(true);
    {
        const QJsonArray ll = settings["lowlightPreset"].toArray();
        m_lowlightPreset = {ll.at(0).toInt(0), ll.at(1).toInt(0)};
    }
    static const QStringList known = {"format", "version", "name", "fixtureTypes", "patch", "groups",
                                      "presets", "sequences", "executors", "settings", "effects", "shapes", "macros", "plots", "images",
                                      "pages", "defaults", "views", "spreads", "parked", "rateMasters", "curves"};
    for (auto it = o.begin(); it != o.end(); ++it)
        if (!known.contains(it.key()))
            m_extra[it.key()] = it.value();
    m_grid.clear();
    m_gridTiming = GridTiming::fromJson(m_extra.value(QStringLiteral("playbackGrid")).toObject());
    linkPlaybacks();
    // Playbacks saved running carry on: newer ones keep winning, fades keep their own times.
    for (Executor &e : m_executors) {
        PlaybackState &pb = e.pb();
        if (!pb.isOn())
            continue;
        const Sequence *sq = sequence(e.sequenceId);
        if (!sq || pb.cueIndex >= sq->cues.size()) {
            pb = PlaybackState();
            continue;
        }
        m_stamp = std::max(m_stamp, pb.stamp);
        if (pb.fading && !pb.goingOff && pb.timing.isEmpty())
            pb.timing = cueTiming(sq->cues[pb.cueIndex]);
    }
    notifyChanged(AllParts);
    return true;
}

// ===========================================================================
// Playback grid
// ===========================================================================

QJsonObject Show::GridTiming::toJson() const
{
    return {{"fadeFrom", fadeFrom}, {"fadeTo", fadeTo}, {"delayFrom", delayFrom}, {"delayTo", delayTo}, {"spread", spreadId}};
}

Show::GridTiming Show::GridTiming::fromJson(const QJsonObject &o)
{
    GridTiming t;
    t.fadeFrom = std::max(0.0, o["fadeFrom"].toDouble());
    t.fadeTo = std::max(0.0, o["fadeTo"].toDouble());
    t.delayFrom = std::max(0.0, o["delayFrom"].toDouble());
    t.delayTo = std::max(0.0, o["delayTo"].toDouble());
    t.spreadId = o["spread"].toInt();
    return t;
}

void Show::setGridTiming(const GridTiming &t)
{
    m_gridTiming = t;
    m_extra[QStringLiteral("playbackGrid")] = t.toJson();
    notifyChanged(SettingsPart);
}

int Show::gridActive(int groupId, int presetType) const
{
    const auto it = m_grid.constFind({groupId, presetType});
    if (it == m_grid.constEnd() || !it->exec.pb().isOn() || it->exec.pb().goingOff)
        return 0;
    return it->presetId;
}

QList<Executor *> Show::gridExecutors()
{
    QList<Executor *> out;
    for (auto it = m_grid.begin(); it != m_grid.end();) {
        if (!it->exec.pb().isOn()) {   // gone: its release finished
            it = m_grid.erase(it);
            continue;
        }
        out << &it->exec;
        ++it;
    }
    return out;
}

void Show::setGridLoading(bool on)
{
    m_gridLoading = on;
    m_gridPending.clear();
    notifyChanged(ExecutorsPart);
}

void Show::gridTake()
{
    const QMap<QPair<int, int>, int> pending = m_gridPending;
    m_gridLoading = false;
    m_gridPending.clear();
    const Batch batch(this);
    for (auto it = pending.begin(); it != pending.end(); ++it) {
        if (it.value() < 0)
            gridRelease(it.key().first, it.key().second);
        else if (gridActive(it.key().first, it.key().second) != it.value())
            gridPress(it.key().first, it.key().second, it.value());
    }
    notifyChanged(ExecutorsPart);
}

bool Show::gridPress(int groupId, int presetType, int presetId)
{
    if (m_gridLoading) {
        // Loading: mark it. Tapped again, unmarked; a cell that's playing, marked to let go.
        const QPair<int, int> key{groupId, presetType};
        const int now = m_gridPending.value(key);
        if (now == presetId || (now < 0 && gridActive(groupId, presetType) == presetId))
            m_gridPending.remove(key);
        else
            m_gridPending.insert(key, gridActive(groupId, presetType) == presetId ? -1 : presetId);
        notifyChanged(ExecutorsPart);
        return false;
    }
    if (forwarded(QStringLiteral("grid"), nullptr, {{"group", groupId}, {"type", presetType}, {"preset", presetId}}))
        return gridActive(groupId, presetType) != presetId;
    if (!group(groupId) || !preset(presetType, presetId))
        return false;
    if (gridActive(groupId, presetType) == presetId) {
        gridRelease(groupId, presetType);
        return false;
    }
    GridPlayback &g = m_grid[{groupId, presetType}];
    g.group = groupId;
    g.presetType = presetType;
    startGrid(g, presetId);
    notifyChanged(ExecutorsPart);
    return true;
}

void Show::startGrid(GridPlayback &g, int presetId)
{
    const Group *grp = group(g.group);
    const Preset *pr = preset(g.presetType, presetId);
    if (!grp || !pr)
        return;
    // Taking over in its row: what played there crosses into this (its effects fade out as
    // the new ones fade in, instead of stopping at once).
    if (g.exec.pb().isOn() && g.presetId > 0) {
        g.prevPresetId = g.presetId;
        g.prevFids = g.fids;
        g.prevGrid = g.grid;
        g.prevSpreadId = g.spreadId;
    } else {
        g.prevPresetId = 0;
    }
    g.presetId = presetId;
    g.exec.number = -1;   // on no page
    g.exec.sequenceId = 0;
    g.exec.fader = 1.0;
    // The group, thinned and laid out by the chosen spread, as a blueprint line would.
    QVector<int> fids = grp->fixtures;
    QVector<QPoint> grid = grp->grid.size() == fids.size() ? grp->grid : QVector<QPoint>();
    if (grid.isEmpty())
        for (int i = 0; i < fids.size(); ++i)
            grid << QPoint(i, 0);
    const Spread *sp = m_gridTiming.spreadId ? spread(m_gridTiming.spreadId) : nullptr;
    const Spread *sx = sp && (sp->onX || !sp->onY) ? sp : nullptr;
    const Spread *sy = sp && sp->onY ? sp : nullptr;
    fids = applySpreads(sx, sy, fids, &grid);
    g.fids = fids;
    g.grid = grid;
    g.spreadId = sp ? sp->id : 0;
    const QVector<double> frac = gridTimeFractions(sx, sy, fids, grid);
    const GridTiming &t = m_gridTiming;
    RawTable to, from;
    TimingTable timing;
    double duration = 0.0;
    for (int i = 0; i < fids.size(); ++i) {
        const double fade = t.fadeFrom + (t.fadeTo - t.fadeFrom) * frac.value(i);
        const double delay = t.delayFrom + (t.delayTo - t.delayFrom) * frac.value(i);
        duration = std::max(duration, fade + delay);
        // The fixture and its subfixtures: whatever the preset has for each.
        for (int fid : QVector<int>{fids[i]} + cellsOf(fids[i])) {
            const FixtureMode *m = fixtureMode(fid);
            if (!m)
                continue;
            for (const ChannelDef &c : m->channels) {
                double v = 0.0;
                if (!presetValue(*pr, fid, c.attribute, &v))
                    continue;
                to[fid][c.attribute] = v;
                const auto out = m_lastOutput.constFind(fid);
                from[fid][c.attribute] = out != m_lastOutput.constEnd() && out->contains(c.attribute) ? out->value(c.attribute)
                                         : isIntensity(c.attribute) ? 0.0 : defaultValue(fid, c.attribute);
                timing[fid][QStringLiteral("*")] = AttrTiming{fade, delay};
            }
        }
    }
    // Taking over in its row, as the next cue in a cue list would: what the row played that the
    // new preset doesn't have tracks on (a dimmer level under a dimmer effect, a color under a
    // color effect), so the new preset's effects cross from it instead of from what's underneath.
    if (g.exec.pb().isOn() && !g.exec.pb().goingOff) {
        const RawTable &was = g.exec.pb().to;
        for (auto f = was.begin(); f != was.end(); ++f)
            for (auto a = f->begin(); a != f->end(); ++a)
                if (!to.value(f.key()).contains(a.key())) {
                    to[f.key()][a.key()] = a.value();
                    const auto out = m_lastOutput.constFind(f.key());
                    from[f.key()][a.key()] = out != m_lastOutput.constEnd() && out->contains(a.key()) ? out->value(a.key()) : a.value();
                    if (!timing.contains(f.key()))
                        timing[f.key()][QStringLiteral("*")] = AttrTiming{std::max(t.fadeFrom, t.fadeTo), std::min(t.delayFrom, t.delayTo)};
                }
    }
    PlaybackState pb;
    pb.cueIndex = 0;
    pb.from = from;
    pb.to = to;
    pb.current = from;
    pb.timing = timing;
    pb.fadeTime = std::max(t.fadeFrom, t.fadeTo);
    pb.delayTime = std::min(t.delayFrom, t.delayTo);
    pb.duration = duration;
    pb.fading = duration > 1e-9;
    if (!pb.fading)
        pb.current = to;
    pb.stamp = ++m_stamp;
    *g.exec.state = pb;
}

void Show::gridDrop(const Executor *e)
{
    for (auto it = m_grid.begin(); it != m_grid.end(); ++it)
        if (&it->exec == e) {
            m_grid.erase(it);
            notifyChanged(ExecutorsPart);
            return;
        }
}

QVector<EffectInstance> Show::gridEffects(const Executor *e, bool previous) const
{
    QVector<EffectInstance> out;
    for (const GridPlayback &g : m_grid) {
        if (&g.exec != e)
            continue;
        const Preset *pr = preset(g.presetType, previous ? g.prevPresetId : g.presetId);
        if (!pr)
            break;
        const QVector<int> &fids = previous ? g.prevFids : g.fids;
        const QVector<QPoint> &grid = previous ? g.prevGrid : g.grid;
        const Spread *m = spread(previous ? g.prevSpreadId : g.spreadId);
        for (const EffectInstance &spec : pr->effects) {
            EffectInstance inst = spec;
            inst.fixtures = presetEffectFixtures(spec, fids);
            if (inst.fixtures.isEmpty())
                continue;
            inst.scope = EffectInstance::Universal;
            inst.types.clear();
            for (int fid : inst.fixtures)
                inst.grid << grid.value(int(fids.indexOf(fid)));
            if (m && m->onY) {
                inst.hasLayoutY = true;
                inst.layoutY = *m;
            }
            if (m && (m->onX || !m->onY)) {
                inst.hasLayout = true;
                inst.layout = *m;
            }
            out << inst;
        }
        break;
    }
    return out;
}

void Show::gridRelease(int groupId, int presetType)
{
    if (m_gridLoading) {   // a row to let go, on Take
        if (gridActive(groupId, presetType))
            m_gridPending.insert({groupId, presetType}, -1);
        else
            m_gridPending.remove({groupId, presetType});
        notifyChanged(ExecutorsPart);
        return;
    }
    if (forwarded(QStringLiteral("gridRelease"), nullptr, {{"group", groupId}, {"type", presetType}}))
        return;
    auto it = m_grid.find({groupId, presetType});
    if (it == m_grid.end())
        return;
    PlaybackState &pb = it->exec.pb();
    if (!pb.isOn() || pb.goingOff)
        return;
    // Back to what's underneath, with the fades and delays laid out across the group by the
    // spread, as it came in (the engine blends each fixture out in its own time).
    const GridTiming &t = m_gridTiming;
    const Spread *sp = t.spreadId ? spread(t.spreadId) : nullptr;
    const Spread *sx = sp && (sp->onX || !sp->onY) ? sp : nullptr;
    const Spread *sy = sp && sp->onY ? sp : nullptr;
    const QVector<double> frac = gridTimeFractions(sx, sy, it->fids, it->grid);
    TimingTable timing;
    double duration = 0.0;
    for (int i = 0; i < it->fids.size(); ++i) {
        const double fade = t.fadeFrom + (t.fadeTo - t.fadeFrom) * frac.value(i);
        const double delay = t.delayFrom + (t.delayTo - t.delayFrom) * frac.value(i);
        duration = std::max(duration, fade + delay);
        for (int fid : QVector<int>{it->fids[i]} + cellsOf(it->fids[i]))
            timing[fid][QStringLiteral("*")] = AttrTiming{fade, delay};
    }
    pb.from = pb.current;
    pb.to.clear();
    pb.timing = timing;
    pb.fadeTime = std::max(t.fadeFrom, t.fadeTo);
    pb.delayTime = std::min(t.delayFrom, t.delayTo);
    pb.duration = duration;
    pb.elapsed = 0.0;
    pb.fading = true;
    pb.goingOff = true;
    if (duration <= 1e-9)
        m_grid.erase(it);
    notifyChanged(ExecutorsPart);
}

void Show::gridReleaseAll()
{
    if (forwarded(QStringLiteral("gridReleaseAll"), nullptr))
        return;
    const bool loading = m_gridLoading;   // Release all is at once, loading or not
    m_gridLoading = false;
    const auto keys = m_grid.keys();
    for (const auto &k : keys)
        gridRelease(k.first, k.second);
    m_gridLoading = loading;
}

// ===========================================================================
// Curves
// ===========================================================================

const Curve *Show::curve(int id) const
{
    auto it = m_curves.constFind(id);
    return it == m_curves.constEnd() ? nullptr : &it.value();
}

void Show::setCurve(const Curve &c)
{
    if (c.id <= 0)
        return;
    m_curves.insert(c.id, c);
    notifyChanged(PatchPart);
}

void Show::deleteCurve(int id)
{
    if (!m_curves.remove(id))
        return;
    for (Fixture &f : m_fixtures)
        for (auto it = f.curves.begin(); it != f.curves.end();)
            it = it.value() == id ? f.curves.erase(it) : std::next(it);
    rebuildCells();
    notifyChanged(PatchPart);
}

int Show::nextFreeCurve() const
{
    int id = 1;
    while (m_curves.contains(id))
        ++id;
    return id;
}

const Curve *Show::curveFor(int fid, const QString &attribute) const
{
    auto f = m_fixtures.constFind(fid);
    if (f == m_fixtures.constEnd()) {
        const Fixture *cell = fixture(fid);
        if (!cell || !cell->master)
            return nullptr;
        f = m_fixtures.constFind(cell->master);
        if (f == m_fixtures.constEnd())
            return nullptr;
    }
    const auto c = f->curves.constFind(attribute);
    return c == f->curves.constEnd() ? nullptr : curve(c.value());
}

int Show::setFixtureCurve(const QVector<int> &fids, const QString &attribute, int curveId)
{
    int n = 0;
    for (int fid : fids) {
        auto f = m_fixtures.find(fid);
        if (f == m_fixtures.end()) {
            const Fixture *cell = fixture(fid);
            f = cell && cell->master ? m_fixtures.find(cell->master) : m_fixtures.end();
        }
        if (f == m_fixtures.end())
            continue;
        if (curveId > 0 && m_curves.contains(curveId))
            f->curves.insert(attribute, curveId);
        else
            f->curves.remove(attribute);
        ++n;
    }
    if (n) {
        rebuildCells();
        notifyChanged(PatchPart);
    }
    return n;
}

// ===========================================================================
// Sessions
// ===========================================================================

bool Show::forwarded(const QString &op, const Executor *e, const QJsonObject &args)
{
    if (!m_forward)
        return false;
    QJsonObject a = args;
    a["op"] = op;
    if (e) {
        a["page"] = e->page;
        a["number"] = e->number;
    }
    return m_forward(a);
}

bool Show::runPlaybackAction(const QJsonObject &a)
{
    const QString op = a["op"].toString();
    if (op == QLatin1String("grandMaster")) {
        setGrandMaster(a["value"].toDouble());
        return true;
    }
    if (op == QLatin1String("blackout")) {
        setBlackout(a["on"].toBool());
        return true;
    }
    if (op == QLatin1String("grid")) {
        gridPress(a["group"].toInt(), a["type"].toInt(), a["preset"].toInt());
        return true;
    }
    if (op == QLatin1String("gridRelease")) {
        gridRelease(a["group"].toInt(), a["type"].toInt());
        return true;
    }
    if (op == QLatin1String("gridReleaseAll")) {
        gridReleaseAll();
        return true;
    }
    if (op == QLatin1String("rateTap") || op == QLatin1String("rateReset") || op == QLatin1String("rateFreeze")) {
        const int id = a["id"].toInt();
        if (op == QLatin1String("rateTap"))
            tapRateMaster(id);
        else if (op == QLatin1String("rateReset"))
            resetRateMaster(id);
        else
            toggleRateMasterFreeze(id);
        return true;
    }
    Executor *e = executor(a["page"].toInt(), a["number"].toInt());
    if (!e)
        return false;
    if (op == QLatin1String("go")) go(*e);
    else if (op == QLatin1String("goBack")) goBack(*e);
    else if (op == QLatin1String("goto")) gotoCue(*e, a["cue"].toInt(), a["useFade"].toBool(true));
    else if (op == QLatin1String("gotoFade")) gotoCue(*e, a["cue"].toInt(), a["fade"].toDouble());
    else if (op == QLatin1String("off")) off(*e, a["now"].toBool());
    else if (op == QLatin1String("load")) loadCue(*e, a["cue"].toInt(-1));
    else if (op == QLatin1String("pause")) togglePause(*e);
    else if (op == QLatin1String("button")) pressButton(*e, a["button"].toInt(), a["down"].toBool());
    else if (op == QLatin1String("fader")) setFader(*e, a["value"].toDouble());
    else return false;
    return true;
}

namespace {
// Keys of the show that stay on each station.
const QStringList &stationOwnKeys()
{
    static const QStringList keys = {"interface", "effectPhases", "format", "version", "midi", "outputs"};
    return keys;
}
// The settings the stations share (the page and selected sequence are each station's own; the
// grand master travels with what's running).
const QStringList &sharedSettings()
{
    static const QStringList keys = {"progFade", "progFadeTime", "cueFade", "cueDelay", "lowlight", "lowlightPreset"};
    return keys;
}
} // namespace

QStringList Show::sectionKeys(Parts parts)
{
    QStringList k;
    if (parts & PatchPart) k << "fixtureTypes" << "patch" << "defaults" << "curves";
    if (parts & GroupsPart) k << "groups";
    if (parts & PresetsPart) k << "presets";
    if (parts & SequencesPart) k << "sequences";
    if (parts & ExecutorsPart) k << "executors" << "pages" << "rateMasters";
    if (parts & SettingsPart) k << "settings" << "name" << "*extra";
    if (parts & EffectsPart) k << "effects" << "shapes" << "rateMasters";
    if (parts & ViewsPart) k << "views";
    if (parts & SpreadsPart) k << "spreads";
    if (parts & ParkPart) k << "parked";
    if (parts & MacrosPart) k << "macros";
    if (parts & PlotsPart) k << "plots";
    if (parts & ImagesPart) k << "images";
    k.removeDuplicates();
    return k;
}

QStringList Show::allSectionKeys() const
{
    QStringList k = sectionKeys(AllParts);
    k.removeAll(QStringLiteral("*extra"));
    for (auto it = m_extra.begin(); it != m_extra.end(); ++it)
        if (!stationOwnKeys().contains(it.key()))
            k << it.key();
    return k;
}

QJsonObject Show::sectionsJson(const QStringList &keysIn) const
{
    QStringList keys = keysIn;
    if (keys.removeAll(QStringLiteral("*extra")))
        for (auto it = m_extra.begin(); it != m_extra.end(); ++it)
            if (!stationOwnKeys().contains(it.key()) && !keys.contains(it.key()))
                keys << it.key();
    QJsonObject out;
    for (const QString &k : keys) {
        if (stationOwnKeys().contains(k))
            continue;
        if (k == QLatin1String("executors")) {
            QJsonArray arr;   // how they're set up; what's running is the primary's (liveJson)
            for (const Executor &e : m_executors)
                if (!e.isEmpty() || e.kind != ExecKind::Fader)
                    arr.append(e.toJson(false));
            out[k] = arr;
        } else if (k == QLatin1String("rateMasters")) {
            QJsonArray arr;
            for (const RateMaster &m : m_rateMasters)
                arr.append(m.toJson());
            out[k] = arr;
        } else if (k == QLatin1String("settings")) {
            const QJsonObject all = sectionValue(k).toObject();
            QJsonObject shared;
            for (const QString &sk : sharedSettings())
                shared[sk] = all[sk];
            out[k] = shared;
        } else if (const QJsonValue v = sectionValue(k); !v.isUndefined()) {
            out[k] = v;
        } else {
            out[k] = QJsonValue::Null;   // gone (an extra section removed)
        }
    }
    return out;
}

void Show::applySections(const QJsonObject &sections)
{
    if (sections.isEmpty())
        return;
    // Through a show of its own: this show as it is with those sections in, read as a show file
    // reads. Then into this one, keeping what's running and what's this station's own.
    QJsonObject full = toJson();
    for (auto it = sections.begin(); it != sections.end(); ++it) {
        const QString &k = it.key();
        if (stationOwnKeys().contains(k))
            continue;
        if (k == QLatin1String("settings")) {
            QJsonObject st = full["settings"].toObject();
            const QJsonObject in = it.value().toObject();
            for (auto s = in.begin(); s != in.end(); ++s)
                st[s.key()] = s.value();
            full["settings"] = st;
        } else if (it.value().isNull()) {
            full.remove(k);
        } else {
            full[k] = it.value();
        }
    }
    Show tmp;
    tmp.m_library = m_library;
    if (!tmp.fromJson(full))
        return;
    Snapshot snap = tmp.snapshot();
    snap.selection = m_selection;
    snap.programmer = m_programmer;
    snap.progEffects = m_progEffects;
    snap.selGrid = m_selGrid;
    snap.gridCursor = m_gridCursor;
    snap.activeSpread = m_activeSpread;
    snap.activeSpreadY = m_activeSpreadY;
    snap.spreadXOn = m_spreadXOn;
    snap.spreadYOn = m_spreadYOn;
    for (const QString &k : stationOwnKeys())
        if (m_extra.contains(k))
            snap.extra[k] = m_extra[k];
        else
            snap.extra.remove(k);
    // Rate masters as they're set up come in whole (restore keeps only their names and settings).
    const bool masters = sections.contains(QStringLiteral("rateMasters"));
    const Batch batch(this);
    restore(snap);
    if (masters)
        for (int i = 0; i < m_rateMasters.size() && i < tmp.m_rateMasters.size(); ++i) {
            const double live = m_rateMasters[i].value;
            const bool frozen = m_rateMasters[i].frozen;
            m_rateMasters[i] = tmp.m_rateMasters[i];
            m_rateMasters[i].value = live;
            m_rateMasters[i].frozen = frozen;
        }
    if (sections.contains(QStringLiteral("plots"))) {
        m_plots = tmp.m_plots;
        notifyChanged(PlotsPart);
    }
    if (sections.contains(QStringLiteral("settings"))) {
        m_lowlightOn = tmp.m_lowlightOn;
        m_lowlightPreset = tmp.m_lowlightPreset;
    }
}

QJsonObject Show::liveJson() const
{
    QJsonArray execs;
    for (const Executor &e : m_executors)
        if (!e.isEmpty())
            execs.append(e.toJson(true, true));
    QJsonArray masters;
    for (const RateMaster &m : m_rateMasters)
        masters.append(m.toJson());
    QJsonArray grid;   // the grid's playbacks, with what they play
    for (const GridPlayback &g : m_grid) {
        Executor copy = g.exec;
        copy.sequenceId = 1;   // so its playback is written
        QJsonObject o = copy.toJson(true, true);
        o["group"] = g.group;
        o["presetType"] = g.presetType;
        o["presetId"] = g.presetId;
        grid.append(o);
    }
    return QJsonObject{{"executors", execs}, {"rateMasters", masters}, {"grid", grid}, {"grandMaster", m_grandMaster},
                       {"blackout", m_blackout}, {"lastGo", m_lastGoSequence},
                       {"note", QJsonObject{{"text", m_lastNote.text}, {"sequence", m_lastNote.sequenceId},
                                            {"sequenceName", m_lastNote.sequenceName}, {"cue", m_lastNote.cue},
                                            {"cueName", m_lastNote.cueName}, {"stamp", double(m_lastNote.stamp)}}}};
}

void Show::applyLive(const QJsonObject &live)
{
    // Each executor's playback and keys as the primary has them (how they're set up comes with
    // the sections; one the primary has that isn't here yet waits for them).
    QHash<int, QJsonObject> incoming;
    for (const QJsonValue &v : live["executors"].toArray()) {
        const QJsonObject o = v.toObject();
        incoming.insert(execKey(o["page"].toInt(1), o["number"].toInt(201)), o);
    }
    QSet<const PlaybackState *> done;
    for (auto it = m_executors.begin(); it != m_executors.end(); ++it) {
        Executor &e = it.value();
        const auto in = incoming.constFind(it.key());
        if (in == incoming.constEnd()) {
            if (e.sequenceId && !done.contains(e.state.get()) && (e.pb().isOn() || e.pb().loadedIndex >= 0)) {
                done.insert(e.state.get());
                e.pb() = PlaybackState();
            }
            continue;
        }
        const Executor from = Executor::fromJson(*in);
        if (from.sequenceId != e.sequenceId || from.rateMaster != e.rateMaster || from.inhibitGroup != e.inhibitGroup)
            continue;   // set up differently here: the sections will tell
        e.fader = from.fader;
        e.flashHeld = from.flashHeld;
        e.tempHeld = from.tempHeld;
        e.swopHeld = from.swopHeld;
        e.flashStartedPlayback = from.flashStartedPlayback;
        for (int b = 0; b < 3; ++b)
            e.buttonDown[b] = from.buttonDown[b];
        if (e.sequenceId && !done.contains(e.state.get())) {
            done.insert(e.state.get());
            PlaybackState pb = *from.state;
            const Sequence *sq = sequence(e.sequenceId);
            if (!sq || pb.cueIndex >= sq->cues.size())
                pb = PlaybackState();
            else if (pb.fading && !pb.goingOff && pb.cueIndex >= 0)
                pb.timing = cueTiming(sq->cues[pb.cueIndex]);
            m_stamp = std::max(m_stamp, pb.stamp);
            e.pb() = pb;
        }
    }
    m_grid.clear();
    for (const QJsonValue &v : live["grid"].toArray()) {
        const QJsonObject o = v.toObject();
        GridPlayback g;
        g.group = o["group"].toInt();
        g.presetType = o["presetType"].toInt();
        g.presetId = o["presetId"].toInt();
        QJsonObject ex = o;
        ex["sequence"] = 0;
        g.exec.number = -1;
        if (o.contains("playback")) {
            Executor tmp = Executor::fromJson(QJsonObject{{"sequence", 1}, {"playback", o["playback"]}});
            *g.exec.state = *tmp.state;
        }
        if (g.exec.pb().fading && !g.exec.pb().goingOff)
            g.exec.pb().timing = TimingTable();   // shown in step with the primary, not to the fixture
        m_grid.insert({g.group, g.presetType}, g);
    }
    const QJsonArray masters = live["rateMasters"].toArray();
    for (int i = 0; i < masters.size() && i < m_rateMasters.size(); ++i)
        m_rateMasters[i] = RateMaster::fromJson(masters[i].toObject());
    m_grandMaster = std::clamp(live["grandMaster"].toDouble(m_grandMaster), 0.0, 1.0);
    m_blackout = live["blackout"].toBool(m_blackout);
    m_lastGoSequence = live["lastGo"].toInt(m_lastGoSequence);
    if (const QJsonObject n = live["note"].toObject(); quint64(n["stamp"].toDouble()) != m_lastNote.stamp && !n["text"].toString().isEmpty())
        setLastNote({n["text"].toString(), n["sequence"].toInt(), n["sequenceName"].toString(), n["cue"].toString(),
                     n["cueName"].toString(), quint64(n["stamp"].toDouble())});
    notifyChanged(ExecutorsPart | EffectsPart);
}

// ===========================================================================
// spread
// ===========================================================================

const Spread *Show::spread(int id) const
{
    auto it = m_spreads.constFind(id);
    return it == m_spreads.constEnd() ? nullptr : &it.value();
}

void Show::setSpread(const Spread &m)
{
    m_spreads.insert(m.id, m);
    notifyChanged(SpreadsPart | SequencesPart);
}

void Show::deleteSpread(int id)
{
    if (m_spreads.remove(id))
        notifyChanged(SpreadsPart | SequencesPart);
}

bool Show::storeSpread(int id, const QString &name, int axis, int *secondId)
{
    if (id < 1)
        return false;
    if (secondId)
        *secondId = 0;
    if (axis < 0 && liveSpread(Spread::Axis::X) && liveSpread(Spread::Axis::Y)) {
        auto layout = [](Spread m) {
            m.id = 0;
            m.name.clear();
            m.onX = m.onY = false;
            return m.toJson();
        };
        if (layout(m_activeSpread) == layout(m_activeSpreadY))
            return storeSpread(id, name, 2);
        int second = id + 1;
        while (m_spreads.contains(second))
            ++second;
        storeSpread(id, name, 0);
        storeSpread(second, name.isEmpty() ? QString() : name + QStringLiteral(" Y"), 1);
        if (secondId)
            *secondId = second;
        return true;
    }
    // The slot asked for (0 X, 1 Y, 2 X's settings for both); otherwise the one in use (X first).
    const bool y = axis == 1 || (axis < 0 && !liveSpread(Spread::Axis::X) && liveSpread(Spread::Axis::Y));
    Spread m = y ? m_activeSpreadY : m_activeSpread;
    m.onX = axis == 2 || !y;
    m.onY = axis == 2 || y;
    m.id = id;
    m.name = !name.isEmpty() ? name : m_spreads.contains(id) ? m_spreads[id].name : QString();
    if (m.name.isEmpty())
        m.name = m.isDefault() ? tr("Spread %1").arg(id) : m.summary();
    setSpread(m);
    // What's on the selection now is this pool spread (editing it in the modifier edits the pool).
    Spread &slot = y ? m_activeSpreadY : m_activeSpread;
    slot.id = id;
    slot.name = m.name;
    return true;
}

bool Show::recallSpread(int id)
{
    const Spread *m = spread(id);
    if (!m)
        return false;
    setActiveSpread(*m);
    if (m->onX)
        setSpreadAxisOn(Spread::Axis::X, true);
    if (m->onY)
        setSpreadAxisOn(Spread::Axis::Y, true);
    return true;
}

void Show::setActiveSpread(const Spread &m)
{
    // Into the slot for each axis it works on: an X spread and a Y spread stack.
    if (m.onY) {
        m_activeSpreadY = m;
        m_activeSpreadY.onX = false;
        m_activeSpreadY.onY = true;
    }
    if (m.onX || !m.onY) {
        m_activeSpread = m;
        m_activeSpread.onX = true;
        m_activeSpread.onY = false;
    }
    notifyChanged(ProgrammerPart | SpreadsPart);
}

void Show::setActiveSpread(Spread::Axis axis, const Spread &m)
{
    Spread one = m;
    one.onX = axis == Spread::Axis::X;
    one.onY = axis == Spread::Axis::Y;
    (axis == Spread::Axis::Y ? m_activeSpreadY : m_activeSpread) = one;
    notifyChanged(ProgrammerPart | SpreadsPart);
}

void Show::setSpreadAxisOn(Spread::Axis axis, bool on)
{
    (axis == Spread::Axis::Y ? m_spreadYOn : m_spreadXOn) = on;
    notifyChanged(ProgrammerPart | SpreadsPart);
}

const Spread *Show::liveSpread(Spread::Axis axis) const
{
    const Spread &m = activeSpread(axis);
    return spreadAxisOn(axis) && !m.isDefault() ? &m : nullptr;
}

QString Show::activeSpreadSummary() const
{
    QStringList parts;
    const Spread *x = liveSpread(Spread::Axis::X);
    const Spread *y = liveSpread(Spread::Axis::Y);
    if (x)   // with a Y spread running too, say which this one is
        parts << ((y && !x->onY) ? QStringLiteral("X: ") + x->summary() : x->summary());
    if (y)
        parts << y->summary();
    return parts.join(QStringLiteral(" · "));
}

QVector<int> Show::workingSelection() const
{
    QVector<QPoint> grid = selectionGrid(m_selection);
    return applySpreads(liveSpread(Spread::Axis::X), liveSpread(Spread::Axis::Y), m_selection, &grid);
}

int Show::setProgrammerTiming(bool delay, const QVector<double> &points, int feature, const QString &attribute)
{
    const QVector<int> fids = workingSelection();
    const QVector<double> frac = gridTimeFractions(liveSpread(Spread::Axis::X), liveSpread(Spread::Axis::Y), fids, selectionGrid(fids));
    int n = 0;
    for (int i = 0; i < fids.size(); ++i) {
        auto f = m_programmer.find(fids[i]);
        if (f == m_programmer.end())
            continue;
        const double v = points.isEmpty() ? -1.0 : std::max(0.0, alongPoints(points, frac[i]));
        for (auto a = f->begin(); a != f->end(); ++a) {
            if (!attribute.isEmpty() ? a.key() != attribute : feature && int(featureOf(a.key())) != feature)
                continue;
            (delay ? a->delay : a->fade) = v;
            ++n;
        }
    }
    if (n)
        notifyChanged(ProgrammerPart);
    return n;
}

// ===========================================================================
// Images
// ===========================================================================

void Show::resetImages()
{
    m_images.clear();
    for (const PoolImage &img : defaultPoolImages())
        m_images.insert(img.id, img);
}

const PoolImage *Show::image(int id) const
{
    auto it = m_images.constFind(id);
    return it == m_images.constEnd() ? nullptr : &it.value();
}

void Show::setImage(const PoolImage &img)
{
    if (img.id <= 0)
        return;
    m_images.insert(img.id, img);
    notifyChanged(ImagesPart | PlotsPart);
}

int Show::nextFreeImage(int from) const
{
    int id = std::max(1, from);
    while (m_images.contains(id))
        ++id;
    return id;
}

bool Show::imageDataUsable(const QByteArray &d)
{
    if (PoolImage::dataIsSvg(d))
        return d.contains("<svg");
    return d.startsWith("\x89PNG") || d.startsWith("\xFF\xD8") || d.startsWith("GIF8") || d.startsWith("BM");
}

int Show::addImage(const QByteArray &data, const QString &name, const QString &file, int id)
{
    if (!imageDataUsable(data))
        return 0;
    PoolImage img;
    img.id = id > 0 ? id : nextFreeImage();
    img.name = name;
    img.data = data;
    img.file = file;
    setImage(img);
    return img.id;
}

int Show::importImage(const QString &path, int id, QString *error)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (error)
            *error = tr("Couldn't open %1").arg(path);
        return 0;
    }
    const QByteArray data = f.readAll();
    const QFileInfo info(path);
    const int got = addImage(data, info.completeBaseName(), info.fileName(), id);
    if (!got && error)
        *error = tr("%1 isn't a picture Lumora can use (SVG, PNG, JPEG, BMP or GIF)").arg(info.fileName());
    return got;
}

void Show::deleteImage(int id)
{
    if (m_images.remove(id))
        notifyChanged(ImagesPart | PlotsPart);
}

bool Show::moveImage(int from, int to, bool copy)
{
    if (!m_images.contains(from) || to <= 0 || from == to || m_images.contains(to))
        return false;
    PoolImage img = m_images.value(from);
    img.id = to;
    m_images.insert(to, img);
    if (!copy) {
        m_images.remove(from);
        // What used it follows it to its new number.
        for (Plot &p : m_plots) {
            for (PlotItem &it : p.items)
                if (it.kind == PlotItem::Image) {
                    if (it.imageId == from)
                        it.imageId = to;
                    if (it.litImageId == from)
                        it.litImageId = to;
                }
            if (p.backgroundImageId == from)
                p.backgroundImageId = to;
        }
    }
    notifyChanged(ImagesPart | PlotsPart);
    return true;
}

bool Show::commandLive(const QString &command) const
{
    const QString c = command.simplified();
    // Goto Cue 3 Sequence 5 / Goto Cue 3 Executor 1.201 (in either order, Fade… after it)
    static const QRegularExpression gotoRx(QStringLiteral("^goto\\b"), QRegularExpression::CaseInsensitiveOption);
    if (gotoRx.match(c).hasMatch()) {
        static const QRegularExpression cueRx(QStringLiteral("\\bcue\\s+(\\d+(?:\\.\\d+)?)"), QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression seqRx(QStringLiteral("\\bsequence\\s+(\\d+)"), QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression exRx(QStringLiteral("\\bexecutor\\s+(?:(\\d+)\\.)?(\\d+)"), QRegularExpression::CaseInsensitiveOption);
        const auto cue = cueRx.match(c);
        if (!cue.hasMatch())
            return false;
        const double number = cue.captured(1).toDouble();
        QVector<const Executor *> candidates;
        if (const auto sq = seqRx.match(c); sq.hasMatch()) {
            const int id = sq.captured(1).toInt();
            for (const Executor &e : m_executors)
                if (e.sequenceId == id)
                    candidates << &e;
        } else if (const auto ex = exRx.match(c); ex.hasMatch()) {
            const int page = ex.captured(1).isEmpty() ? m_page : ex.captured(1).toInt();
            auto it = m_executors.constFind(page * 1000 + ex.captured(2).toInt());
            if (it != m_executors.constEnd())
                candidates << &*it;
        } else {
            for (const Executor &e : m_executors)
                if (e.sequenceId == m_selectedSequence)
                    candidates << &e;
        }
        for (const Executor *e : candidates) {
            const Sequence *sq = sequence(e->sequenceId);
            const PlaybackState &pb = e->pb();
            if (sq && pb.isOn() && !pb.goingOff && pb.cueIndex == sq->indexOf(number))
                return true;
        }
        return false;
    }
    // Copy Preset 4.2 At 4.101 (/o), Copy Color.2 At Color.101
    static const QRegularExpression copyRx(
        QStringLiteral("^copy\\s+(?:preset\\s+)?([a-z]*\\.?\\d+(?:\\.\\d+)?)\\s+at\\s+(?:preset\\s+)?([a-z]*\\.?\\d+(?:\\.\\d+)?)"),
        QRegularExpression::CaseInsensitiveOption);
    if (const auto m = copyRx.match(c); m.hasMatch()) {
        auto ref = [](const QString &t, int *type, int *id) {
            const QString head = t.section('.', 0, 0), tail = t.section('.', 1);
            if (tail.isEmpty())
                return false;
            *type = head.toInt() > 0 ? head.toInt() : presetTypeFromName(head);
            *id = tail.toInt();
            return *type > 0 && *id > 0;
        };
        int t1, i1, t2, i2;
        if (!ref(m.captured(1), &t1, &i1) || !ref(m.captured(2), &t2, &i2))
            return false;
        const Preset *a = preset(t1, i1), *b = preset(t2, i2);
        if (!a || !b)
            return false;
        auto content = [](const Preset &p) {
            QJsonObject o = p.toJson();
            o.remove(QStringLiteral("id"));
            o.remove(QStringLiteral("name"));
            o.remove(QStringLiteral("type"));
            return o;
        };
        return content(*a) == content(*b);
    }
    return false;
}

int Show::imageUses(int id) const
{
    int n = 0;
    for (const Plot &p : m_plots) {
        for (const PlotItem &it : p.items)
            n += it.kind == PlotItem::Image && (it.imageId == id || it.litImageId == id);
        n += p.backgroundImageId == id;
    }
    return n;
}

bool Show::addImageToPlot(int plotId, int imageId, const QPointF *at)
{
    const PoolImage *img = image(imageId);
    if (plotId <= 0 || !img)
        return false;
    Plot p = m_plots.value(plotId);
    p.id = plotId;
    const QRectF b = p.bounds();
    PlotItem it;
    it.kind = PlotItem::Image;
    it.imageId = imageId;
    it.imageName = img->name;
    if (img->tintable)
        it.color = QStringLiteral("#e6e9ee");
    const bool truss = img->builtin == QLatin1String("truss");
    it.rect = QRectF(b.isNull() ? 0.0 : b.left(), b.isNull() ? 0.0 : b.bottom() + 24.0, truss ? 192 : 64, truss ? 24 : 64);
    if (at)
        it.rect.moveCenter(*at);
    p.items << it;
    m_plots.insert(plotId, p);
    notifyChanged(PlotsPart);
    return true;
}

void Show::imagesIntoPool()
{
    // Pictures kept inside plots (shows before the image pool): each different one goes into
    // the pool once (the built-in symbols match the ones already there) and the plot uses it.
    auto poolId = [this](const QByteArray &data, const QString &name) {
        for (auto it = m_images.cbegin(); it != m_images.cend(); ++it)
            if (it->data == data)
                return it.key();
        PoolImage img;
        img.id = nextFreeImage();
        img.name = QFileInfo(name).completeBaseName();
        img.file = name;
        img.data = data;
        m_images.insert(img.id, img);
        return img.id;
    };
    for (Plot &p : m_plots) {
        for (PlotItem &it : p.items)
            if (it.kind == PlotItem::Image && it.imageId <= 0 && !it.image.isEmpty()) {
                it.imageId = poolId(it.image, it.imageName);
                it.image.clear();
            }
        if (p.backgroundImageId <= 0 && !p.backgroundImage.isEmpty()) {
            p.backgroundImageId = poolId(p.backgroundImage, p.backgroundName);
            p.backgroundImage.clear();
        }
    }
}

// ===========================================================================
// Plots
// ===========================================================================

const Plot *Show::plot(int id) const
{
    auto it = m_plots.constFind(id);
    return it == m_plots.constEnd() ? nullptr : &it.value();
}

void Show::setPlot(const Plot &p)
{
    if (p.id <= 0)
        return;
    m_plots.insert(p.id, p);
    notifyChanged(PlotsPart);
}

bool Show::storePlot(int id, const QString &name)
{
    if (id <= 0)
        return false;
    Plot p = m_plots.value(id);
    p.id = id;
    if (!name.isEmpty())
        p.name = name;
    m_plots.insert(id, p);
    notifyChanged(PlotsPart);
    return true;
}

void Show::deletePlot(int id)
{
    if (m_plots.remove(id))
        notifyChanged(PlotsPart);
}

bool Show::movePlot(int from, int to, bool copy)
{
    if (!m_plots.contains(from) || to <= 0 || from == to || m_plots.contains(to))
        return false;
    Plot p = m_plots.value(from);
    p.id = to;
    if (!copy)
        m_plots.remove(from);
    m_plots.insert(to, p);
    notifyChanged(PlotsPart);
    return true;
}

int Show::addFixturesToPlot(int id, const QVector<int> &fids, const QPointF *at)
{
    if (id <= 0)
        return 0;
    Plot p = m_plots.value(id);
    p.id = id;
    // A new row under everything already there, wrapping every 12.
    const QRectF b = p.bounds();
    const double top = b.isNull() ? 0.0 : b.bottom() + 24.0;
    const double left = b.isNull() ? 0.0 : b.left();
    int n = 0;
    for (int fid : fids) {
        if (!hasFixture(fid))
            continue;
        if (const int there = p.indexOfFixture(fid); there >= 0) {
            if (at) {   // already on it: moves to where it was put
                p.items[there].rect.moveTopLeft(QPointF(at->x() - 24.0 + n * 60.0, at->y() - 24.0));
                ++n;
            }
            continue;
        }
        PlotItem it;
        it.kind = PlotItem::Fixture;
        it.fid = fid;
        it.round = isCellId(fid);   // subfixtures as dots
        it.rect = QRectF(left + (n % 12) * 60.0, top + (n / 12) * 72.0, 48, 48);
        if (at)   // where it was tapped, the rest in a line to its right (in selection order)
            it.rect = QRectF(at->x() - 24.0 + n * 60.0, at->y() - 24.0, 48, 48);
        p.items << it;
        ++n;
    }
    m_plots.insert(id, p);
    notifyChanged(PlotsPart);
    return n;
}

bool Show::addObjectToPlot(int id, const QString &object, const QPointF *at)
{
    if (id <= 0 || object.isEmpty())
        return false;
    Plot p = m_plots.value(id);
    p.id = id;
    const QRectF b = p.bounds();
    PlotItem it;
    it.kind = PlotItem::Object;
    it.object = object;
    it.rect = QRectF(b.isNull() ? 0.0 : b.left(), b.isNull() ? 0.0 : b.bottom() + 24.0, 120, 56);
    if (at)
        it.rect.moveCenter(*at);
    p.items << it;
    m_plots.insert(id, p);
    notifyChanged(PlotsPart);
    return true;
}

// ===========================================================================
// Macros
// ===========================================================================

const Macro *Show::macro(int id) const
{
    auto it = m_macros.constFind(id);
    return it == m_macros.constEnd() ? nullptr : &it.value();
}

void Show::setMacro(const Macro &m)
{
    if (m.id <= 0)
        return;
    m_macros.insert(m.id, m);
    notifyChanged(MacrosPart);
}

bool Show::storeMacro(int id, const QString &name)
{
    if (id <= 0)
        return false;
    Macro m = m_macros.value(id);
    m.id = id;
    if (!name.isEmpty())
        m.name = name;
    m_macros.insert(id, m);
    notifyChanged(MacrosPart);
    return true;
}

void Show::deleteMacro(int id)
{
    offMacro(id);
    if (m_macros.remove(id))
        notifyChanged(MacrosPart);
}

bool Show::moveMacro(int from, int to, bool copy)
{
    if (!m_macros.contains(from) || to <= 0 || from == to || m_macros.contains(to))
        return false;
    Macro m = m_macros.value(from);
    m.id = to;
    if (!copy) {
        offMacro(from);
        m_macros.remove(from);
    }
    m_macros.insert(to, m);
    notifyChanged(MacrosPart);
    return true;
}

const MacroRun *Show::macroRun(int id) const
{
    for (const MacroRun &r : m_macroRuns)
        if (r.id == id)
            return &r;
    return nullptr;
}

void Show::goMacro(int id)
{
    const Macro *m = macro(id);
    if (!m || m->lines.isEmpty())
        return;
    if (m_executingMacro == id) {   // "Go Macro 3" inside macro 3: from the top again, a loop
        m_macroRestart.insert(id);
        return;
    }
    bool running = false;
    for (MacroRun &r : m_macroRuns)
        if (r.id == id) {   // a tap goes on: from a Wait, or now instead of after the Follow time
            r.waiting = false;
            r.timeLeft = 0.0;
            running = true;
        }
    if (!running)
        m_macroRuns.append({id, 0, 0.0, false});
    processMacros();
    notifyChanged(MacrosPart);
}

void Show::offMacro(int id)
{
    const int before = int(m_macroRuns.size());
    for (int i = int(m_macroRuns.size()) - 1; i >= 0; --i)
        if (id == 0 || m_macroRuns[i].id == id)
            m_macroRuns.removeAt(i);
    if (int(m_macroRuns.size()) != before)
        notifyChanged(MacrosPart);
}

void Show::tickMacros(double dt)
{
    bool due = false;
    for (MacroRun &r : m_macroRuns)
        if (!r.waiting && r.timeLeft <= 0)
            due = true;   // left over from a long loop with no time in it
        else if (!r.waiting && r.timeLeft > 0) {
            r.timeLeft = std::max(0.0, r.timeLeft - dt);
            due |= r.timeLeft <= 0;
        }
    if (due) {
        processMacros();
        notifyChanged(MacrosPart);
    }
}

void Show::processMacros()
{
    if (m_processingMacros)   // a line started a macro: the loop below gets to it
        return;
    m_processingMacros = true;
    auto find = [this](int id) -> MacroRun * {
        for (MacroRun &r : m_macroRuns)
            if (r.id == id)
                return &r;
        return nullptr;
    };
    int budget = 2000;   // a macro that loops with no time in it can't hang the console
    bool progress = true;
    while (progress && budget > 0) {
        progress = false;
        QVector<int> ids;
        for (const MacroRun &r : m_macroRuns)
            ids << r.id;
        for (int id : ids) {
            MacroRun *r = find(id);
            if (!r || r->waiting || r->timeLeft > 0)
                continue;
            const Macro *m = macro(id);
            if (!m || r->line >= m->lines.size()) {
                offMacro(id);
                progress = true;
                continue;
            }
            const Macro copy = *m;   // the line may change or delete its own macro
            const int index = r->line;
            r->line = index + 1;
            const MacroLine &line = copy.lines[index];
            bool keepGoing = true;
            if (line.enabled && !line.command.trimmed().isEmpty()) {
                m_executingMacro = id;
                keepGoing = runMacroLine(copy, line);
                m_executingMacro = 0;
                --budget;
            }
            progress = true;
            r = find(id);   // "Off Macro" in the line, or anything else, may have stopped it
            if (!r)
                continue;
            if (!keepGoing) {
                offMacro(id);
                continue;
            }
            if (m_macroRestart.remove(id)) {
                r->line = 0;
                r->waiting = false;
                r->timeLeft = line.wait == MacroWait::Follow ? line.time : 0.0;
                continue;
            }
            if (r->line >= copy.lines.size()) {   // that was the last line
                offMacro(id);
                continue;
            }
            if (line.wait == MacroWait::Wait)
                r->waiting = true;
            else
                r->timeLeft = line.time;
        }
    }
    m_processingMacros = false;
}

bool Show::runMacroLine(const Macro &m, const MacroLine &line)
{
    const QString command = expandVariables(line.command);
    if (m_macroExec)
        return m_macroExec(m, line, command);
    QString cmd = command.trimmed();
    if (cmd.endsWith('@'))   // "finish it yourself": nobody's there, so it runs as it is
        cmd.chop(1);
    if (cmd.startsWith('@'))
        cmd.remove(0, 1);
    if (cmd.contains('('))   // a popup needs someone to answer it
        return false;
    CommandLine cl(this);
    cl.execute(cmd);
    return true;
}

void Show::setMacroVariable(const QString &name, const QString &value)
{
    m_macroVars.insert(name.toLower(), value);
}

QString Show::expandVariables(const QString &command) const
{
    if (!command.contains('$'))
        return command;
    static const QRegularExpression var(QStringLiteral("\\$([A-Za-z_][A-Za-z0-9_]*)"));
    QString out;
    int last = 0;
    auto it = var.globalMatch(command);
    while (it.hasNext()) {
        const QRegularExpressionMatch mt = it.next();
        out += command.mid(last, mt.capturedStart() - last);
        const QString name = mt.captured(1);
        out += hasMacroVariable(name) ? macroVariable(name) : mt.captured(0);
        last = mt.capturedEnd();
    }
    out += command.mid(last);
    return out;
}

bool Show::setAppearance(const QString &what, int id, const QString &color)
{
    if (what == QLatin1String("sequence")) {
        Sequence *seq = sequenceMutable(id);
        if (!seq)
            return false;
        seq->color = color;
        notifyChanged(SequencesPart | ExecutorsPart);
        return true;
    }
    if (what == QLatin1String("ratemaster")) {
        const RateMaster *cur = rateMaster(id);
        if (!cur)
            return false;
        RateMaster m = *cur;
        m.color = color;
        setRateMaster(m);
        return true;
    }
    if (what == QLatin1String("macro")) {
        auto it = m_macros.find(id);
        if (it == m_macros.end())
            return false;
        it->color = color;
        notifyChanged(MacrosPart);
        return true;
    }
    return false;
}

void Show::anglesToDegrees()
{
    // A fixture's own range when the value belongs to one; otherwise the first fixture of that
    // type, or any fixture, with the attribute; otherwise the usual 540/270.
    auto any = [this](const QString &typeId, const QString &a) -> const ChannelDef * {
        for (const Fixture &f : m_fixtures)
            if (typeId.isEmpty() || f.typeId == typeId)
                if (const ChannelDef *c = channelOf(f.fid, a))
                    return c;
        return nullptr;
    };
    auto convert = [&](int fid, const QString &typeId, const QString &a, double v) {
        const ChannelDef *c = fid ? channelOf(fid, a) : nullptr;
        if (!c)
            c = any(typeId, a);
        if (c)
            return c->fromDmx(v);
        return -defaultAngleSpan(a) / 2 + v * defaultAngleSpan(a);
    };
    auto rawAttr = [&](RawAttr &attrs, int fid, const QString &typeId) {
        for (auto it = attrs.begin(); it != attrs.end(); ++it)
            if (isAngle(it.key()))
                it.value() = convert(fid, typeId, it.key(), it.value());
    };
    auto table = [&](ValueTable &t) {
        for (auto f = t.begin(); f != t.end(); ++f)
            for (auto a = f->begin(); a != f->end(); ++a)
                if (isAngle(a.key()))
                    a->value = convert(f.key(), QString(), a.key(), a->value);
    };
    for (auto &pool : m_presets)
        for (Preset &p : pool) {
            rawAttr(p.universal, 0, QString());
            for (auto it = p.perType.begin(); it != p.perType.end(); ++it)
                rawAttr(it.value(), 0, it.key());
            for (auto it = p.perFixture.begin(); it != p.perFixture.end(); ++it)
                rawAttr(it.value(), it.key(), QString());
        }
    for (Sequence &seq : m_sequences)
        for (Cue &c : seq.cues)
            table(c.values);
    table(m_defaults);
    for (Effect &e : m_effects)
        for (EffectLayer &l : e.layers) {
            for (EffectPoint &p : l.points)
                rawAttr(p.values, 0, QString());
            rawAttr(l.center.values, 0, QString());
        }
}

// ---------------------------------------------------------------------------
// Views
// ---------------------------------------------------------------------------

const StoredView *Show::view(int id) const
{
    auto it = m_views.constFind(id);
    return it == m_views.cend() ? nullptr : &it.value();
}

bool Show::storeView(int id, const QString &name)
{
    if (id <= 0 || !m_layoutProvider)
        return false;
    const std::optional<QJsonArray> layout = m_layoutProvider();
    if (!layout)
        return false;
    StoredView v = m_views.value(id);
    v.id = id;
    v.layout = *layout;
    if (!name.isEmpty())
        v.name = name;
    if (v.name.isEmpty())
        v.name = tr("View %1").arg(id);
    m_views.insert(id, v);
    notifyChanged(ViewsPart);
    return true;
}

void Show::setView(const StoredView &v)
{
    if (v.id <= 0)
        return;
    m_views.insert(v.id, v);
    notifyChanged(ViewsPart);
}

void Show::setViews(const QList<StoredView> &views)
{
    m_views.clear();
    for (const StoredView &v : views)
        if (v.id > 0)
            m_views.insert(v.id, v);
    notifyChanged(ViewsPart);
}

void Show::deleteView(int id)
{
    if (m_views.remove(id))
        notifyChanged(ViewsPart);
}

int Show::nextFreeViewId() const
{
    int id = 1;
    while (m_views.contains(id))
        ++id;
    return id;
}

} // namespace lumora
