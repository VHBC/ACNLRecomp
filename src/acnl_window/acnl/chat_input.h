// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#pragma once

#include <QPointer>
#include <QWidget>

class QLabel;
class QPlainTextEdit;

namespace ACNL {

/// The villager chat's text box (native/villager_chat.cpp asks for it through Core::SetRecompChatAsk): over the game,
/// in the in-game menu's look. Enter sends, Shift+Enter starts a new line, Esc cancels; the line goes back with
/// Core::RecompChatAnswered.
class ChatInput : public QWidget {
    Q_OBJECT

public:
    ChatInput(QWidget* parent, const QPixmap& icon);

    /// Shows it over `game` for the villager named `villager`
    void Ask(QWidget* game, const QString& villager);
    /// Closes it as cancelled if it is up (the game stopped, or the in-game menu was asked for)
    void Cancel();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void Finish(bool send);
    void UpdateCount();

    QLabel* title = nullptr;
    QPlainTextEdit* edit = nullptr;
    QLabel* count = nullptr;
    QPointer<QWidget> game;
    bool open = false;
};

} // namespace ACNL
