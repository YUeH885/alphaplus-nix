// SPDX-License-Identifier: GPL-2.0-or-later
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QSocketNotifier>
#include <QTextStream>
#include <QTimer>

#include <poll.h>
#include <vector>

#include "audio-tuning-alsa.hpp"

using namespace alphaplus::audio;

namespace {

bool isAutoMicMode(const QString &savedMicProfile)
{
    return savedMicProfile.isEmpty() || savedMicProfile == QLatin1String(kMicProfileAuto);
}

bool isRouteControl(const char *name)
{
    return qstrcmp(name, kCtlAmicMux5) == 0
        || qstrcmp(name, kCtlTfaSwitch) == 0
        || qstrcmp(name, kCtlSmaSwitch) == 0;
}

class AudioTuningDaemon : public QObject
{
    Q_OBJECT

public:
    explicit AudioTuningDaemon(QObject *parent = nullptr)
        : QObject(parent)
        , m_ctl(kCardName, SND_CTL_NONBLOCK)
    {
        m_routeDebounce.setSingleShot(true);
        m_routeDebounce.setInterval(80);
        connect(&m_routeDebounce, &QTimer::timeout, this, &AudioTuningDaemon::applyMicProfile);
    }

    bool start()
    {
        QTextStream errStream(stderr);
        if (!m_ctl.isOpen()) {
            errStream << "alphaplus-audio-tuningd: failed to open " << kCardName
                      << ": " << snd_strerror(m_ctl.error()) << '\n';
            return false;
        }

        restoreStaticControls();
        reloadConfig();
        applyMicProfile();

        const int subErr = snd_ctl_subscribe_events(m_ctl.get(), 1);
        if (subErr < 0) {
            errStream << "alphaplus-audio-tuningd: failed to subscribe to ALSA events: "
                      << snd_strerror(subErr) << '\n';
            return false;
        }

        const int count = snd_ctl_poll_descriptors_count(m_ctl.get());
        if (count <= 0) {
            errStream << "alphaplus-audio-tuningd: no ALSA poll descriptors\n";
            return false;
        }
        std::vector<pollfd> pfds(static_cast<size_t>(count));
        if (snd_ctl_poll_descriptors(m_ctl.get(), pfds.data(), static_cast<unsigned int>(count)) <= 0) {
            errStream << "alphaplus-audio-tuningd: failed to get ALSA poll descriptors\n";
            return false;
        }

        for (const pollfd &pfd : pfds) {
            auto *notifier = new QSocketNotifier(pfd.fd, QSocketNotifier::Read, this);
            connect(notifier, &QSocketNotifier::activated, this, &AudioTuningDaemon::onAlsaEvent);
        }

        const QString cfgDir = QFileInfo(configFilePath()).absolutePath();
        QDir().mkpath(cfgDir);
        m_watcher.addPath(cfgDir);
        connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, [this]() {
            reloadConfig();
            if (m_autoMic)
                m_routeDebounce.start();
        });

        return true;
    }

private Q_SLOTS:
    void onAlsaEvent()
    {
        snd_ctl_event_t *event = nullptr;
        snd_ctl_event_alloca(&event);

        bool routeChanged = false;
        while (true) {
            const int ret = snd_ctl_read(m_ctl.get(), event);
            if (ret == -EAGAIN || ret == 0)
                break;
            if (ret < 0) {
                QTextStream(stderr) << "alphaplus-audio-tuningd: ALSA event read failed: "
                                    << snd_strerror(ret) << '\n';
                QCoreApplication::exit(1);
                return;
            }
            if (snd_ctl_event_get_type(event) != SND_CTL_EVENT_ELEM)
                continue;
            if (!(snd_ctl_event_elem_get_mask(event) & SND_CTL_EVENT_MASK_VALUE))
                continue;
            if (isRouteControl(snd_ctl_event_elem_get_name(event)))
                routeChanged = true;
        }

        if (routeChanged && m_autoMic)
            m_routeDebounce.start();
    }

    void applyMicProfile()
    {
        const QString target = m_autoMic ? resolveAutoMicProfile(m_ctl.get()) : m_manualMicProfile;
        if (target.isEmpty())
            return;

        QString err;
        if (!writeEnumControlByName(m_ctl.get(), kCtlMicProfile, target, &err)) {
            QTextStream(stderr) << "alphaplus-audio-tuningd: failed to set mic profile '"
                                << target << "': " << err << '\n';
        }
    }

private:
    void restoreStaticControls()
    {
        QTextStream errStream(stderr);
        const QString savedFilter = loadSetting(QStringLiteral("digitalFilter"));
        const QString savedProfile = loadSetting(QStringLiteral("speakerProfile"));

        if (!savedFilter.isEmpty()) {
            QString err;
            if (!writeEnumControlByName(m_ctl.get(), kCtlDigitalFilter, savedFilter, &err)) {
                errStream << "alphaplus-audio-tuningd: failed to restore filter '"
                          << savedFilter << "': " << err << '\n';
            }
        }
        if (!savedProfile.isEmpty()) {
            QString err;
            if (!writeEnumControlByName(m_ctl.get(), kCtlSpeakerProfile, savedProfile, &err)) {
                errStream << "alphaplus-audio-tuningd: failed to restore speaker profile '"
                          << savedProfile << "': " << err << '\n';
            }
        }
    }

    void reloadConfig()
    {
        const QString savedMic = loadSetting(QStringLiteral("micProfile"));
        m_autoMic = isAutoMicMode(savedMic);
        m_manualMicProfile = m_autoMic ? QString() : savedMic;
    }

    AlsaCtlHandle m_ctl;
    QFileSystemWatcher m_watcher;
    QTimer m_routeDebounce;
    bool m_autoMic = true;
    QString m_manualMicProfile;
};

} // namespace

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);

    AudioTuningDaemon daemon;
    if (!daemon.start())
        return 1;

    return app.exec();
}

#include "daemon.moc"
