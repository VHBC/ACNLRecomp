// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#include <algorithm>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include "acnl_window/acnl/save_library.h"

namespace ACNL {

namespace {

constexpr char ZEROS[] = "00000000000000000000000000000000"; // Azahar's system and SD card ids
// The backups each town keeps (2026-11-26; before, 10 for all towns together, so ten starts of a damaged save pushed
// out every good copy): its newest 10, and the newest of each of the last 7 days it was played
constexpr int KEEP_PER_TOWN = 10;
constexpr int KEEP_DAYS = 7;

/// What a fresh save folder's .metadata holds (the archive's format info) when a slot has none
constexpr char DEFAULT_METADATA[16] = {0, 0, 4, 0, 1, 0, 0, 0, 16, 0, 0, 0, 1, 0, 0, 0};

bool CopyTree(const QString& src, const QString& dst) {
    QDir s(src);
    if (!s.exists() || !QDir().mkpath(dst)) {
        return false;
    }
    for (const QFileInfo& e : s.entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden)) {
        const QString to = dst + QLatin1Char('/') + e.fileName();
        if (e.isDir()) {
            if (!CopyTree(e.filePath(), to)) {
                return false;
            }
        } else {
            QFile::remove(to);
            if (!QFile::copy(e.filePath(), to)) {
                return false;
            }
        }
    }
    return true;
}

QString SafeName(QString name) {
    for (QChar& c : name) {
        if (QStringLiteral("<>:\"/\\|?*").contains(c)) {
            c = QLatin1Char('_');
        }
    }
    return name.trimmed().isEmpty() ? QStringLiteral("save") : name.trimmed();
}

/// Both folders hold the same files with the same bytes
bool SameTree(const QString& a, const QString& b) {
    const auto filter = QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden;
    const QFileInfoList ea = QDir(a).entryInfoList(filter, QDir::Name), eb = QDir(b).entryInfoList(filter, QDir::Name);
    if (ea.size() != eb.size()) {
        return false;
    }
    for (int i = 0; i < ea.size(); ++i) {
        if (ea[i].fileName() != eb[i].fileName() || ea[i].isDir() != eb[i].isDir()) {
            return false;
        }
        if (ea[i].isDir()) {
            if (!SameTree(ea[i].filePath(), eb[i].filePath())) {
                return false;
            }
            continue;
        }
        if (ea[i].size() != eb[i].size()) {
            return false;
        }
        QFile fa(ea[i].filePath()), fb(eb[i].filePath());
        if (!fa.open(QIODevice::ReadOnly) || !fb.open(QIODevice::ReadOnly)) {
            return false;
        }
        while (!fa.atEnd()) {
            if (fa.read(1 << 16) != fb.read(1 << 16)) {
                return false;
            }
        }
    }
    return true;
}

/// A town's backups in _backups ("<time> <name> - <id>"), oldest first
QStringList TownBackups(const QString& backups, const QString& id) {
    QStringList mine;
    for (const QString& name : QDir(backups).entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
        if (name.endsWith(QStringLiteral(" - ") + id) && name.contains(QLatin1Char(' ')) &&
            !name.endsWith(QStringLiteral(".partial"))) {
            mine.push_back(name);
        }
    }
    return mine;
}

QString Stamp(const QString& format) {
    return QDateTime::currentDateTime().toString(format);
}

} // namespace

SaveLibrary::SaveLibrary(const QString& user_dir, const QString& sdmc_dir) {
    root = QDir(user_dir).filePath(QStringLiteral("acnl_saves"));
    const QString card = QDir(sdmc_dir).filePath(
        QStringLiteral("Nintendo 3DS/%1/%2").arg(QLatin1String(ZEROS), QLatin1String(ZEROS)));
    live_data = card + QStringLiteral("/title/00040000/00198e00/data/00000001");
    live_meta = live_data + QStringLiteral(".metadata");
    live_ext = card + QStringLiteral("/extdata/00000000/0000198E");
    QDir().mkpath(root);
    Load();
    AdoptFolders();
    if (QFileInfo::exists(live_data + QStringLiteral("/garden_plus.dat"))) {
        ImportLive();
    }
    PickActive();
}

// A save on the emulated SD card (played from there before the library existed, or put there by hand, the usual way
// to give an emulator a save) becomes a town of its own, and then goes off the SD card into the backups.
// (2026-11-26: it used to be copied over the active town's save, with no backup of that town first.)
void SaveLibrary::ImportLive() {
    const QString id = NewId();
    const QString name = QStringLiteral("Save from the SD card");
    const QString dir = FolderFor(name, id);
    bool ok = CopyTree(live_data, dir + QStringLiteral("/save"));
    if (ok && QFileInfo::exists(live_meta)) {
        ok = QFile::copy(live_meta, dir + QStringLiteral("/save.metadata"));
    }
    if (ok && QDir(live_ext).exists()) {
        ok = CopyTree(live_ext, dir + QStringLiteral("/extdata"));
    }
    if (!ok) { // (the copy on the SD card stays as it is: tried again at the next start)
        QDir(dir).removeRecursively();
        return;
    }
    saves.push_back(SaveSlot{id, name, QStringLiteral("the emulated SD card"), QDateTime::currentDateTime(),
                             QDateTime()});
    if (!Find(active)) {
        active = id;
    }
    Write();
    const QString moved = root + QStringLiteral("/_backups/") + Stamp(QStringLiteral("yyyyMMdd-hhmmss")) +
                          QStringLiteral("-from-sd-card");
    QDir().mkpath(moved);
    const bool gone = QDir().rename(live_data, moved + QStringLiteral("/save"));
    QFile::rename(live_meta, moved + QStringLiteral("/save.metadata"));
    if (QDir(live_ext).exists()) {
        QDir().rename(live_ext, moved + QStringLiteral("/extdata"));
    }
    if (!gone) { // (in use or not movable: renamed where it is, so it is not taken a second time)
        QFile::rename(live_data + QStringLiteral("/garden_plus.dat"),
                      live_data + QStringLiteral("/garden_plus.dat.imported"));
    }
}

// Town folders that library.json does not list ("<name> - <id>" with a save/ folder): copied in by hand, or the list
// was lost. They are listed again (the phone app has always done this).
void SaveLibrary::AdoptFolders() {
    static const QRegularExpression id_pattern(QStringLiteral("^\\d{8}-\\d{6}(-\\d+)?$"));
    bool changed = false;
    for (const QFileInfo& d : QDir(root).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
        const QString folder = d.fileName();
        if (folder.startsWith(QLatin1Char('_')) || folder.endsWith(QStringLiteral(".new")) ||
            folder.endsWith(QStringLiteral(".partial")) || !QDir(d.filePath() + QStringLiteral("/save")).exists()) {
            continue;
        }
        const int cut = folder.lastIndexOf(QStringLiteral(" - "));
        QString id = cut > 0 ? folder.mid(cut + 3) : QString();
        if (!id.isEmpty() && Find(id)) {
            continue;
        }
        QString name = cut > 0 ? folder.left(cut) : folder;
        const bool good_id = id_pattern.match(id).hasMatch();
        if (!good_id || FolderFor(name, id) != d.filePath()) {
            const QString new_id = NewId();
            if (!good_id) {
                name = folder;
            }
            if (!QDir().rename(d.filePath(), FolderFor(name, new_id))) {
                continue;
            }
            id = new_id;
        }
        saves.push_back(SaveSlot{id, name, QString(), QDateTime::currentDateTime(), QDateTime()});
        changed = true;
    }
    if (changed) {
        Write();
    }
}

// No town in use (the list was lost, or this is a new library) while there are towns: the one played last.
void SaveLibrary::PickActive() {
    if (Find(active) || saves.empty()) {
        return;
    }
    QDateTime newest;
    for (const SaveSlot& s : saves) {
        const QFileInfo save(SlotDir(s.id) + QStringLiteral("/save/garden_plus.dat"));
        const QDateTime when = save.exists() ? save.lastModified() : s.last_played;
        if (when.isValid() && (!newest.isValid() || when > newest)) {
            newest = when;
            active = s.id;
        }
    }
    if (!active.isEmpty()) {
        Write();
    }
}

bool SaveLibrary::PrepareForPlay(QString* save_dir, QString* metadata, QString* extdata_dir) {
    if (!Find(active)) { // no save yet: the game makes a new town, in a new slot
        SaveSlot s{NewId(), QStringLiteral("New town"), QString(), QDateTime::currentDateTime(), QDateTime()};
        QDir().mkpath(FolderFor(s.name, s.id));
        saves.push_back(s);
        active = s.id;
        Write();
    }
    const QString dir = SlotDir(active);
    // a save without its format file (from a backup tool) would look unformatted, and the game would format it
    if (QFileInfo::exists(dir + QStringLiteral("/save/garden_plus.dat")) &&
        !QFileInfo::exists(dir + QStringLiteral("/save.metadata"))) {
        QFile f(dir + QStringLiteral("/save.metadata"));
        if (f.open(QIODevice::WriteOnly)) {
            f.write(DEFAULT_METADATA, sizeof(DEFAULT_METADATA));
        }
    }
    BackupSlot(active);
    *save_dir = dir + QStringLiteral("/save/");
    *metadata = dir + QStringLiteral("/save.metadata");
    *extdata_dir = dir + QStringLiteral("/extdata/");
    return true;
}

bool SaveLibrary::ActivePaths(QString* save_dir, QString* metadata, QString* extdata_dir) const {
    if (!Find(active)) {
        return false;
    }
    const QString dir = SlotDir(active);
    *save_dir = dir + QStringLiteral("/save/");
    *metadata = dir + QStringLiteral("/save.metadata");
    *extdata_dir = dir + QStringLiteral("/extdata/");
    return true;
}

void SaveLibrary::Played() {
    if (SaveSlot* s = FindMutable(active)) {
        s->last_played = QDateTime::currentDateTime();
        Write();
    }
}

void SaveLibrary::BackupSlot(const QString& id) const {
    const QString from = SlotDir(id);
    if (!QDir(from).exists() || QDir(from).isEmpty()) {
        return;
    }
    const QString backups = root + QStringLiteral("/_backups");
    QDir().mkpath(backups);
    QStringList mine = TownBackups(backups, id);
    if (!mine.isEmpty() && SameTree(from, backups + QLatin1Char('/') + mine.last())) {
        return; // (nothing changed since the newest backup: another copy would only push older ones out)
    }
    // Copied under a name of its own first, so a copy cut off half way never counts as a backup
    const QString name = Stamp(QStringLiteral("yyyyMMdd-hhmmss-zzz")) + QLatin1Char(' ') + QFileInfo(from).fileName();
    const QString partial = backups + QLatin1Char('/') + name + QStringLiteral(".partial");
    QDir(partial).removeRecursively();
    if (!CopyTree(from, partial) || !QDir().rename(partial, backups + QLatin1Char('/') + name)) {
        QDir(partial).removeRecursively();
        return; // (and nothing older is deleted)
    }
    // This town's newest KEEP_PER_TOWN, and its newest of each of the last KEEP_DAYS days; other towns' are not touched
    mine = TownBackups(backups, id);
    QSet<QString> keep;
    for (int i = std::max<int>(0, static_cast<int>(mine.size()) - KEEP_PER_TOWN); i < mine.size(); ++i) {
        keep.insert(mine[i]);
    }
    QSet<QString> days;
    for (int i = static_cast<int>(mine.size()) - 1; i >= 0 && days.size() < KEEP_DAYS; --i) {
        const QString day = mine[i].left(8);
        if (!days.contains(day)) {
            days.insert(day);
            keep.insert(mine[i]);
        }
    }
    for (const QString& old : mine) {
        if (!keep.contains(old)) {
            QDir(backups + QLatin1Char('/') + old).removeRecursively();
        }
    }
}

const SaveSlot* SaveLibrary::Find(const QString& id) const {
    const auto it = std::find_if(saves.begin(), saves.end(), [&](const SaveSlot& s) { return s.id == id; });
    return it == saves.end() ? nullptr : &*it;
}

SaveSlot* SaveLibrary::FindMutable(const QString& id) {
    return const_cast<SaveSlot*>(Find(id));
}

// A save's folder: its name and its id (when it was made), "Work save - 20261102-221418"; the id is the key.
QString SaveLibrary::FolderFor(const QString& name, const QString& id) const {
    return root + QLatin1Char('/') + SafeName(name) + QStringLiteral(" - ") + id;
}

QString SaveLibrary::SlotDir(const QString& id) const {
    const SaveSlot* s = Find(id);
    return s ? FolderFor(s->name, id) : root + QLatin1Char('/') + id;
}

QString SaveLibrary::NewId() const {
    QString base = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-hhmmss"));
    QString id = base;
    for (int k = 2; Find(id) || QDir(SlotDir(id)).exists(); ++k) {
        id = base + QStringLiteral("-%1").arg(k);
    }
    return id;
}

void SaveLibrary::Load() {
    // library.json, or (it is missing or damaged) the one an older version was writing when it stopped
    QJsonObject o;
    for (const QString& file : {QStringLiteral("/library.json"), QStringLiteral("/library.json.new")}) {
        QFile f(root + file);
        if (!f.open(QIODevice::ReadOnly)) {
            continue;
        }
        QJsonParseError error{};
        const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &error);
        if (error.error == QJsonParseError::NoError && doc.isObject()) {
            o = doc.object();
            break;
        }
    }
    active = o.value(QStringLiteral("active")).toString();
    for (const QJsonValue& v : o.value(QStringLiteral("saves")).toArray()) {
        const QJsonObject s = v.toObject();
        SaveSlot slot{s.value(QStringLiteral("id")).toString(), s.value(QStringLiteral("name")).toString(),
                      s.value(QStringLiteral("source")).toString(),
                      QDateTime::fromString(s.value(QStringLiteral("created")).toString(), Qt::ISODate),
                      QDateTime::fromString(s.value(QStringLiteral("last_played")).toString(), Qt::ISODate)};
        if (slot.id.isEmpty()) {
            continue;
        }
        const QString named = FolderFor(slot.name, slot.id), bare = root + QLatin1Char('/') + slot.id;
        if (!QDir(named).exists() && QDir(bare).exists()) {
            QDir().rename(bare, named); // folders used to be just the id
        }
        if (QDir(named).exists()) {
            saves.push_back(slot);
        }
    }
    if (!Find(active)) {
        active.clear();
    }
}

void SaveLibrary::Write() const {
    QJsonArray arr;
    for (const SaveSlot& s : saves) {
        arr.append(QJsonObject{{QStringLiteral("id"), s.id},
                               {QStringLiteral("name"), s.name},
                               {QStringLiteral("created"), s.created.toString(Qt::ISODate)},
                               {QStringLiteral("last_played"), s.last_played.toString(Qt::ISODate)}});
    }
    const QJsonObject o{{QStringLiteral("active"), active}, {QStringLiteral("saves"), arr}};
    // Replaced in one step, and only when the new file was written whole (2026-11-26: it was deleted first, then the
    // new one renamed in, unchecked; a full disk or a failed rename lost the list)
    QSaveFile f(root + QStringLiteral("/library.json"));
    if (f.open(QIODevice::WriteOnly) && f.write(QJsonDocument(o).toJson()) >= 0 && f.commit()) {
        QFile::remove(root + QStringLiteral("/library.json.new")); // (an older version's leftover)
    }
}

QString SaveLibrary::FindSaveFolder(const QString& path) {
    QFileInfo info(path);
    if (!info.exists()) {
        return {};
    }
    const QString start = info.isDir() ? info.absoluteFilePath() : info.absolutePath();
    // the best folder holding a save: the current game's file name over the old one, the game's own save folder
    // (title/00040000/00198e00/data/00000001) over copies next to it, then the shortest path
    QString best;
    int best_score = -1;
    auto consider = [&](const QString& dir) {
        const bool plus = QFileInfo::exists(dir + QStringLiteral("/garden_plus.dat"));
        if (!plus && !QFileInfo::exists(dir + QStringLiteral("/garden.dat"))) {
            return;
        }
        const int score = (plus ? 4 : 0) + (dir.contains(QStringLiteral("00198e00"), Qt::CaseInsensitive) ? 2 : 0) +
                          (QFileInfo(dir).fileName() == QStringLiteral("00000001") ? 1 : 0);
        if (score > best_score || (score == best_score && dir.size() < best.size())) {
            best = dir;
            best_score = score;
        }
    };
    consider(start);
    int seen = 0;
    QDirIterator it(start, QDir::Dirs | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext() && ++seen < 50000) {
        const QString d = it.next();
        if (QDir(start).relativeFilePath(d).count(QLatin1Char('/')) < 10) {
            consider(d);
        }
    }
    return best;
}

QString SaveLibrary::Import(const QString& path, const QString& name, QString* error) {
    const QString folder = FindSaveFolder(path);
    if (folder.isEmpty()) {
        *error = QStringLiteral("No New Leaf save there (looked for garden_plus.dat or garden.dat).");
        return {};
    }
    const QString id = NewId();
    const QString final_name = name.trimmed().isEmpty() ? QStringLiteral("Imported save") : name.trimmed();
    const QString dir = FolderFor(final_name, id);
    QDir().mkpath(dir + QStringLiteral("/save"));
    // the save folder's files (its subfolders are other copies, like 00000001_oldmoddev, or not the game's)
    for (const QFileInfo& e : QDir(folder).entryInfoList(QDir::Files | QDir::Hidden)) {
        if (!QFile::copy(e.filePath(), dir + QStringLiteral("/save/") + e.fileName())) {
            *error = QStringLiteral("Could not copy %1.").arg(e.fileName());
            QDir(dir).removeRecursively();
            return {};
        }
    }
    // in an emulator's SD card layout: the folder's format info, and the game's extdata
    if (QFileInfo::exists(folder + QStringLiteral(".metadata"))) {
        QFile::copy(folder + QStringLiteral(".metadata"), dir + QStringLiteral("/save.metadata"));
    }
    QDir card(folder);
    if (card.cd(QStringLiteral("../../../../..")) &&
        QFileInfo(card.filePath(QStringLiteral("extdata/00000000/0000198E"))).isDir()) {
        CopyTree(card.filePath(QStringLiteral("extdata/00000000/0000198E")), dir + QStringLiteral("/extdata"));
    }
    saves.push_back(SaveSlot{id, final_name, QString(), QDateTime::currentDateTime(), QDateTime()});
    Write();
    return id;
}

bool SaveLibrary::Activate(const QString& id, QString* error) {
    if (!Find(id)) {
        *error = QStringLiteral("That save is gone.");
        return false;
    }
    active = id; // the game reads and writes the active slot's folder itself (Os::Paths::SetSave)
    Write();
    return true;
}

bool SaveLibrary::Rename(const QString& id, const QString& name) {
    SaveSlot* s = FindMutable(id);
    if (!s || name.trimmed().isEmpty()) {
        return false;
    }
    const QString from = SlotDir(id), to = FolderFor(name.trimmed(), id);
    if (from != to && QDir(from).exists() && !QDir().rename(from, to)) {
        return false; // its folder is in use: the name stays
    }
    s->name = name.trimmed();
    Write();
    return true;
}

QString SaveLibrary::Duplicate(const QString& id, const QString& name, QString* error) {
    const SaveSlot* s = Find(id);
    if (!s) {
        *error = QStringLiteral("That save is gone.");
        return {};
    }
    const QString new_id = NewId();
    if (!CopyTree(SlotDir(id), FolderFor(name, new_id))) {
        QDir(FolderFor(name, new_id)).removeRecursively();
        *error = QStringLiteral("Could not copy the save.");
        return {};
    }
    saves.push_back(SaveSlot{new_id, name, s->source, QDateTime::currentDateTime(), QDateTime()});
    Write();
    return new_id;
}

bool SaveLibrary::Export(const QString& id, const QString& dest_dir, QString* error) {
    const SaveSlot* s = Find(id);
    if (!s) {
        *error = QStringLiteral("That save is gone.");
        return false;
    }
    QString out = QDir(dest_dir).filePath(SafeName(s->name));
    for (int k = 2; QFileInfo::exists(out); ++k) {
        out = QDir(dest_dir).filePath(SafeName(s->name) + QStringLiteral(" (%1)").arg(k));
    }
    if (!CopyTree(SlotDir(id) + QStringLiteral("/save"), out)) {
        *error = QStringLiteral("Could not write to %1.").arg(QDir::toNativeSeparators(out));
        return false;
    }
    return true;
}

bool SaveLibrary::Remove(const QString& id, QString* error) {
    if (id == active) {
        *error = QStringLiteral("This save is in use. Load another one first.");
        return false;
    }
    const auto it = std::find_if(saves.begin(), saves.end(), [&](const SaveSlot& s) { return s.id == id; });
    if (it == saves.end()) {
        return true;
    }
    QDir(SlotDir(id)).removeRecursively();
    saves.erase(it);
    Write();
    return true;
}

} // namespace ACNL
