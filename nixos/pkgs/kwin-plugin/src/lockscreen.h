// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <core/backendoutput.h>

#include <KConfigGroup>
#include <QObject>
#include <QPointer>

namespace KWin
{

class LockScreenPolicyController final : public QObject
{
    Q_OBJECT

public:
    explicit LockScreenPolicyController(QObject *parent = nullptr);
    ~LockScreenPolicyController() override;

private:
    struct SavedOutput {
        BackendOutput::AutoRotationPolicy autoRotation = BackendOutput::AutoRotationPolicy::Never;
        OutputTransform::Kind manualTransform = OutputTransform::Rotate270;
    };

    void refreshPanel();
    void syncPolicy();
    void saveCurrentOutput();
    void applyOutputPolicy(BackendOutput::AutoRotationPolicy policy,
                           std::optional<OutputTransform::Kind> transform);
    void persistSaved(const SavedOutput &saved);
    std::optional<SavedOutput> loadSaved() const;
    void clearSaved();

    KConfigGroup m_stateGroup;
    QPointer<BackendOutput> m_panel;
    std::optional<SavedOutput> m_saved;
    bool m_locked = false;
    bool m_pausedForDpms = false;
};

} // namespace KWin
