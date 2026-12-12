// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#include <algorithm>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QTextBrowser>
#include <QVBoxLayout>
#include "acnl_window/acnl/chat_history.h"

namespace ACNL {

namespace {

// <vid hex> <Name>.txt: one villager's chats ("who: text" lines); <vid hex> <Name>.notes.txt: their notes about the
// player; letters.txt: "<day> <vid hex> <Name>: greeting | body | signature"; gifts.txt: the daily gift limit;
// <vid hex>.everyday.txt: the game's own talks with that villager (not a chat file: no space in the name)
const QRegularExpression CHAT_FILE(QStringLiteral("^([0-9a-f]+) (.+)\\.txt$"));

bool IsChatFile(const QString& name) {
    return !name.endsWith(QStringLiteral(".notes.txt")) && CHAT_FILE.match(name).hasMatch();
}

QStringList ReadLines(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return {};
    }
    QStringList out;
    for (const QString& line : QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'))) {
        if (!line.trimmed().isEmpty()) {
            out << line.trimmed();
        }
    }
    return out;
}

QString Day(const QString& iso) {
    const QDate d = QDate::fromString(iso, Qt::ISODate);
    return d.isValid() ? QLocale().toString(d, QStringLiteral("MMM d, yyyy")) : iso;
}

} // namespace

ChatHistory::ChatHistory(QWidget* parent, const QString& town_dir, const QString& town_name)
    : QDialog(parent), chat_dir(QDir(town_dir).filePath(QStringLiteral("ai_chat"))) {
    setWindowTitle(QStringLiteral("Villager chats: %1").arg(town_name));
    resize(860, 580);

    auto* title = new QLabel(QStringLiteral("Villager chats"));
    title->setObjectName(QStringLiteral("CardTitle"));
    auto* hint = new QLabel(QStringLiteral("What each villager remembers of your chats in %1. Forget makes them start "
                                           "fresh; letters already in your mailbox stay.")
                                .arg(town_name.toHtmlEscaped()));
    hint->setObjectName(QStringLiteral("Small"));
    hint->setWordWrap(true);

    list = new QListWidget;
    list->setSelectionMode(QAbstractItemView::SingleSelection);
    list->setMinimumWidth(220);
    view = new QTextBrowser;
    view->setOpenLinks(false);

    forget_one = new QPushButton(QStringLiteral("Forget this villager…"));
    forget_all = new QPushButton(QStringLiteral("Forget everyone…"));
    auto* close = new QPushButton(QStringLiteral("Close"));

    auto* panes = new QHBoxLayout;
    panes->addWidget(list, 2);
    panes->addWidget(view, 5);
    auto* buttons = new QHBoxLayout;
    buttons->addWidget(forget_one);
    buttons->addWidget(forget_all);
    buttons->addStretch();
    buttons->addWidget(close);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 18, 20, 18);
    layout->addWidget(title);
    layout->addWidget(hint);
    layout->addSpacing(6);
    layout->addLayout(panes, 1);
    layout->addLayout(buttons);

    connect(list, &QListWidget::itemSelectionChanged, this, &ChatHistory::ShowSelected);
    connect(forget_one, &QPushButton::clicked, this, &ChatHistory::ForgetSelected);
    connect(forget_all, &QPushButton::clicked, this, &ChatHistory::ForgetEveryone);
    connect(close, &QPushButton::clicked, this, &QDialog::accept);
    Fill();
}

/// The villagers with chats, the latest first
void ChatHistory::Fill() {
    const QSignalBlocker block(list);
    list->clear();
    QFileInfoList files = QDir(chat_dir).entryInfoList({QStringLiteral("*.txt")}, QDir::Files);
    files.erase(std::remove_if(files.begin(), files.end(), [](const QFileInfo& f) { return !IsChatFile(f.fileName()); }),
                files.end());
    std::sort(files.begin(), files.end(),
              [](const QFileInfo& a, const QFileInfo& b) { return a.lastModified() > b.lastModified(); });
    for (const QFileInfo& f : files) {
        const auto m = CHAT_FILE.match(f.fileName());
        auto* item = new QListWidgetItem(QStringLiteral("%1\nlast chat %2")
                                             .arg(m.captured(2), QLocale().toString(f.lastModified().date(),
                                                                                    QStringLiteral("MMM d"))));
        item->setData(Qt::UserRole, f.fileName());
        list->addItem(item);
    }
    if (list->count()) {
        list->setCurrentRow(0);
    }
    forget_all->setEnabled(list->count() > 0);
    ShowSelected();
}

void ChatHistory::ShowSelected() {
    const QListWidgetItem* item = list->currentItem();
    forget_one->setEnabled(item != nullptr);
    if (!item) {
        view->setHtml(QStringLiteral("<p style='color:#8c7853'>No villager chats in this town yet. Hold R and "
                                     "press A on a villager to start one.</p>"));
        return;
    }
    const QString file = item->data(Qt::UserRole).toString();
    const auto m = CHAT_FILE.match(file);
    const QString key = m.captured(1) + QLatin1Char(' ') + m.captured(2), name = m.captured(2);
    QString html;
    const QStringList notes =
        ReadLines(QDir(chat_dir).filePath(file.left(file.size() - 4) + QStringLiteral(".notes.txt")));
    if (!notes.isEmpty()) {
        html += QStringLiteral("<h3 style='color:#5c4a2e'>What %1 remembers about you</h3><ul>").arg(name);
        for (QString n : notes) {
            html += QStringLiteral("<li>%1</li>").arg(n.remove(0, n.startsWith(QStringLiteral("- ")) ? 2 : 0)
                                                          .toHtmlEscaped());
        }
        html += QStringLiteral("</ul>");
    }
    QString letters;
    for (const QString& line : ReadLines(QDir(chat_dir).filePath(QStringLiteral("letters.txt")))) {
        const int at = line.indexOf(QLatin1Char(' '));
        if (at < 0 || !line.mid(at + 1).startsWith(key + QStringLiteral(": "))) {
            continue;
        }
        const QStringList parts = line.mid(at + 1 + key.size() + 2).split(QStringLiteral(" | "));
        letters += QStringLiteral("<p style='background:#fffdf4; border:1px solid #e6d6a3; padding:8px'>"
                                  "<span style='color:#8c7853'>%1</span><br><b>%2</b><br>%3<br><i>%4</i></p>")
                       .arg(Day(line.left(at)), parts.value(0).toHtmlEscaped(), parts.value(1).toHtmlEscaped(),
                            parts.value(2).toHtmlEscaped());
    }
    if (!letters.isEmpty()) {
        html += QStringLiteral("<h3 style='color:#5c4a2e'>Letters from %1</h3>").arg(name) + letters;
    }
    html += QStringLiteral("<h3 style='color:#5c4a2e'>Chats</h3>");
    for (const QString& line : ReadLines(QDir(chat_dir).filePath(file))) {
        const int colon = line.indexOf(QStringLiteral(": "));
        const QString who = colon > 0 ? line.left(colon) : QString(), text = colon > 0 ? line.mid(colon + 2) : line;
        if (who == name && text.startsWith(QLatin1Char('('))) { // an event: a gift, a letter
            html += QStringLiteral("<p style='color:#8c7853'><i>%1 %2</i></p>")
                        .arg(name, text.mid(1, text.size() - 2).toHtmlEscaped());
        } else if (who == name) {
            html += QStringLiteral("<p style='background:#fbf0d6; padding:6px'><b style='color:#d97757'>%1</b>: "
                                   "%2</p>")
                        .arg(name, text.toHtmlEscaped());
        } else {
            html += QStringLiteral("<p style='padding:6px'><b style='color:#5aa83c'>%1</b>: %2</p>")
                        .arg(who.toHtmlEscaped(), text.toHtmlEscaped());
        }
    }
    view->setHtml(html);
}

/// letters.txt and gossip.txt (the town news from chats; the same "<day> <vid hex> <Name>: ..." lines) without one
/// villager's lines ("<vid hex> <Name>"); everyone's when the key is empty
void ChatHistory::DropLetters(const QString& villager_key) {
    for (const QString name : {QStringLiteral("letters.txt"), QStringLiteral("gossip.txt")}) {
        const QString path = QDir(chat_dir).filePath(name);
        if (villager_key.isEmpty()) {
            QFile::remove(path);
            continue;
        }
        QStringList keep;
        for (const QString& line : ReadLines(path)) {
            const int at = line.indexOf(QLatin1Char(' '));
            if (at < 0 || !line.mid(at + 1).startsWith(villager_key + QStringLiteral(": "))) {
                keep << line;
            }
        }
        QFile f(path);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            f.write((keep.join(QLatin1Char('\n')) + (keep.isEmpty() ? QString() : QStringLiteral("\n"))).toUtf8());
        }
    }
}

void ChatHistory::ForgetSelected() {
    const QListWidgetItem* item = list->currentItem();
    if (!item) {
        return;
    }
    const QString file = item->data(Qt::UserRole).toString();
    const auto m = CHAT_FILE.match(file);
    if (QMessageBox::question(this, QStringLiteral("Forget"),
                              QStringLiteral("Make %1 forget all your chats? Their chat history, their notes about "
                                             "you, their memory of your everyday talks, their letters and the town "
                                             "gossip from your chats with them are deleted for good.")
                                  .arg(m.captured(2)),
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
        return;
    }
    QFile::remove(QDir(chat_dir).filePath(file));
    QFile::remove(QDir(chat_dir).filePath(file.left(file.size() - 4) + QStringLiteral(".notes.txt")));
    QFile::remove(QDir(chat_dir).filePath(m.captured(1) + QStringLiteral(".everyday.txt")));
    DropLetters(m.captured(1) + QLatin1Char(' ') + m.captured(2));
    Fill();
}

void ChatHistory::ForgetEveryone() {
    if (QMessageBox::question(this, QStringLiteral("Forget everyone"),
                              QStringLiteral("Make every villager in this town forget all your chats? All chat "
                                             "histories, notes, memories of everyday talks, letters and town "
                                             "gossip here are deleted for good."),
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
        return;
    }
    for (const QFileInfo& f : QDir(chat_dir).entryInfoList({QStringLiteral("*.txt")}, QDir::Files)) {
        const QString n = f.fileName();
        if (IsChatFile(n) || n.endsWith(QStringLiteral(".notes.txt")) ||
            n.endsWith(QStringLiteral(".everyday.txt"))) {
            QFile::remove(f.filePath());
        }
    }
    DropLetters(QString());
    Fill();
}

} // namespace ACNL
