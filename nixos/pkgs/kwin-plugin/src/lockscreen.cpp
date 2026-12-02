// SPDX-License-Identifier: GPL-2.0-or-later

#include "lockscreen.h"

#include <core/outputbackend.h>
#include <core/outputconfiguration.h>
#include <inputmethod.h>
#include <main.h>
#include <wayland_server.h>
#include <workspace.h>

#include <KDesktopFile>
#include <KSharedConfig>
#include <QFileInfo>

using namespace Qt::StringLiterals;

namespace KWin
{

namespace
{

constexpr auto lockKeyboardDesktop = "/run/current-system/sw/share/applications/org.kde.plasma.keyboard.desktop";

QString execFromDesktopFile(const QString &path)
{
    if (path.isEmpty() || !QFileInfo::exists(path)) {
        return {};
    }
    KDesktopFile file(path);
    return file.desktopGroup().readEntry("Exec", QString());
}

QString lockInputMethodCommand()
{
    const QString cmd = execFromDesktopFile(QString::fromLatin1(lockKeyboardDesktop));
    return cmd.isEmpty() ? u"plasma-keyboard"_s : cmd;
}

QString desktopInputMethodCommand()
{
    const auto config = kwinApp()->config();
    if (!config) {
        return {};
    }
    const QString path = config->group(u"Wayland"_s).readPathEntry("InputMethod", QString());
    return execFromDesktopFile(path);
}

QString autoRotationToString(BackendOutput::AutoRotationPolicy policy)
{
    switch (policy) {
    case BackendOutput::AutoRotationPolicy::Never:
        return u"Never"_s;
    case BackendOutput::AutoRotationPolicy::InTabletMode:
        return u"InTabletMode"_s;
    case BackendOutput::AutoRotationPolicy::Always:
        return u"Always"_s;
    }
    return u"Never"_s;
}

std::optional<BackendOutput::AutoRotationPolicy> autoRotationFromString(const QString &value)
{
    if (value == u"Never"_s) {
        return BackendOutput::AutoRotationPolicy::Never;
    }
    if (value == u"InTabletMode"_s) {
        return BackendOutput::AutoRotationPolicy::InTabletMode;
    }
    if (value == u"Always"_s) {
        return BackendOutput::AutoRotationPolicy::Always;
    }
    return std::nullopt;
}

QString transformToString(OutputTransform::Kind kind)
{
    switch (kind) {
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

std::optional<OutputTransform::Kind> transformFromString(const QString &value)
{
    if (value == u"Normal"_s) {
        return OutputTransform::Normal;
    }
    if (value == u"Rotated90"_s) {
        return OutputTransform::Rotate90;
    }
    if (value == u"Rotated180"_s) {
        return OutputTransform::Rotate180;
    }
    if (value == u"Rotated270"_s) {
        return OutputTransform::Rotate270;
    }
    return std::nullopt;
}

} // namespace

LockScreenPolicyController::LockScreenPolicyController(QObject *parent)
    : QObject(parent)
    , m_stateGroup(kwinApp()->config(), u"AlphaPlusLockScreen"_s)
    , m_saved(loadSaved())
{
    connect(kwinApp()->outputBackend(), &OutputBackend::outputsQueried,
            this, &LockScreenPolicyController::refreshPanel, Qt::QueuedConnection);
    if (auto *server = waylandServer()) {
        connect(server, &WaylandServer::lockStateChanged,
                this, &LockScreenPolicyController::updateLockState);
    }

    refreshPanel();
    updateLockState();
}

LockScreenPolicyController::~LockScreenPolicyController()
{
    if (m_locked && m_saved && !kwinApp()->isTerminating()) {
        restoreDesktopPolicy();
    }
}

void LockScreenPolicyController::refreshPanel()
{
    auto *panel = kwinApp()->outputBackend()->findOutput(u"DSI-1"_s);
    if (panel && !panel->isInternal()) {
        panel = nullptr;
    }
    if (m_panel == panel) {
        return;
    }
    m_panel = panel;
    if (!m_panel) {
        return;
    }

    if (m_locked) {
        applyOutputPolicy(BackendOutput::AutoRotationPolicy::Never, OutputTransform::Normal);
    } else if (m_saved) {
        restoreDesktopPolicy();
    }
}

void LockScreenPolicyController::updateLockState()
{
    const bool locked = waylandServer() && waylandServer()->isScreenLocked();
    if (locked) {
        applyLockedPolicy();
    } else if (m_locked || m_saved) {
        restoreDesktopPolicy();
    }
}

void LockScreenPolicyController::applyLockedPolicy()
{
    if (m_locked) {
        return;
    }
    if (!m_saved && m_panel) {
        SavedOutput saved{
            .autoRotation = m_panel->autoRotationPolicy(),
            .manualTransform = m_panel->manualTransform().kind(),
        };
        m_saved = saved;
        persistSaved(saved);
    }
    if (auto *im = kwinApp()->inputMethod()) {
        im->setInputMethodCommand(lockInputMethodCommand());
    }
    applyOutputPolicy(BackendOutput::AutoRotationPolicy::Never, OutputTransform::Normal);
    m_locked = true;
}

void LockScreenPolicyController::restoreDesktopPolicy()
{
    if (auto *im = kwinApp()->inputMethod()) {
        im->setInputMethodCommand(desktopInputMethodCommand());
    }
    if (m_saved && m_panel) {
        applyOutputPolicy(m_saved->autoRotation, m_saved->manualTransform);
        m_saved.reset();
        clearSaved();
    }
    m_locked = false;
}

void LockScreenPolicyController::applyOutputPolicy(
    BackendOutput::AutoRotationPolicy policy, OutputTransform::Kind transform)
{
    if (!m_panel || !workspace()) {
        return;
    }
    OutputConfiguration config;
    const auto change = config.changeSet(m_panel);
    change->autoRotationPolicy = policy;
    change->manualTransform = OutputTransform(transform);
    if (policy == BackendOutput::AutoRotationPolicy::Never) {
        change->transform = OutputTransform(transform);
    }
    if (const auto result = workspace()->applyOutputConfiguration(config); !result) {
        qWarning("Could not apply lockscreen output policy: %s", qPrintable(result.error().message));
    }
}

void LockScreenPolicyController::persistSaved(const SavedOutput &saved)
{
    m_stateGroup.writeEntry("Saved", true);
    m_stateGroup.writeEntry("AutoRotation", autoRotationToString(saved.autoRotation));
    m_stateGroup.writeEntry("ManualTransform", transformToString(saved.manualTransform));
    m_stateGroup.sync();
}

std::optional<LockScreenPolicyController::SavedOutput> LockScreenPolicyController::loadSaved() const
{
    if (!m_stateGroup.readEntry("Saved", false)) {
        return std::nullopt;
    }
    const auto policy = autoRotationFromString(m_stateGroup.readEntry("AutoRotation", QString()));
    const auto transform = transformFromString(m_stateGroup.readEntry("ManualTransform", QString()));
    if (!policy || !transform) {
        return std::nullopt;
    }
    return SavedOutput{.autoRotation = *policy, .manualTransform = *transform};
}

void LockScreenPolicyController::clearSaved()
{
    m_stateGroup.deleteGroup();
    m_stateGroup.sync();
}

} // namespace KWin
