// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTextCursor>
#include <QVBoxLayout>
#include "acnl_window/acnl/chat_input.h"
#include "core/arm/recomp/recomp_events.h"

namespace ACNL {

namespace {

constexpr int MAX_CHARS = 200;

// the in-game menu's shapes (acnl/game_menu.cpp) in Claude's colours: ivory, orange accents, like the chat's
// message window in the game (tools/build_msgwin.py in the mod)
const char* STYLE = R"(
#Panel { background: #faf9f5; border: 4px solid #ecc9b6; border-radius: 26px; }
#Banner { background: #d97757; border-radius: 18px; }
#Banner QLabel { color: white; font-size: 19px; font-weight: 800; }
#Panel QLabel { color: #3d3929; font-size: 14px; }
#Panel #Hint { color: #8c8273; font-size: 12px; }
#Panel QPlainTextEdit { background: #ffffff; color: #3d3929; border: 3px solid #e3dacc; border-radius: 14px;
       padding: 6px 8px; font-size: 17px; selection-background-color: #f5d5c5; selection-color: #3d3929; }
#Panel QPlainTextEdit:focus { border-color: #d97757; }
#Panel QPushButton#Action { background: #f0eee6; color: #3d3929; border: 3px solid transparent; border-radius: 16px;
       padding: 7px 19px; font-size: 15px; font-weight: 700; }
#Panel QPushButton#Action:hover { background: #e6e2d6; }
#Panel QPushButton#Send { background: #d97757; color: white; border: 3px solid transparent; border-radius: 18px;
       padding: 7px 27px; font-size: 16px; font-weight: 800; }
#Panel QPushButton#Send:hover { background: #c15f3c; }
)";

} // namespace

ChatInput::ChatInput(QWidget* parent, const QPixmap& icon) : QWidget(parent, Qt::Tool | Qt::FramelessWindowHint) {
    setAttribute(Qt::WA_TranslucentBackground);
    setStyleSheet(QString::fromUtf8(STYLE));

    auto* panel = new QWidget;
    panel->setObjectName(QStringLiteral("Panel"));
    panel->setAttribute(Qt::WA_StyledBackground, true);
    panel->setFixedWidth(560);

    auto* banner = new QWidget;
    banner->setObjectName(QStringLiteral("Banner"));
    banner->setAttribute(Qt::WA_StyledBackground, true);
    auto* leaf = new QLabel;
    if (!icon.isNull()) {
        leaf->setPixmap(icon.scaled(32, 32, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    }
    title = new QLabel;
    auto* banner_row = new QHBoxLayout(banner);
    banner_row->setContentsMargins(14, 6, 14, 6);
    banner_row->addWidget(leaf);
    banner_row->addWidget(title, 1);

    edit = new QPlainTextEdit;
    edit->setPlaceholderText(QStringLiteral("Say something..."));
    edit->setTabChangesFocus(true);
    edit->setFixedHeight(92);
    edit->installEventFilter(this);
    connect(edit, &QPlainTextEdit::textChanged, this, &ChatInput::UpdateCount);

    auto* hint = new QLabel(QStringLiteral("Enter: send     Shift+Enter: new line     Esc: never mind"));
    hint->setObjectName(QStringLiteral("Hint"));
    count = new QLabel;
    count->setObjectName(QStringLiteral("Hint"));
    auto* info_row = new QHBoxLayout;
    info_row->addWidget(hint, 1);
    info_row->addWidget(count);

    auto* cancel = new QPushButton(QStringLiteral("Never mind"));
    cancel->setObjectName(QStringLiteral("Action"));
    cancel->setFocusPolicy(Qt::NoFocus);
    connect(cancel, &QPushButton::clicked, this, [this] { Finish(false); });
    auto* send = new QPushButton(QStringLiteral("Send"));
    send->setObjectName(QStringLiteral("Send"));
    send->setFocusPolicy(Qt::NoFocus);
    connect(send, &QPushButton::clicked, this, [this] { Finish(true); });
    auto* button_row = new QHBoxLayout;
    button_row->addStretch(1);
    button_row->addWidget(cancel);
    button_row->addWidget(send);

    auto* inner = new QVBoxLayout(panel);
    inner->setContentsMargins(16, 14, 16, 14);
    inner->setSpacing(10);
    inner->addWidget(banner);
    inner->addWidget(edit);
    inner->addLayout(info_row);
    inner->addLayout(button_row);

    // over the bottom of the game, where the talk window is not
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(16, 16, 16, 24);
    outer->addStretch(1);
    outer->addWidget(panel, 0, Qt::AlignHCenter);
    UpdateCount();
}

void ChatInput::Ask(QWidget* game_widget, const QString& villager) {
    game = game_widget;
    title->setText(QStringLiteral("Say something to %1").arg(villager));
    {
        const QSignalBlocker block(edit);
        edit->clear();
    }
    UpdateCount();
    if (game) {
        setGeometry(QRect(game->mapToGlobal(QPoint(0, 0)), game->size()));
    }
    open = true;
    show();
    raise();
    activateWindow();
    edit->setFocus();
}

void ChatInput::Cancel() {
    if (open) {
        Finish(false);
    }
}

bool ChatInput::eventFilter(QObject* watched, QEvent* event) {
    if (watched == edit && event->type() == QEvent::KeyPress) {
        const auto* key = static_cast<QKeyEvent*>(event);
        if ((key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) &&
            !(key->modifiers() & Qt::ShiftModifier)) {
            Finish(true);
            return true;
        }
        if (key->key() == Qt::Key_Escape) {
            Finish(false);
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void ChatInput::UpdateCount() {
    QString text = edit->toPlainText();
    if (text.size() > MAX_CHARS) { // pasted or typed past the end: keep the first MAX_CHARS
        text.truncate(MAX_CHARS);
        const QSignalBlocker block(edit);
        edit->setPlainText(text);
        edit->moveCursor(QTextCursor::End);
    }
    count->setText(QStringLiteral("%1 / %2").arg(text.size()).arg(MAX_CHARS));
}

void ChatInput::Finish(bool send) {
    if (!open) {
        return;
    }
    open = false;
    const QString text = edit->toPlainText().simplified(); // one line: new lines become spaces
    hide();
    Core::RecompChatAnswered(text.toStdString(), send && !text.isEmpty());
    if (game) { // the keyboard goes back to the game
        game->activateWindow();
        game->setFocus();
    }
}

} // namespace ACNL
