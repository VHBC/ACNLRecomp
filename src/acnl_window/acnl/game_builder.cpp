// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QThread>
#include <QVBoxLayout>
#include "acnl_window/acnl/game_builder.h"
#include "common/file_util.h"
#include "common/logging/log.h"
#include "core/arm/recomp/recomp_game_host.h"

namespace ACNL {

namespace {

QString BuilderDir() {
    return QCoreApplication::applicationDirPath() + QStringLiteral("/builder");
}

QString ModsDir() {
    return QCoreApplication::applicationDirPath() + QStringLiteral("/mods");
}

/// Mods with files to make from the game file (mods/<mod>/patches/) that are not made yet (no patches.done that
/// says they were made from these patches)
bool ModsNeedFiles() {
    const QDir mods(ModsDir());
    for (const QString& mod : mods.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        const QString dir = mods.filePath(mod);
        if (!QFileInfo::exists(dir + QStringLiteral("/patches/patches.json"))) {
            continue;
        }
        const QFileInfo list(dir + QStringLiteral("/patches/patches.json"));
        const QFileInfo done(dir + QStringLiteral("/patches.done"));
        if (!done.exists() || done.lastModified() < list.lastModified()) {
            return true;
        }
    }
    return false;
}

} // namespace

bool EnsureGameCode(QWidget* parent, const QString& game_file) {
    std::string why;
    const Core::RecompGameState state = Core::RecompGameLoad(&why);
    const bool need_code = state != Core::RecompGameState::Ready;
    const bool need_mods = ModsNeedFiles();
    if (!need_code && !need_mods) {
        return true;
    }
    const QString title = QStringLiteral("Animal Crossing: New Leaf");
    const QString python = BuilderDir() + QStringLiteral("/python/python.exe");
    const QString script = BuilderDir() + QStringLiteral("/build_game.py");
    if (!QFileInfo::exists(python) || !QFileInfo::exists(script)) {
        if (need_code) {
            QMessageBox::critical(parent, title,
                                  QString::fromStdString(why) +
                                      QStringLiteral("\n\nThe builder that makes it (the \"builder\" folder next to "
                                                     "ACNL.exe) is missing. Unpack the program again."));
            return false;
        }
        return true; // (a development copy: its mods are made by hand)
    }
    if (need_code) {
        const QString what = state == Core::RecompGameState::Outdated
                                 ? QStringLiteral("This version of the program needs the game's code made again "
                                                  "from your game file.")
                                 : QStringLiteral("Before the first start, the game's code is made from your game "
                                                  "file (it can't come with the program).");
        const auto answer = QMessageBox::question(
            parent, title,
            what + QStringLiteral("\n\nThis takes about 5 to 20 minutes, once, and uses all of the computer's "
                                  "cores. Make it now?\n\nGame file: %1")
                       .arg(QDir::toNativeSeparators(game_file)));
        if (answer != QMessageBox::Yes) {
            return false;
        }
        Core::RecompGameUnload(); // (an old library is let go of, so the new one can take its place)
    }
    const QString out = QFileInfo(QString::fromStdString(Core::RecompGameLibraryPath())).absolutePath();
    QStringList args{QStringLiteral("-I"),
                     QStringLiteral("-X"),
                     QStringLiteral("utf8"),
                     script,
                     QStringLiteral("--game"),
                     game_file,
                     QStringLiteral("--out"),
                     out,
                     QStringLiteral("--mods"),
                     ModsDir(),
                     QStringLiteral("--stamp"),
                     QString::fromStdString(Core::RecompGameStamp()),
                     QStringLiteral("--jobs"),
                     QString::number(std::max(1, QThread::idealThreadCount()))};
    if (!need_code) {
        args << QStringLiteral("--mods-only");
    }
    GameBuilderDialog dialog(parent, python, args,
                             need_code ? QStringLiteral("Making the game's code")
                                       : QStringLiteral("Making the mods' files"));
    if (dialog.exec() != QDialog::Accepted) {
        return false;
    }
    if (need_code) {
        why.clear();
        if (Core::RecompGameLoad(&why) != Core::RecompGameState::Ready) {
            QMessageBox::critical(parent, title,
                                  QStringLiteral("The game's code was made but does not load:\n") +
                                      QString::fromStdString(why));
            return false;
        }
    }
    return true;
}

GameBuilderDialog::GameBuilderDialog(QWidget* parent, const QString& program, const QStringList& args,
                                     const QString& title)
    : QDialog(parent) {
    setWindowTitle(title);
    setMinimumWidth(560);
    auto* layout = new QVBoxLayout(this);
    step = new QLabel(QStringLiteral("Starting..."), this);
    step->setWordWrap(true);
    bar = new QProgressBar(this);
    bar->setRange(0, 1000);
    log = new QPlainTextEdit(this);
    log->setReadOnly(true);
    log->setMaximumBlockCount(400);
    log->setMinimumHeight(140);
    button = new QPushButton(QStringLiteral("Cancel"), this);
    layout->addWidget(step);
    layout->addWidget(bar);
    layout->addWidget(log);
    layout->addWidget(button, 0, Qt::AlignRight);
    connect(button, &QPushButton::clicked, this, &GameBuilderDialog::reject);

    process.setProcessChannelMode(QProcess::MergedChannels);
    connect(&process, &QProcess::readyRead, this, &GameBuilderDialog::ReadOutput);
    connect(&process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            &GameBuilderDialog::Finished);
    connect(&process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) {
            error = QStringLiteral("The builder does not start: ") + process.errorString();
            Finished(-1, QProcess::CrashExit);
        }
    });
    LOG_INFO(Frontend, "ACNL builder: {} {}", program.toStdString(), args.join(QChar::fromLatin1(' ')).toStdString());
    process.start(program, args);
}

void GameBuilderDialog::ReadOutput() {
    pending += QString::fromUtf8(process.readAll());
    int nl;
    while ((nl = pending.indexOf(QChar::fromLatin1('\n'))) >= 0) {
        const QString line = pending.left(nl).trimmed();
        pending.remove(0, nl + 1);
        if (line.startsWith(QStringLiteral("@progress "))) {
            const QString rest = line.mid(10);
            const int sp = rest.indexOf(QChar::fromLatin1(' '));
            bar->setValue(static_cast<int>(rest.left(sp).toDouble() * 10));
            if (sp > 0) {
                step->setText(rest.mid(sp + 1));
            }
        } else if (line.startsWith(QStringLiteral("@error "))) {
            error = line.mid(7);
        } else if (!line.isEmpty()) {
            log->appendPlainText(line);
        }
    }
}

void GameBuilderDialog::Finished(int code, QProcess::ExitStatus status) {
    if (done) {
        return;
    }
    done = true;
    ReadOutput();
    if (code == 0 && status == QProcess::NormalExit) {
        LOG_INFO(Frontend, "ACNL builder: done");
        accept();
        return;
    }
    if (error.isEmpty()) {
        error = QStringLiteral("The builder stopped (code %1). What it wrote is above.").arg(code);
    }
    LOG_ERROR(Frontend, "ACNL builder: {}", error.toStdString());
    step->setText(error);
    bar->setValue(0);
    button->setText(QStringLiteral("Close"));
    disconnect(button, nullptr, nullptr, nullptr);
    connect(button, &QPushButton::clicked, this, [this] { QDialog::reject(); });
}

void GameBuilderDialog::reject() {
    if (!done && process.state() != QProcess::NotRunning) {
        if (QMessageBox::question(this, windowTitle(), QStringLiteral("Stop making it? It starts over next time.")) !=
            QMessageBox::Yes) {
            return;
        }
        done = true;
        process.kill(); // (the builder's compilers go with it: build_game.py keeps them in a job object)
        process.waitForFinished(5000);
    }
    QDialog::reject();
}

} // namespace ACNL
