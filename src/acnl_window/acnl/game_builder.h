// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#pragma once

#include <QDialog>
#include <QProcess>
#include <QString>

class QLabel;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;

namespace ACNL {

/// Before a game starts: the game's code is there (core/arm/recomp/recomp_game_host.h), and the mods' files that are
/// made from the player's own game file are made. If not, offers to make them with the builder next to the program
/// (builder/build_game.py and the Python and clang it comes with) and waits for it. False: the game can't start.
bool EnsureGameCode(QWidget* parent, const QString& game_file);

/// The builder at work: its steps and a progress bar (it prints "@progress <percent> <text>" lines)
class GameBuilderDialog : public QDialog {
public:
    GameBuilderDialog(QWidget* parent, const QString& program, const QStringList& args, const QString& title);

    QString Error() const {
        return error;
    }

protected:
    void reject() override;

private:
    void ReadOutput();
    void Finished(int code, QProcess::ExitStatus status);

    QProcess process;
    QLabel* step = nullptr;
    QProgressBar* bar = nullptr;
    QPlainTextEdit* log = nullptr;
    QPushButton* button = nullptr;
    QString pending, error;
    bool done = false;
};

} // namespace ACNL
