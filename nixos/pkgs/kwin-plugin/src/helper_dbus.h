// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <core/backendoutput.h>

#include <QObject>
#include <QPointer>
#include <QString>

namespace KWin
{

class KeyboardAvoidanceController;

class KWinHelperDBus final : public QObject
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.alphaplus.KWinHelper")

public:
    explicit KWinHelperDBus(KeyboardAvoidanceController *keyboard, QObject *parent = nullptr);
    ~KWinHelperDBus() override;

public Q_SLOTS:
    Q_SCRIPTABLE QString PanelTransform() const { return m_panelTransform; }
    Q_SCRIPTABLE bool KeyboardShown() const { return m_keyboardShown; }

Q_SIGNALS:
    Q_SCRIPTABLE void PanelTransformChanged(const QString &transform);
    Q_SCRIPTABLE void KeyboardShownChanged(bool shown);

private:
    void refreshPanel();
    void updatePanelTransform();

    QPointer<BackendOutput> m_panel;
    QString m_panelTransform = QStringLiteral("Normal");
    bool m_keyboardShown = false;
    bool m_registered = false;
};

} // namespace KWin
