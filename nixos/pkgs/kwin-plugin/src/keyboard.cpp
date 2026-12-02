// SPDX-License-Identifier: GPL-2.0-or-later

#include "keyboard.h"

#include <inputmethod.h>
#include <window.h>
#include <workspace.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace KWin
{

namespace
{

bool isOskWindow(const Window *window)
{
    return window && !window->isDeleted()
        && window->resourceClass() == QStringLiteral("fcitx5-osk");
}

bool isIndicatorWindow(const Window *window)
{
    if (!window || window->isInputMethod()) {
        return false;
    }
    const auto geo = window->frameGeometry();
    // fcitx5-osk creates its floating indicator as a small square button,
    // whereas the keyboard window is a wide docked or floating panel.
    return geo.width() > 0 && geo.height() > 0
        && std::abs(geo.width() - geo.height()) <= 2.0
        && geo.width() <= 160.0;
}

bool isKeyboardWindow(const Window *window)
{
    if (!isOskWindow(window)) {
        return false;
    }
    if (window->isInputMethod()) {
        return true;
    }
    const auto geo = window->frameGeometry();
    return !geo.isEmpty() && !isIndicatorWindow(window);
}

bool isFloating(const Window *window)
{
    return window && !window->isDeleted() && window->isMovable()
        && (window->isNormalWindow() || window->isDialog())
        && !window->isFullScreen() && window->maximizeMode() == MaximizeRestore && !window->tile()
        && !window->isInteractiveMove() && !window->isInteractiveResize();
}

} // namespace

KeyboardAvoidanceController::KeyboardAvoidanceController(InputMethod *inputMethod, QObject *parent)
    : QObject(parent)
    , m_inputMethod(inputMethod)
{
    connect(inputMethod, &InputMethod::activeChanged, this, &KeyboardAvoidanceController::refreshCursor, Qt::QueuedConnection);
    connect(inputMethod, &InputMethod::activeWindowChanged, this, &KeyboardAvoidanceController::refreshCursor, Qt::QueuedConnection);
    connect(inputMethod, &InputMethod::cursorRectangleChanged, this, &KeyboardAvoidanceController::refreshCursor, Qt::QueuedConnection);

    auto *ws = workspace();
    connect(ws, &Workspace::windowActivated, this, &KeyboardAvoidanceController::refreshCursor, Qt::QueuedConnection);
    connect(ws, &Workspace::geometryChanged, this, &KeyboardAvoidanceController::resetOriginalAndAdjust);
    connect(ws, &Workspace::outputsChanged, this, &KeyboardAvoidanceController::resetOriginalAndAdjust);
    connect(ws, &Workspace::windowAdded, this, [this](Window *window) {
        if (isOskWindow(window)) {
            trackOskWindow(window);
        }
    });
    connect(ws, &Workspace::windowRemoved, this, [this](Window *window) {
        untrackOskWindow(window);
    });

    for (auto *window : ws->windows()) {
        if (isOskWindow(window)) {
            trackOskWindow(window);
        }
    }
    refreshCursor();
}

KeyboardAvoidanceController::~KeyboardAvoidanceController()
{
    restore();
}

void KeyboardAvoidanceController::trackOskWindow(Window *window)
{
    if (m_oskWindows.contains(window)) {
        return;
    }
    m_oskWindows.append(window);
    connect(window, &Window::frameGeometryChanged, this, [this] {
        refreshKeyboardWindow();
        adjust();
    });
    refreshKeyboardWindow();
}

void KeyboardAvoidanceController::untrackOskWindow(Window *window)
{
    if (!m_oskWindows.removeOne(window)) {
        return;
    }
    disconnect(window, nullptr, this, nullptr);
    refreshKeyboardWindow();
}

void KeyboardAvoidanceController::refreshKeyboardWindow()
{
    Window *selected = nullptr;
    for (auto it = m_oskWindows.begin(); it != m_oskWindows.end();) {
        if (it->isNull() || (*it)->isDeleted()) {
            it = m_oskWindows.erase(it);
            continue;
        }
        if (isKeyboardWindow(*it)) {
            selected = *it;
        }
        ++it;
    }

    const bool wasShown = !m_keyboard.isNull();
    const bool nowShown = selected != nullptr;
    if (m_keyboard != selected) {
        m_keyboard = selected;
        adjust();
    }
    if (wasShown != nowShown) {
        Q_EMIT keyboardShownChanged(nowShown);
    }
}

void KeyboardAvoidanceController::refreshCursor()
{
    auto *window = workspace()->activeWindow();
    if (m_window != window) {
        restore();
        for (const auto &connection : std::exchange(m_windowConnections, {})) {
            disconnect(connection);
        }
        m_window = window;
        m_cursor = RectF();
        if (window) {
            m_windowConnections = {
                connect(window, &Window::interactiveMoveResizeStarted, this, [this, window] {
                    if (window->isInteractiveMove()) {
                        m_originalY.reset();
                    }
                }),
                connect(window, &Window::interactiveMoveResizeFinished, this, &KeyboardAvoidanceController::adjust),
                connect(window, &Window::maximizedChanged, this, &KeyboardAvoidanceController::adjust),
                connect(window, &Window::tileChanged, this, &KeyboardAvoidanceController::adjust),
                connect(window, &Window::fullScreenChanged, this, &KeyboardAvoidanceController::adjust),
            };
        }
    }

    const bool hasInput = window && m_inputMethod->isActive()
        && m_inputMethod->activeWindow() == window;
    const auto cursor = hasInput ? m_inputMethod->cursorRectangle() : RectF();
    const auto relative = cursor.height() > 0 ? cursor.translated(-window->frameGeometry().topLeft()) : RectF();

    // KWin also emits cursorRectangleChanged for frame moves, including our own.
    if (m_cursor == relative) {
        return;
    }
    m_cursor = relative;
    adjust();
}

void KeyboardAvoidanceController::resetOriginalAndAdjust()
{
    // Saved global Y coordinates belong to the previous screen geometry/output layout.
    m_originalY.reset();
    adjust();
}

void KeyboardAvoidanceController::adjust()
{
    if (!m_keyboard) {
        restore();
        return;
    }
    if (m_window && (m_window->isInteractiveMove() || m_window->isInteractiveResize())) {
        return;
    }
    if (!isFloating(m_window)) {
        restore();
        return;
    }
    if (m_cursor.height() <= 0) {
        // Keep an already-shifted window raised while it stays active and the keyboard is open.
        return;
    }
    const auto frame = m_window->frameGeometry();
    const auto panel = m_keyboard->frameGeometry();
    const qreal originalY = m_originalY.value_or(frame.y());
    const auto cursor = m_cursor.translated(frame.x(), originalY);
    if (panel.isEmpty() || cursor.left() >= panel.right()
        || cursor.left() + std::max<qreal>(1, cursor.width()) <= panel.left()
        || cursor.top() >= panel.bottom() || cursor.bottom() <= panel.top()) {
        restore();
        return;
    }

    m_originalY = originalY;
    moveVertically(std::floor(panel.top() - m_cursor.bottom()));
}

void KeyboardAvoidanceController::restore()
{
    const auto originalY = std::exchange(m_originalY, std::nullopt);
    if (originalY && isFloating(m_window)) {
        moveVertically(*originalY);
    }
}

void KeyboardAvoidanceController::moveVertically(qreal y)
{
    const auto frame = m_window->frameGeometry();
    if (frame.y() != y) {
        m_window->move(QPointF(frame.x(), y));
    }
}

} // namespace KWin
