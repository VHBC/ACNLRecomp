// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#pragma once

#include <string>
#include <vector>
#include <QDialog>
#include <QList>
#include <QString>
#include <QStringList>

class QLabel;
class QListWidget;
class QPushButton;

namespace ACNL {

/// One mod: a folder in the game's "mods" folder, laid out as the emulator's own mod folder is (code.ips or
/// exefs/code.ips, exheader.bin, romfs/, romfs_ext/), with an optional mod.json {"name", "version", "author",
/// "description", "requires": ["other mod", ...]} for how it is shown and what it needs.
struct ModInfo {
    QString folder; ///< its folder's name: what it is known by
    QString name, version, author, description;
    QStringList needs; ///< mod.json "requires": mods it does nothing without (their folder or display name)
    bool enabled = true;
    bool has_code = false; ///< a code patch or its own exheader
    int files = 0;         ///< files under romfs/ and romfs_ext/
};

/// The mods installed next to the game (<install>/mods/<mod>/), which of them are on, and their load order: a mod
/// later in the list goes over an earlier one where both change the same file. Kept in <install>/mods/mods.json.
/// Without a "mods" folder next to the program (a development copy) there is nothing to manage and the emulator's
/// own folder (<user>/load/mods/<title>/) is used.
class ModManager {
public:
    explicit ModManager(const QString& mods_dir);

    bool Available() const;
    const QString& Dir() const {
        return dir;
    }
    /// Reads the folders and the saved order again (mods added or removed by hand show up)
    void Reload();
    const QList<ModInfo>& Mods() const {
        return mods;
    }
    int EnabledCount() const;
    void SetEnabled(int index, bool on);
    /// Moves a mod up (-1) or down (+1) in the load order; false at the list's end
    bool Move(int index, int delta);
    /// A mod from a folder or a .zip (its files at the top, or inside one folder in it). `replace`: one of the same
    /// name is replaced. The new mod's folder name in *added. False with *exists set when it is there and `replace`
    /// is off.
    bool Add(const QString& source, bool replace, QString* added, bool* exists, QString* error);
    bool Remove(int index, QString* error);

    /// The enabled mods' folders, in load order, each with a trailing separator: for Os::Paths::SetMods
    std::vector<std::string> ActiveDirs() const;
    /// The file `relative` (to a mod's folder) as the game gets it: the last enabled mod's that has it; empty: none
    QString Find(const QString& relative) const;
    /// For the mod at `index`: the other enabled mods that change files it changes too, as "name (N files)"
    QStringList Shared(int index) const;
    /// The mod a "requires" entry names (by folder or display name, any case), or -1 when it is not installed
    int IndexOf(const QString& name) const;
    /// What the mod at `index` needs that is not installed or not on (its "requires" entries, as written)
    QStringList Missing(int index) const;
    /// The enabled mods that need the mod at `index`, by display name
    QStringList NeededBy(int index) const;

private:
    void Save() const;
    QStringList Files(const QString& folder) const;

    QString dir;
    QList<ModInfo> mods;
};

/// The launcher's "Mods" window
class ModManagerDialog : public QDialog {
    Q_OBJECT

public:
    ModManagerDialog(ModManager& manager, const QString& style, QWidget* parent);

private:
    void Fill(const QString& select);
    void ShowDetails();
    void AddFrom(const QString& source);
    int Current() const;

    ModManager& manager;
    QListWidget* list;
    QLabel* details;
    QPushButton* up;
    QPushButton* down;
    QPushButton* remove;
    bool filling = false;
};

} // namespace ACNL
