// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QSaveFile>
#include <QSet>
#include <QTemporaryDir>
#include <QColor>
#include <QUrl>
#include <QVBoxLayout>
#include "acnl_window/acnl/mod_manager.h"
#include "core/arm/recomp/os/os_paths.h"

namespace ACNL {

namespace {

constexpr char STATE_FILE[] = "mods.json";
constexpr char INFO_FILE[] = "mod.json";

/// What makes a folder a mod: any of the things the emulator loads from one (textures/: a texture pack, core.cpp)
bool LooksLikeMod(const QString& folder) {
    for (const char* part : {"romfs", "romfs_ext", "exefs", "code.ips", "code.bps", "exheader.bin", "textures"}) {
        if (QFileInfo::exists(folder + QLatin1Char('/') + QLatin1String(part))) {
            return true;
        }
    }
    for (const auto& [asset_folder, at] : Os::Paths::AssetFolders()) { // Furniture/, Clothing/, ...
        if (QFileInfo(folder + QLatin1Char('/') + QString::fromStdString(asset_folder)).isDir()) {
            return true;
        }
    }
    return false;
}

/// The mod's own folder in something picked or unpacked: that folder itself, or the one folder inside it
QString ModRoot(const QString& folder) {
    if (LooksLikeMod(folder)) {
        return folder;
    }
    const QStringList inside = QDir(folder).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    if (inside.size() == 1 && LooksLikeMod(folder + QLatin1Char('/') + inside.first())) {
        return folder + QLatin1Char('/') + inside.first();
    }
    return {};
}

bool CopyFolder(const QString& from, const QString& to) {
    if (!QDir().mkpath(to)) {
        return false;
    }
    QDirIterator it(from, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden, QDirIterator::Subdirectories);
    const QDir base(from);
    while (it.hasNext()) {
        it.next();
        const QString target = to + QLatin1Char('/') + base.relativeFilePath(it.filePath());
        if (it.fileInfo().isDir()) {
            if (!QDir().mkpath(target)) {
                return false;
            }
        } else if (!QDir().mkpath(QFileInfo(target).absolutePath()) || !QFile::copy(it.filePath(), target)) {
            return false;
        }
    }
    return true;
}

/// A folder name that is safe on disk, from a mod's or a file's name
QString FolderName(QString name) {
    for (QChar& c : name) {
        if (QStringLiteral("<>:\"/\\|?*").contains(c) || c.unicode() < 0x20) {
            c = QLatin1Char('_');
        }
    }
    name = name.trimmed();
    while (name.endsWith(QLatin1Char('.'))) {
        name.chop(1);
    }
    return name.isEmpty() ? QStringLiteral("Mod") : name;
}

} // namespace

ModManager::ModManager(const QString& mods_dir) : dir(mods_dir) {
    Reload();
}

bool ModManager::Available() const {
    return QFileInfo(dir).isDir();
}

QStringList ModManager::Files(const QString& folder) const {
    QStringList out;
    for (const char* part : {"romfs", "romfs_ext"}) {
        const QString root = dir + QLatin1Char('/') + folder + QLatin1Char('/') + QLatin1String(part);
        QDirIterator it(root, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
        const QDir base(root);
        while (it.hasNext()) {
            it.next();
            out << base.relativeFilePath(it.filePath()).toLower();
        }
    }
    // its simple asset folders, as the game files they are read as
    for (const auto& [asset_folder, at] : Os::Paths::AssetFolders()) {
        const QString root = dir + QLatin1Char('/') + folder + QLatin1Char('/') + QString::fromStdString(asset_folder);
        QDirIterator it(root, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
        const QDir base(root);
        while (it.hasNext()) {
            it.next();
            out << (QString::fromStdString(at).mid(1) + base.relativeFilePath(it.filePath())).toLower();
        }
    }
    return out;
}

void ModManager::Reload() {
    mods.clear();
    if (!Available()) {
        return;
    }
    QStringList order;
    QSet<QString> disabled;
    QFile state(dir + QLatin1Char('/') + QLatin1String(STATE_FILE));
    if (state.open(QIODevice::ReadOnly)) {
        const QJsonObject o = QJsonDocument::fromJson(state.readAll()).object();
        for (const QJsonValue& v : o.value(QStringLiteral("order")).toArray()) {
            order << v.toString();
        }
        for (const QJsonValue& v : o.value(QStringLiteral("disabled")).toArray()) {
            disabled.insert(v.toString());
        }
    }
    QStringList folders;
    for (const QString& f : QDir(dir).entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::IgnoreCase)) {
        if (f.endsWith(QStringLiteral(".partial"), Qt::CaseInsensitive)) {
            continue; // (a mod being copied in by Add)
        }
        if (LooksLikeMod(dir + QLatin1Char('/') + f)) {
            folders << f;
        }
    }
    // the saved order first, then mods new since (at the end: they go over the others)
    QStringList sorted;
    for (const QString& f : order) {
        if (folders.contains(f) && !sorted.contains(f)) {
            sorted << f;
        }
    }
    for (const QString& f : folders) {
        if (!sorted.contains(f)) {
            sorted << f;
        }
    }
    for (const QString& f : sorted) {
        ModInfo m;
        m.folder = f;
        m.name = f;
        m.enabled = !disabled.contains(f);
        const QString root = dir + QLatin1Char('/') + f + QLatin1Char('/');
        QFile info(root + QLatin1String(INFO_FILE));
        if (info.open(QIODevice::ReadOnly)) {
            const QJsonObject o = QJsonDocument::fromJson(info.readAll()).object();
            const QString name = o.value(QStringLiteral("name")).toString().trimmed();
            if (!name.isEmpty()) {
                m.name = name;
            }
            m.version = o.value(QStringLiteral("version")).toString().trimmed();
            m.author = o.value(QStringLiteral("author")).toString().trimmed();
            m.description = o.value(QStringLiteral("description")).toString().trimmed();
            for (const QJsonValue& r : o.value(QStringLiteral("requires")).toArray()) {
                const QString need = r.toString().trimmed();
                if (!need.isEmpty()) {
                    m.needs << need;
                }
            }
        }
        for (const char* code : {"code.ips", "code.bps", "exefs/code.ips", "exefs/code.bps", "exheader.bin"}) {
            m.has_code = m.has_code || QFileInfo::exists(root + QLatin1String(code));
        }
        m.files = static_cast<int>(Files(f).size());
        mods << m;
    }
}

void ModManager::Save() const {
    QJsonArray order, disabled;
    for (const ModInfo& m : mods) {
        order << m.folder;
        if (!m.enabled) {
            disabled << m.folder;
        }
    }
    QJsonObject o;
    o.insert(QStringLiteral("order"), order);
    o.insert(QStringLiteral("disabled"), disabled);
    // replaced in one step, whole (a cut-off write used to leave a broken file: every mod on, in name order)
    QSaveFile state(dir + QLatin1Char('/') + QLatin1String(STATE_FILE));
    if (state.open(QIODevice::WriteOnly)) {
        state.write(QJsonDocument(o).toJson());
        state.commit();
    }
}

int ModManager::EnabledCount() const {
    int n = 0;
    for (const ModInfo& m : mods) {
        n += m.enabled ? 1 : 0;
    }
    return n;
}

void ModManager::SetEnabled(int index, bool on) {
    if (index >= 0 && index < mods.size() && mods[index].enabled != on) {
        mods[index].enabled = on;
        Save();
    }
}

int ModManager::IndexOf(const QString& name) const {
    for (int i = 0; i < mods.size(); i++) {
        if (mods[i].folder.compare(name, Qt::CaseInsensitive) == 0 ||
            mods[i].name.compare(name, Qt::CaseInsensitive) == 0) {
            return i;
        }
    }
    return -1;
}

QStringList ModManager::Missing(int index) const {
    QStringList out;
    if (index < 0 || index >= mods.size()) {
        return out;
    }
    for (const QString& need : mods[index].needs) {
        const int k = IndexOf(need);
        if (k < 0 || !mods[k].enabled) {
            out << need;
        }
    }
    return out;
}

QStringList ModManager::NeededBy(int index) const {
    QStringList out;
    if (index < 0 || index >= mods.size()) {
        return out;
    }
    for (int i = 0; i < mods.size(); i++) {
        if (i == index || !mods[i].enabled) {
            continue;
        }
        for (const QString& need : mods[i].needs) {
            if (IndexOf(need) == index) {
                out << mods[i].name;
                break;
            }
        }
    }
    return out;
}

bool ModManager::Move(int index, int delta) {
    const int to = index + delta;
    if (index < 0 || index >= mods.size() || to < 0 || to >= mods.size()) {
        return false;
    }
    mods.swapItemsAt(index, to);
    Save();
    return true;
}

bool ModManager::Add(const QString& source, bool replace, QString* added, bool* exists, QString* error) {
    *exists = false;
    if (!Available()) {
        *error = QStringLiteral("There is no mods folder next to the game.");
        return false;
    }
    const QFileInfo src(source);
    QTemporaryDir unpacked;
    QString root;
    if (src.isDir()) {
        root = ModRoot(src.absoluteFilePath());
    } else {
        // Windows' own tar reads .zip files
        if (!unpacked.isValid() ||
            QProcess::execute(QStringLiteral("tar"), {QStringLiteral("-xf"), src.absoluteFilePath(), QStringLiteral("-C"),
                                                      unpacked.path()}) != 0) {
            *error = QStringLiteral("Could not unpack %1.").arg(src.fileName());
            return false;
        }
        root = ModRoot(unpacked.path());
    }
    if (root.isEmpty()) {
        *error = QStringLiteral("That is not a mod: it has no romfs, exefs, textures or asset folder (Furniture, Clothing, Villagers, "
                                "Animations) and no code.ips, at its top or "
                                "inside the one folder in it.");
        return false;
    }
    // named after what was picked (a mod unpacked from "Nice mod.zip" is "Nice mod"), unless it is the zip's one folder
    QString name = src.isDir() ? QFileInfo(root).fileName() : src.completeBaseName();
    if (!src.isDir() && root != unpacked.path()) {
        name = QFileInfo(root).fileName();
    }
    name = FolderName(name);
    const QString target = dir + QLatin1Char('/') + name;
    if (QDir(root).canonicalPath() == QDir(target).canonicalPath()) {
        *error = QStringLiteral("That folder is already in the mods folder.");
        return false;
    }
    if (QFileInfo::exists(target) && !replace) {
        *exists = true;
        *added = name;
        return false;
    }
    // Copied beside the installed one first; only then does the old one go, to the Recycle Bin (2026-11-26: it was
    // deleted for good before the copy, so a failed copy left neither, and a mod folder may hold the user's own work)
    const QString partial = target + QStringLiteral(".partial");
    QDir(partial).removeRecursively();
    if (!CopyFolder(root, partial)) {
        QDir(partial).removeRecursively();
        *error = QStringLiteral("Could not copy the mod into the mods folder. Nothing was changed.");
        return false;
    }
    if (QFileInfo::exists(target) && !QFile::moveToTrash(target)) {
        QDir(partial).removeRecursively();
        *error = QStringLiteral("Could not move the old \"%1\" to the Recycle Bin (is a file in it open?). Nothing was "
                                "changed.")
                     .arg(name);
        return false;
    }
    if (!QDir().rename(partial, target)) {
        *error = QStringLiteral("Could not put the new \"%1\" in place: it is in \"%2\", the old one in the Recycle Bin.")
                     .arg(name, QDir::toNativeSeparators(partial));
        Reload();
        return false;
    }
    *added = name;
    Reload();
    Save();
    return true;
}

bool ModManager::Remove(int index, QString* error) {
    if (index < 0 || index >= mods.size()) {
        return false;
    }
    const QString target = dir + QLatin1Char('/') + mods[index].folder;
    // (to the Recycle Bin only, as the dialog says: never deleted for good behind the user's back)
    if (!QFile::moveToTrash(target)) {
        *error = QStringLiteral("Could not move \"%1\" to the Recycle Bin (is a file in it open?). It is still there.")
                     .arg(mods[index].name);
        Reload();
        return false;
    }
    Reload();
    Save();
    return true;
}

std::vector<std::string> ModManager::ActiveDirs() const {
    std::vector<std::string> out;
    for (const ModInfo& m : mods) {
        if (m.enabled) {
            out.push_back(QString(dir + QLatin1Char('/') + m.folder + QLatin1Char('/')).toStdString());
        }
    }
    return out;
}

QString ModManager::Find(const QString& relative) const {
    for (auto it = mods.crbegin(); it != mods.crend(); ++it) {
        const QString path = dir + QLatin1Char('/') + it->folder + QLatin1Char('/') + relative;
        if (it->enabled && QFileInfo::exists(path)) {
            return path;
        }
    }
    return {};
}

QStringList ModManager::Shared(int index) const {
    QStringList out;
    if (index < 0 || index >= mods.size() || !mods[index].enabled) {
        return out;
    }
    const QStringList own_list = Files(mods[index].folder);
    const QSet<QString> own(own_list.begin(), own_list.end());
    for (int i = 0; i < mods.size(); i++) {
        if (i == index || !mods[i].enabled) {
            continue;
        }
        int n = 0;
        for (const QString& f : Files(mods[i].folder)) {
            n += own.contains(f) ? 1 : 0;
        }
        if (n) {
            out << QStringLiteral("%1 (%2 file%3, %4 wins)")
                       .arg(mods[i].name)
                       .arg(n)
                       .arg(n == 1 ? QString() : QStringLiteral("s"),
                            i > index ? mods[i].name : mods[index].name);
        }
    }
    return out;
}

// ---- the window

ModManagerDialog::ModManagerDialog(ModManager& manager_, const QString& style, QWidget* parent)
    : QDialog(parent), manager(manager_) {
    setWindowTitle(QStringLiteral("Mods"));
    setObjectName(QStringLiteral("AcnlLauncher"));
    setAttribute(Qt::WA_StyledBackground, true);
    setStyleSheet(style);
    setMinimumSize(620, 520);

    auto* title = new QLabel(QStringLiteral("Mods"));
    title->setObjectName(QStringLiteral("CardTitle"));
    auto* hint = new QLabel(QStringLiteral(
        "Tick the mods to play with. They load from top to bottom: where two mods change the same file, the lower "
        "one wins. Changes apply the next time you press Play."));
    hint->setObjectName(QStringLiteral("Small"));
    hint->setWordWrap(true);
    list = new QListWidget;
    list->setSelectionMode(QAbstractItemView::SingleSelection);
    details = new QLabel;
    details->setObjectName(QStringLiteral("Small"));
    details->setWordWrap(true);
    details->setTextFormat(Qt::RichText);
    details->setMinimumHeight(86);
    details->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    up = new QPushButton(QStringLiteral("Move up"));
    down = new QPushButton(QStringLiteral("Move down"));
    remove = new QPushButton(QStringLiteral("Remove"));
    auto* add_folder = new QPushButton(QStringLiteral("Add from a folder…"));
    auto* add_zip = new QPushButton(QStringLiteral("Add from a .zip…"));
    auto* open = new QPushButton(QStringLiteral("Open the mods folder"));
    auto* close = new QPushButton(QStringLiteral("Done"));

    auto* side = new QVBoxLayout;
    side->addWidget(up);
    side->addWidget(down);
    side->addSpacing(12);
    side->addWidget(remove);
    side->addStretch();
    auto* middle = new QHBoxLayout;
    middle->addWidget(list, 1);
    middle->addLayout(side);
    auto* bottom = new QHBoxLayout;
    bottom->addWidget(add_folder);
    bottom->addWidget(add_zip);
    bottom->addWidget(open);
    bottom->addStretch();
    bottom->addWidget(close);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(24, 20, 24, 20);
    layout->addWidget(title);
    layout->addWidget(hint);
    layout->addSpacing(6);
    layout->addLayout(middle, 1);
    layout->addWidget(details);
    layout->addSpacing(6);
    layout->addLayout(bottom);

    connect(list, &QListWidget::itemSelectionChanged, this, &ModManagerDialog::ShowDetails);
    connect(list, &QListWidget::itemChanged, this, [this](QListWidgetItem* item) {
        if (filling) {
            return;
        }
        const int i = list->row(item);
        const bool on = item->checkState() == Qt::Checked;
        const QString folder = manager.Mods()[i].folder;
        manager.SetEnabled(i, on);
        if (on) { // what it needs: offered to be switched on with it
            QStringList off;
            for (const QString& need : manager.Mods()[i].needs) {
                const int k = manager.IndexOf(need);
                if (k >= 0 && !manager.Mods()[k].enabled) {
                    off << manager.Mods()[k].name;
                }
            }
            if (!off.isEmpty() &&
                QMessageBox::question(this, QStringLiteral("Mods"),
                                      QStringLiteral("\"%1\" needs %2, which is off. Turn %3 on too?")
                                          .arg(manager.Mods()[i].name, off.join(QStringLiteral(", ")),
                                               off.size() == 1 ? QStringLiteral("it") : QStringLiteral("them"))) ==
                    QMessageBox::Yes) {
                for (const QString& need : manager.Mods()[i].needs) {
                    manager.SetEnabled(manager.IndexOf(need), true);
                }
            }
        } else { // the mods that need it: told they stop working
            const QStringList needed_by = manager.NeededBy(i);
            if (!needed_by.isEmpty() &&
                QMessageBox::question(this, QStringLiteral("Mods"),
                                      QStringLiteral("%1 need%2 \"%3\" and will do nothing without it. Turn it off "
                                                     "anyway?")
                                          .arg(needed_by.join(QStringLiteral(", ")),
                                               needed_by.size() == 1 ? QStringLiteral("s") : QString(),
                                               manager.Mods()[i].name)) != QMessageBox::Yes) {
                manager.SetEnabled(i, true);
            }
        }
        Fill(folder);
    });
    const auto move = [this](int delta) {
        const int i = Current();
        if (i >= 0 && manager.Move(i, delta)) {
            Fill(manager.Mods()[i + delta].folder);
        }
    };
    connect(up, &QPushButton::clicked, this, [move] { move(-1); });
    connect(down, &QPushButton::clicked, this, [move] { move(1); });
    connect(remove, &QPushButton::clicked, this, [this] {
        const int i = Current();
        if (i < 0) {
            return;
        }
        if (QMessageBox::question(this, QStringLiteral("Remove a mod"),
                                  QStringLiteral("Remove \"%1\"? Its folder goes to the Recycle Bin.")
                                      .arg(manager.Mods()[i].name)) != QMessageBox::Yes) {
            return;
        }
        QString error;
        if (!manager.Remove(i, &error)) {
            QMessageBox::warning(this, QStringLiteral("Remove a mod"), error);
        }
        Fill(QString());
    });
    connect(add_folder, &QPushButton::clicked, this, [this] {
        const QString folder = QFileDialog::getExistingDirectory(this, QStringLiteral("Choose the mod's folder"));
        if (!folder.isEmpty()) {
            AddFrom(folder);
        }
    });
    connect(add_zip, &QPushButton::clicked, this, [this] {
        const QString file = QFileDialog::getOpenFileName(this, QStringLiteral("Choose the mod's .zip"), QString(),
                                                          QStringLiteral("Zip files (*.zip);;All files (*)"));
        if (!file.isEmpty()) {
            AddFrom(file);
        }
    });
    connect(open, &QPushButton::clicked, this,
            [this] { QDesktopServices::openUrl(QUrl::fromLocalFile(manager.Dir())); });
    connect(close, &QPushButton::clicked, this, &QDialog::accept);

    manager.Reload();
    Fill(QString());
}

int ModManagerDialog::Current() const {
    const auto items = list->selectedItems();
    return items.isEmpty() ? -1 : list->row(items.first());
}

void ModManagerDialog::Fill(const QString& select) {
    filling = true;
    list->clear();
    for (const ModInfo& m : manager.Mods()) {
        QStringList what;
        if (m.files) {
            what << QStringLiteral("%1 file%2").arg(m.files).arg(m.files == 1 ? QString() : QStringLiteral("s"));
        }
        if (m.has_code) {
            what << QStringLiteral("code");
        }
        const int index = static_cast<int>(list->count());
        const QStringList missing = manager.Missing(index);
        if (!m.needs.isEmpty()) {
            what << (missing.isEmpty() || !m.enabled
                         ? QStringLiteral("needs %1").arg(m.needs.join(QStringLiteral(", ")))
                         : QStringLiteral("⚠ needs %1").arg(missing.join(QStringLiteral(", "))));
        }
        auto* item = new QListWidgetItem(
            QStringLiteral("%1%2\n%3")
                .arg(m.name, m.version.isEmpty() ? QString() : QStringLiteral("   ") + m.version,
                     what.isEmpty() ? QStringLiteral("empty") : what.join(QStringLiteral("  ·  "))));
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(m.enabled ? Qt::Checked : Qt::Unchecked);
        if (m.enabled && !missing.isEmpty()) {
            item->setForeground(QColor(0xd0, 0x40, 0x30));
        }
        list->addItem(item);
        if (m.folder == select) {
            item->setSelected(true);
        }
    }
    if (list->selectedItems().isEmpty() && list->count()) {
        list->item(0)->setSelected(true);
    }
    filling = false;
    ShowDetails();
}

void ModManagerDialog::ShowDetails() {
    const int i = Current();
    up->setEnabled(i > 0);
    down->setEnabled(i >= 0 && i < manager.Mods().size() - 1);
    remove->setEnabled(i >= 0);
    if (i < 0) {
        details->setText(manager.Mods().isEmpty()
                             ? QStringLiteral("No mods yet. Add one from a folder or a .zip, or put its folder into "
                                              "the mods folder yourself.")
                             : QString());
        return;
    }
    const ModInfo& m = manager.Mods()[i];
    QStringList lines;
    if (!m.author.isEmpty()) {
        lines << QStringLiteral("By %1").arg(m.author.toHtmlEscaped());
    }
    if (!m.description.isEmpty()) {
        lines << m.description.toHtmlEscaped();
    }
    for (const QString& need : m.needs) {
        const int k = manager.IndexOf(need);
        const QString status = k < 0 ? QStringLiteral("<b>not installed</b>: this mod does nothing without it")
                               : !manager.Mods()[k].enabled
                                   ? QStringLiteral("<b>off</b>: turn it on, or this mod does nothing")
                                   : QStringLiteral("installed and on");
        lines << QStringLiteral("Needs %1 (%2)").arg(need.toHtmlEscaped(), status);
    }
    const QStringList needed_by = manager.NeededBy(i);
    if (!needed_by.isEmpty()) {
        lines << QStringLiteral("Needed by: %1").arg(needed_by.join(QStringLiteral(", ")).toHtmlEscaped());
    }
    if (m.has_code) {
        lines << QStringLiteral("Changes the game's code. This game was recompiled with one set of code changes; "
                                "what another mod changes runs through the slower emulator instead.");
    }
    const QStringList shared = manager.Shared(i);
    if (!shared.isEmpty()) {
        lines << QStringLiteral("Changes files that these do too: %1").arg(shared.join(QStringLiteral("; ")).toHtmlEscaped());
    }
    lines << QStringLiteral("Folder: %1").arg(m.folder.toHtmlEscaped());
    details->setText(lines.join(QStringLiteral("<br>")));
}

void ModManagerDialog::AddFrom(const QString& source) {
    QString added, error;
    bool exists = false;
    bool ok = manager.Add(source, false, &added, &exists, &error);
    if (!ok && exists) {
        if (QMessageBox::question(this, QStringLiteral("Add a mod"),
                                  QStringLiteral("\"%1\" is already installed. Replace it?").arg(added)) !=
            QMessageBox::Yes) {
            return;
        }
        ok = manager.Add(source, true, &added, &exists, &error);
    }
    if (!ok) {
        QMessageBox::warning(this, QStringLiteral("Add a mod"), error);
    }
    Fill(added);
}

} // namespace ACNL
