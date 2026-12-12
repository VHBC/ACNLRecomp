// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#pragma once

#include <vector>
#include <QDateTime>
#include <QString>

namespace ACNL {

struct SaveSlot {
    QString id;
    QString name;
    QString source; ///< where it was imported from (shown, never touched again)
    QDateTime created;
    QDateTime last_played;
};

/// The launcher's saves: any number of complete New Leaf saves (the game's save folder with the mod's files, and its
/// extdata) kept in <user>/acnl_saves/<id>/. One is in use: its files are the emulated SD card's save folder (the
/// "live" save), which the game reads and writes. Switching stores the live save back into its slot first, then
/// puts the chosen one in place. The live save is backed up before anything overwrites it.
class SaveLibrary {
public:
    /// sdmc_dir: the emulator's SD card folder
    SaveLibrary(const QString& user_dir, const QString& sdmc_dir);

    const std::vector<SaveSlot>& Slots() const {
        return saves;
    }
    const SaveSlot* Find(const QString& id) const;
    QString ActiveId() const {
        return active;
    }

    /// The folder (picked by the user) that holds a save: garden_plus.dat (or an old garden.dat) in it or below it
    /// (an emulator's user folder, an SD card dump, a Checkpoint/JKSM backup). Empty if there is none.
    static QString FindSaveFolder(const QString& path);

    /// Copies the save found at path into a new slot. Returns its id, or empty with *error set.
    QString Import(const QString& path, const QString& name, QString* error);
    /// Makes slot id the save the game uses. Never while the game runs.
    bool Activate(const QString& id, QString* error);
    /// Before the game starts: the active slot (a new empty one if there is none) is backed up, and its folders are
    /// what the game is to use (Os::Paths::SetSave: save data with a trailing '/', its format file,
    /// extdata with a trailing '/').
    bool PrepareForPlay(QString* save_dir, QString* metadata, QString* extdata_dir);
    /// The active slot's folders (as PrepareForPlay gives them), without preparing anything; false: no active slot.
    bool ActivePaths(QString* save_dir, QString* metadata, QString* extdata_dir) const;
    /// The game stopped: the active slot was played.
    void Played();
    bool Rename(const QString& id, const QString& name);
    QString Duplicate(const QString& id, const QString& name, QString* error);
    bool Export(const QString& id, const QString& dest_dir, QString* error);
    bool Remove(const QString& id, QString* error);

    QString LiveSaveDir() const {
        return live_data;
    }
    /// A slot's own folder (<user>/acnl_saves/<name - id>): the villager chats live in its ai_chat/
    QString TownDir(const QString& id) const {
        return SlotDir(id);
    }

private:
    void Load();
    void Write() const;
    QString SlotDir(const QString& id) const;
    QString FolderFor(const QString& name, const QString& id) const;
    QString NewId() const;
    /// The slot's folder copied into _backups (when it changed since its newest backup); old ones of that slot pruned
    void BackupSlot(const QString& id) const;
    /// A save on the emulated SD card: into a new slot of its own, then off the SD card.
    void ImportLive();
    /// Slot folders library.json does not list: listed.
    void AdoptFolders();
    /// No slot in use while there are some: the one played last.
    void PickActive();
    SaveSlot* FindMutable(const QString& id);

    QString root;      ///< <user>/acnl_saves
    QString live_data; ///< .../title/00040000/00198e00/data/00000001
    QString live_meta; ///< .../title/00040000/00198e00/data/00000001.metadata
    QString live_ext;  ///< .../extdata/00000000/0000198E
    std::vector<SaveSlot> saves;
    QString active;
};

} // namespace ACNL
