// Copyright 2014-2026 Citra Emulator Project / Azahar Emulator Project / 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

// The hotkeys of the game's own window (hotkeys.h): the emulator's own (hotkeys.cpp, hotkey_monitor.cpp), as they
// are.

#include <QApplication>
#include <QShortcut>
#include <QTimer>
#include <QWidget>
#include <QtGlobal>
#include "acnl_window/acnl/hotkeys.h"
#include "acnl_window/acnl/window_settings.h"
#include "acnl_input/main.h"

namespace ACNL {

struct PadHotkeys::ButtonState {
    Hotkey* hk;
    bool lastStatus = false;
    bool lastStatus2 = false;
};

PadHotkeys::PadHotkeys() {
    m_buttons = std::make_unique<std::map<QString, ButtonState>>();
    m_timer = new QTimer();
    QObject::connect(m_timer, &QTimer::timeout, [this]() { checkAllButtons(); });
}

void PadHotkeys::start(const int msec) {
    m_timer->start(msec);
}

PadHotkeys::~PadHotkeys() {
    delete m_timer;
}

void PadHotkeys::addButton(const QString& name, Hotkey* hk) {
    (*m_buttons)[name] = {hk, false};
}

void PadHotkeys::removeButton(const QString& name) {
    m_buttons->erase(name);
}

void PadHotkeys::checkAllButtons() {
    // Controller Hotkeys
    for (auto& [name, it] : *m_buttons) {
        bool trigger = false;
        if (!it.hk || !it.hk->button_device)
            continue;
        bool currentStatus = it.hk->button_device->GetStatus();
        if (it.hk->button_device2) {
            // two buttons, need both pressed and one *just now* pressed
            bool currentStatus2 = it.hk->button_device2->GetStatus();
            trigger = currentStatus && currentStatus2 && (!it.lastStatus || !it.lastStatus2);
            it.lastStatus = currentStatus;
            it.lastStatus2 = currentStatus2;
        } else {
            // if only one button, trigger as soon as pressed
            trigger = currentStatus && !it.lastStatus;
            it.lastStatus = currentStatus;
        }
        if (trigger) {
            if (it.hk->action) {
                it.hk->action->trigger();
            }
            for (auto const& [hotkey_name, hotkey_shortcut] : it.hk->shortcuts) {
                if (hotkey_shortcut && hotkey_shortcut->isEnabled()) {
                    QWidget* parent = qobject_cast<QWidget*>(hotkey_shortcut->parent());
                    if (!parent)
                        continue;
                    bool shouldFire = true;
                    // Code to honor context, so we can set different contexts and parents
                    // appropriately
                    if (hotkey_shortcut->context() == Qt::WidgetShortcut) {
                        shouldFire = parent == QApplication::focusWidget();
                    } else if (hotkey_shortcut->context() == Qt::WidgetWithChildrenShortcut) {
                        shouldFire = parent == QApplication::focusWidget() ||
                                     parent->isAncestorOf(QApplication::focusWidget());
                    } else if (hotkey_shortcut->context() == Qt::WindowShortcut) {
                        shouldFire = parent->window()->isActiveWindow();
                    }

                    if (shouldFire) {
                        hotkey_shortcut->activated();
                        break;
                    }
                }
            }
        }
    }
}

Hotkeys::Hotkeys() = default;

Hotkeys::~Hotkeys() = default;

void Hotkeys::SaveHotkeys() {
    UISettings::values.shortcuts.clear();
    for (const auto& group : hotkey_groups) {
        for (const auto& hotkey : group.second) {
            UISettings::values.shortcuts.push_back(
                {hotkey.first, group.first,
                 UISettings::ContextualShortcut({hotkey.second.keyseq.toString(),
                                                 hotkey.second.controller_keyseq,
                                                 hotkey.second.context})});
        }
    }
}
void Hotkeys::UpdateControllerHotkey(QString name, Hotkey& hk) {
    if (hk.controller_keyseq.isEmpty()) {
        buttonMonitor.removeButton(name);
    } else {
        QStringList paramList = hk.controller_keyseq.split(QStringLiteral("||"));
        if (paramList.length() > 0) {
            hk.button_device2 = nullptr; // (a two-button combination rebound to one button)
            hk.button_device =
                HostInput::CreateDevice<HostInput::ButtonDevice>(paramList.value(0).toStdString());
            if (paramList.length() > 1) {
                hk.button_device2 =
                    HostInput::CreateDevice<HostInput::ButtonDevice>(paramList.value(1).toStdString());
            }
            buttonMonitor.addButton(name, &hk);
        }
    }
}
void Hotkeys::LoadHotkeys() {
    // Make sure NOT to use a reference here because it would become invalid once we call
    // beginGroup()
    for (auto shortcut : UISettings::values.shortcuts) {
        Hotkey& hk = hotkey_groups[shortcut.group][shortcut.name];
        // (an entry with no key at all is a hotkey the player cleared: it used to be skipped here, so the old key
        // went on working and was written back at exit)
        hk.keyseq = QKeySequence::fromString(shortcut.shortcut.keyseq, QKeySequence::NativeText);
        hk.context = static_cast<Qt::ShortcutContext>(shortcut.shortcut.context);
        hk.controller_keyseq = shortcut.shortcut.controller_keyseq;
        UpdateControllerHotkey(shortcut.name, hk);

        for (auto const& [_, hotkey_shortcut] : hk.shortcuts) {
            if (hotkey_shortcut) {
                hotkey_shortcut->disconnect();
                hotkey_shortcut->setKey(hk.keyseq);
            }
        }
    }
}

QShortcut* Hotkeys::GetHotkey(const QString& group, const QString& action, QObject* widget) {
    Hotkey& hk = hotkey_groups[group][action];
    const auto widget_name = widget->objectName();

    if (!hk.shortcuts[widget_name]) {
        hk.shortcuts[widget_name] = new QShortcut(hk.keyseq, widget, nullptr, nullptr, hk.context);
    }

    return hk.shortcuts[widget_name];
}

QKeySequence Hotkeys::GetKeySequence(const QString& group, const QString& action) {
    Hotkey& hk = hotkey_groups[group][action];
    return hk.keyseq;
}

Qt::ShortcutContext Hotkeys::GetShortcutContext(const QString& group,
                                                       const QString& action) {
    Hotkey& hk = hotkey_groups[group][action];
    return hk.context;
}

void Hotkeys::SetAction(const QString& group, const QString& action_name, QAction* action) {
    Hotkey& hk = hotkey_groups[group][action_name];
    hk.action = action;
}

QString Hotkeys::SequenceToString(QString controller_keyseq) {
    if (controller_keyseq.isEmpty())
        return controller_keyseq;
    QStringList keys = controller_keyseq.split(QStringLiteral("||"));
    Common::ParamPackage p1 = Common::ParamPackage(keys.value(0).toStdString());
    QString output = QString::fromStdString(AcnlInput::ButtonToText(p1));

    if (keys.length() > 1) {
        output.append(QStringLiteral(" + "));
        p1 = Common::ParamPackage(keys.value(1).toStdString());
        output.append(QString::fromStdString(AcnlInput::ButtonToText(p1)));
    }
    return output;
}

} // namespace ACNL
