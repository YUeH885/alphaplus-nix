// SPDX-License-Identifier: GPL-2.0-or-later
#include <QFileInfo>
#include <QObject>
#include <QQmlExtensionPlugin>
#include <qqml.h>

#include "audio-tuning-alsa.hpp"

using namespace alphaplus::audio;

class AudioTuning : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool available READ available NOTIFY stateChanged)
    Q_PROPERTY(QStringList digitalFilters READ digitalFilters NOTIFY stateChanged)
    Q_PROPERTY(int digitalFilter READ digitalFilter NOTIFY stateChanged)
    Q_PROPERTY(QStringList speakerProfiles READ speakerProfiles NOTIFY stateChanged)
    Q_PROPERTY(int speakerProfile READ speakerProfile NOTIFY stateChanged)
    Q_PROPERTY(QStringList micProfiles READ micProfiles NOTIFY stateChanged)
    Q_PROPERTY(int micProfile READ micProfile NOTIFY stateChanged)
    Q_PROPERTY(QString activeMicProfile READ activeMicProfile NOTIFY stateChanged)
    Q_PROPERTY(bool btMicAvailable READ btMicAvailable NOTIFY stateChanged)
    Q_PROPERTY(bool btMicEcns READ btMicEcns NOTIFY stateChanged)
    Q_PROPERTY(QString ampMode READ ampMode NOTIFY stateChanged)
    Q_PROPERTY(QString dacState READ dacState NOTIFY stateChanged)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged)

public:
    explicit AudioTuning(QObject *parent = nullptr) : QObject(parent)
    {
        refresh();
    }

    bool available() const { return m_available; }
    QStringList digitalFilters() const { return m_digitalFilters; }
    int digitalFilter() const { return m_digitalFilter; }
    QStringList speakerProfiles() const { return m_speakerProfiles; }
    int speakerProfile() const { return m_speakerProfile; }
    QStringList micProfiles() const { return m_micProfiles; }
    int micProfile() const { return m_micProfile; }
    QString activeMicProfile() const { return m_activeMicProfile; }
    bool btMicAvailable() const { return m_btMicAvailable; }
    bool btMicEcns() const { return m_btMicEcns; }
    QString ampMode() const { return m_ampMode; }
    QString dacState() const { return m_dacState; }
    QString error() const { return m_error; }

    Q_INVOKABLE void refresh()
    {
        AlsaCtlHandle ctl;
        if (!ctl.isOpen()) {
            m_available = false;
            setError(tr("Audio control unavailable: %1")
                         .arg(QString::fromUtf8(snd_strerror(ctl.error()))));
            Q_EMIT stateChanged();
            return;
        }

        EnumControl filterCtrl;
        EnumControl profileCtrl;
        EnumControl micProfileCtrl;
        EnumControl btMicProfileCtrl;
        EnumControl ampModeCtrl;
        EnumControl dacStateCtrl;

        const bool hasFilter = readEnumControl(ctl.get(), kCtlDigitalFilter, &filterCtrl);
        const bool hasProfile = readEnumControl(ctl.get(), kCtlSpeakerProfile, &profileCtrl);
        const bool hasMicProfile = readEnumControl(ctl.get(), kCtlMicProfile, &micProfileCtrl);
        const bool hasBtMicProfile = readEnumControl(ctl.get(), kCtlBtMicProfile, &btMicProfileCtrl);
        const bool hasAmpMode = readEnumControl(ctl.get(), kCtlAmpMode, &ampModeCtrl);
        const bool hasDacState = readEnumControl(ctl.get(), kCtlDacState, &dacStateCtrl);

        m_available = hasFilter || hasProfile || hasMicProfile || hasBtMicProfile;
        m_digitalFilters = hasFilter ? filterCtrl.items : QStringList{};
        m_digitalFilter = hasFilter ? filterCtrl.current : -1;
        m_speakerProfiles = hasProfile ? profileCtrl.items : QStringList{};
        m_speakerProfile = hasProfile ? profileCtrl.current : -1;
        if (hasMicProfile) {
            m_micProfiles = QStringList{ QString::fromLatin1(kMicProfileAuto) } + micProfileCtrl.items;
            m_activeMicProfile = (micProfileCtrl.current >= 0
                                  && micProfileCtrl.current < micProfileCtrl.items.size())
                                     ? micProfileCtrl.items.at(micProfileCtrl.current)
                                     : QString();
            const QString savedMic = loadSetting(QStringLiteral("micProfile"));
            if (savedMic.isEmpty() || savedMic == QLatin1String(kMicProfileAuto)) {
                m_micProfile = 0;
            } else {
                const int idx = micProfileCtrl.items.indexOf(savedMic);
                m_micProfile = (idx >= 0) ? (idx + 1)
                                          : (micProfileCtrl.current >= 0 ? micProfileCtrl.current + 1 : 0);
            }
        } else {
            m_micProfiles.clear();
            m_micProfile = -1;
            m_activeMicProfile.clear();
        }
        m_btMicAvailable = hasBtMicProfile && btMicProfileCtrl.items.size() >= 2;
        m_btMicEcns = m_btMicAvailable && btMicProfileCtrl.current > 0;
        m_ampMode = (hasAmpMode && ampModeCtrl.current >= 0
                     && ampModeCtrl.current < ampModeCtrl.items.size())
                        ? ampModeCtrl.items.at(ampModeCtrl.current)
                        : QString();
        m_dacState = (hasDacState && dacStateCtrl.current >= 0
                      && dacStateCtrl.current < dacStateCtrl.items.size())
                         ? dacStateCtrl.items.at(dacStateCtrl.current)
                         : QString();

        if (!m_available)
            setError(tr("Audio tuning controls were not found on card 0"));
        else
            setError({});

        Q_EMIT stateChanged();
    }

    Q_INVOKABLE void setDigitalFilter(int index)
    {
        if (index < 0 || index >= m_digitalFilters.size())
            return;

        AlsaCtlHandle ctl;
        if (!ctl.isOpen()) {
            setError(tr("Audio control unavailable: %1")
                         .arg(QString::fromUtf8(snd_strerror(ctl.error()))));
            return;
        }

        QString err;
        if (!writeEnumControl(ctl.get(), kCtlDigitalFilter, index, &err)) {
            setError(tr("Failed to set digital filter: %1").arg(err));
            refresh();
            return;
        }

        saveSetting(QStringLiteral("digitalFilter"), m_digitalFilters.at(index));
        setError({});
        refresh();
    }

    Q_INVOKABLE void setSpeakerProfile(int index)
    {
        if (index < 0 || index >= m_speakerProfiles.size())
            return;

        AlsaCtlHandle ctl;
        if (!ctl.isOpen()) {
            setError(tr("Audio control unavailable: %1")
                         .arg(QString::fromUtf8(snd_strerror(ctl.error()))));
            return;
        }

        QString err;
        if (!writeEnumControl(ctl.get(), kCtlSpeakerProfile, index, &err)) {
            setError(tr("Failed to set speaker profile: %1").arg(err));
            refresh();
            return;
        }

        saveSetting(QStringLiteral("speakerProfile"), m_speakerProfiles.at(index));
        setError({});
        refresh();
    }

    Q_INVOKABLE void setMicProfile(int index)
    {
        if (index < 0 || index >= m_micProfiles.size())
            return;

        AlsaCtlHandle ctl;
        if (!ctl.isOpen()) {
            setError(tr("Audio control unavailable: %1")
                         .arg(QString::fromUtf8(snd_strerror(ctl.error()))));
            return;
        }

        const QString selected = m_micProfiles.at(index);
        QString err;
        bool ok = false;
        if (index == 0) {
            ok = writeEnumControlByName(ctl.get(), kCtlMicProfile,
                                        resolveAutoMicProfile(ctl.get()), &err);
        } else {
            ok = writeEnumControl(ctl.get(), kCtlMicProfile, index - 1, &err);
        }
        if (!ok) {
            setError(tr("Failed to set microphone DSP profile: %1").arg(err));
            refresh();
            return;
        }

        saveSetting(QStringLiteral("micProfile"), selected);
        setError({});
        refresh();
    }

    Q_INVOKABLE void setBtMicEcns(bool enabled)
    {
        if (!m_btMicAvailable)
            return;

        AlsaCtlHandle ctl;
        if (!ctl.isOpen()) {
            setError(tr("Audio control unavailable: %1")
                         .arg(QString::fromUtf8(snd_strerror(ctl.error()))));
            return;
        }

        const QString target = enabled ? QStringLiteral("BT SCO ECNS")
                                       : QStringLiteral("Unprocessed");
        QString err;
        if (!writeEnumControlByName(ctl.get(), kCtlBtMicProfile, target, &err)) {
            setError(tr("Failed to set Bluetooth SCO mic DSP: %1").arg(err));
            refresh();
            return;
        }

        saveSetting(QStringLiteral("btMicProfile"), target);
        setError({});
        refresh();
    }

Q_SIGNALS:
    void stateChanged();
    void errorChanged();

private:
    void setError(const QString &error)
    {
        if (m_error == error)
            return;
        m_error = error;
        Q_EMIT errorChanged();
    }

    bool m_available = false;
    QStringList m_digitalFilters;
    int m_digitalFilter = -1;
    QStringList m_speakerProfiles;
    int m_speakerProfile = -1;
    QStringList m_micProfiles;
    int m_micProfile = -1;
    QString m_activeMicProfile;
    bool m_btMicAvailable = false;
    bool m_btMicEcns = true;
    QString m_ampMode;
    QString m_dacState;
    QString m_error;
};

class AudioTuningPlugin : public QQmlExtensionPlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID QQmlExtensionInterface_iid)

public:
    void registerTypes(const char *uri) override
    {
        qmlRegisterType<AudioTuning>(uri, 1, 0, "AudioTuning");
    }
};

#include "audio-tuning.moc"
