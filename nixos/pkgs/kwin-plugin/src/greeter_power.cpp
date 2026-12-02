// SPDX-License-Identifier: GPL-2.0-or-later

#include "greeter_power.h"

#include <input_event.h>
#include <workspace.h>

namespace KWin
{

GreeterPowerKeyFilter::GreeterPowerKeyFilter()
    : InputEventFilter(InputFilterOrder::GlobalShortcut)
{
    if (auto *in = input()) {
        in->installInputEventFilter(this);
    }
}

GreeterPowerKeyFilter::~GreeterPowerKeyFilter() = default;

bool GreeterPowerKeyFilter::keyboardKey(KeyboardKeyEvent *event)
{
    if (event->key != Qt::Key_PowerOff) {
        return false;
    }
    // DpmsInputEventFilter runs ahead of us when the screen is off and consumes the
    // wake-up press, so we only see presses when the display is currently awake.
    if (event->state == KeyboardKeyState::Pressed && workspace()
        && workspace()->dpmsState() == Workspace::DpmsState::On) {
        workspace()->requestDpmsState(Workspace::DpmsState::Off);
    }
    return true;
}

} // namespace KWin
