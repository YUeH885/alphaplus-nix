// SPDX-License-Identifier: GPL-2.0-or-later

#include "autobrightness.h"
#include "greeter_power.h"
#include "helper_dbus.h"
#include "keyboard.h"
#include "lockscreen.h"

#include <inputmethod.h>
#include <main.h>
#include <plugin.h>

#include <memory>

using namespace KWin;

namespace
{

class AlphaPlusPlugin final : public Plugin
{
public:
    AlphaPlusPlugin()
        : m_autoBrightness(std::make_unique<AutomaticBrightnessController>(this))
    {
        if (auto *inputMethod = kwinApp()->inputMethod()) {
            m_keyboard = std::make_unique<KeyboardAvoidanceController>(inputMethod, this);
        }
        m_helperDBus = std::make_unique<KWinHelperDBus>(m_keyboard.get(), this);

        if (kwinApp()->supportsLockScreen()) {
            m_lockScreen = std::make_unique<LockScreenPolicyController>(this);
        } else {
            // SDDM greeter launches kwin_wayland with --no-lockscreen and without PowerDevil.
            m_greeterPower = std::make_unique<GreeterPowerKeyFilter>();
        }
    }

private:
    std::unique_ptr<AutomaticBrightnessController> m_autoBrightness;
    std::unique_ptr<KeyboardAvoidanceController> m_keyboard;
    std::unique_ptr<KWinHelperDBus> m_helperDBus;
    std::unique_ptr<LockScreenPolicyController> m_lockScreen;
    std::unique_ptr<GreeterPowerKeyFilter> m_greeterPower;
};

} // namespace

class AlphaPlusPluginFactory final : public PluginFactory
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID PluginFactory_iid FILE "../alphaplus-kwin-plugin.json")
    Q_INTERFACES(KWin::PluginFactory)

public:
    std::unique_ptr<Plugin> create() const override
    {
        return std::make_unique<AlphaPlusPlugin>();
    }
};

#include "plugin.moc"
