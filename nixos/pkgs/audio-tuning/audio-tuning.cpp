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
        EnumControl ampModeCtrl;
        EnumControl dacStateCtrl;

        const bool hasFilter = readEnumControl(ctl.get(), kCtlDigitalFilter, &filterCtrl);
        const bool hasProfile = readEnumControl(ctl.get(), kCtlSpeakerProfile, &profileCtrl);
        const bool hasAmpMode = readEnumControl(ctl.get(), kCtlAmpMode, &ampModeCtrl);
        const bool hasDacState = readEnumControl(ctl.get(), kCtlDacState, &dacStateCtrl);

        m_available = hasFilter || hasProfile;
        m_digitalFilters = hasFilter ? filterCtrl.items : QStringList{};
        m_digitalFilter = hasFilter ? filterCtrl.current : -1;
        m_speakerProfiles = hasProfile ? profileCtrl.items : QStringList{};
        m_speakerProfile = hasProfile ? profileCtrl.current : -1;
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
