// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <core/rect.h>

#include <QList>
#include <QObject>
#include <QPointer>

#include <optional>
#include <vector>

namespace KWin
{

class InputMethod;
class Window;

class KeyboardAvoidanceController final : public QObject
{
    Q_OBJECT

public:
    explicit KeyboardAvoidanceController(InputMethod *inputMethod, QObject *parent = nullptr);
    ~KeyboardAvoidanceController() override;

    bool isKeyboardShown() const { return !m_keyboard.isNull(); }

Q_SIGNALS:
    void keyboardShownChanged(bool shown);

private:
    void trackOskWindow(Window *window);
    void untrackOskWindow(Window *window);
    void refreshKeyboardWindow();
    void refreshCursor();
    void resetOriginalAndAdjust();
    void adjust();
    void restore();
    void moveVertically(qreal y);

    InputMethod *const m_inputMethod;
    QList<QPointer<Window>> m_oskWindows;
    QPointer<Window> m_keyboard;
    QPointer<Window> m_window;
    std::vector<QMetaObject::Connection> m_windowConnections;
    RectF m_cursor;
    std::optional<qreal> m_originalY;
};

} // namespace KWin
