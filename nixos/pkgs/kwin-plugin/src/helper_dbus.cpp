// SPDX-License-Identifier: GPL-2.0-or-later

#include "helper_dbus.h"
#include "keyboard.h"

#include <core/outputbackend.h>
#include <main.h>

#include <QDBusConnection>

using namespace Qt::StringLiterals;

namespace KWin
{

namespace
{

const auto helperPath = u"/org/alphaplus/KWinHelper"_s;

QString mapTransform(OutputTransform transform)
{
    switch (transform.kind()) {
    case OutputTransform::Normal:
        return u"Normal"_s;
    case OutputTransform::Rotate90:
        return u"Rotated90"_s;
    case OutputTransform::Rotate180:
        return u"Rotated180"_s;
    case OutputTransform::Rotate270:
        return u"Rotated270"_s;
    default:
        return u"Normal"_s;
    }
}

} // namespace

KWinHelperDBus::KWinHelperDBus(KeyboardAvoidanceController *keyboard, QObject *parent)
    : QObject(parent)
{
    if (keyboard) {
        m_keyboardShown = keyboard->isKeyboardShown();
        connect(keyboard, &KeyboardAvoidanceController::keyboardShownChanged, this, [this](bool shown) {
            if (m_keyboardShown == shown) {
                return;
            }
            m_keyboardShown = shown;
            Q_EMIT KeyboardShownChanged(m_keyboardShown);
        });
    }

    auto sessionBus = QDBusConnection::sessionBus();
    if (sessionBus.isConnected()) {
        m_registered = sessionBus.registerObject(
            helperPath, this,
            QDBusConnection::ExportScriptableSlots | QDBusConnection::ExportScriptableSignals);
        if (!m_registered) {
            qWarning("Could not register org.alphaplus.KWinHelper");
        }
    }

    connect(kwinApp()->outputBackend(), &OutputBackend::outputsQueried,
            this, &KWinHelperDBus::refreshPanel, Qt::QueuedConnection);
    refreshPanel();
}

KWinHelperDBus::~KWinHelperDBus()
{
    if (m_registered) {
        QDBusConnection::sessionBus().unregisterObject(helperPath);
    }
}

void KWinHelperDBus::refreshPanel()
{
    auto *panel = kwinApp()->outputBackend()->findOutput(u"DSI-1"_s);
    if (panel && !panel->isInternal()) {
        panel = nullptr;
    }
    if (m_panel != panel) {
        if (m_panel) {
            disconnect(m_panel, nullptr, this, nullptr);
        }
        m_panel = panel;
        if (m_panel) {
            connect(m_panel, &BackendOutput::transformChanged,
                    this, &KWinHelperDBus::updatePanelTransform);
        }
    }
    updatePanelTransform();
}

void KWinHelperDBus::updatePanelTransform()
{
    const QString next = m_panel ? mapTransform(m_panel->transform()) : u"Normal"_s;
    if (m_panelTransform == next) {
        return;
    }
    m_panelTransform = next;
    Q_EMIT PanelTransformChanged(m_panelTransform);
}

} // namespace KWin
