// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#pragma once

#include <QDialog>

class QLabel;
class QListWidget;
class QPushButton;
class QTextBrowser;

namespace ACNL {

/// One town's villager chats (<town>/ai_chat/, kept by core native/villager_chat.cpp): each villager's chats, their
/// long-term notes about the player and the letters they wrote. Forget deletes what one villager (or everyone)
/// remembers of the chats; letters already in the mailbox stay.
class ChatHistory : public QDialog {
    Q_OBJECT

public:
    ChatHistory(QWidget* parent, const QString& town_dir, const QString& town_name);

private:
    void Fill();
    void ShowSelected();
    void ForgetSelected();
    void ForgetEveryone();
    void DropLetters(const QString& villager_key);

    QString chat_dir;
    QListWidget* list;
    QTextBrowser* view;
    QPushButton* forget_one;
    QPushButton* forget_all;
};

} // namespace ACNL
