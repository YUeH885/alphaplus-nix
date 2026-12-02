// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <input.h>

namespace KWin
{

class GreeterPowerKeyFilter final : public InputEventFilter
{
public:
    GreeterPowerKeyFilter();
    ~GreeterPowerKeyFilter() override;

    bool keyboardKey(KeyboardKeyEvent *event) override;
};

} // namespace KWin
