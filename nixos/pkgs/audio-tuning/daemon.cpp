// SPDX-License-Identifier: GPL-2.0-or-later
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QHash>
#include <QSocketNotifier>
#include <QTextStream>
#include <QTimer>

#include <pipewire/pipewire.h>
#include <poll.h>
#include <cstring>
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

// Detects local camcorder recording in PipeWire: a camera Video/Source and an
// audio capture stream are both running while no audio playback stream is active
// (video calls keep an audio output stream running and stay on Speaker ECNS).
class PipeWireCamcorderMonitor : public QObject
{
    Q_OBJECT

public:
    explicit PipeWireCamcorderMonitor(QObject *parent = nullptr)
        : QObject(parent)
    {
        m_reconnectTimer.setSingleShot(true);
        m_reconnectTimer.setInterval(2000);
        connect(&m_reconnectTimer, &QTimer::timeout, this, &PipeWireCamcorderMonitor::connectPipeWire);

        m_coreEvents.version = PW_VERSION_CORE_EVENTS;
        m_coreEvents.error = &PipeWireCamcorderMonitor::onCoreError;

        m_registryEvents.version = PW_VERSION_REGISTRY_EVENTS;
        m_registryEvents.global = &PipeWireCamcorderMonitor::onRegistryGlobal;
        m_registryEvents.global_remove = &PipeWireCamcorderMonitor::onRegistryGlobalRemove;

        m_nodeEvents.version = PW_VERSION_NODE_EVENTS;
        m_nodeEvents.info = &PipeWireCamcorderMonitor::onNodeInfo;
    }

    ~PipeWireCamcorderMonitor() override
    {
        disconnectPipeWire();
    }

    bool isActive() const { return m_active; }

    void start()
    {
        connectPipeWire();
    }

Q_SIGNALS:
    void activeChanged(bool active);

private:
    enum class NodeKind {
        VideoSource,
        AudioIn,
        AudioOut,
    };

    struct TrackedNode {
        PipeWireCamcorderMonitor *monitor = nullptr;
        uint32_t id = 0;
        NodeKind kind = NodeKind::AudioIn;
        bool running = false;
        pw_proxy *proxy = nullptr;
        spa_hook listener = {};
    };

    void connectPipeWire()
    {
        disconnectPipeWire();

        m_loop = pw_loop_new(nullptr);
        if (!m_loop) {
            m_reconnectTimer.start();
            return;
        }

        m_context = pw_context_new(m_loop, nullptr, 0);
        if (!m_context) {
            disconnectPipeWire();
            m_reconnectTimer.start();
            return;
        }

        m_core = pw_context_connect(m_context, nullptr, 0);
        if (!m_core) {
            disconnectPipeWire();
            m_reconnectTimer.start();
            return;
        }

        pw_core_add_listener(m_core, &m_coreListener, &m_coreEvents, this);

        m_registry = pw_core_get_registry(m_core, PW_VERSION_REGISTRY, 0);
        if (!m_registry) {
            disconnectPipeWire();
            m_reconnectTimer.start();
            return;
        }

        pw_registry_add_listener(m_registry, &m_registryListener, &m_registryEvents, this);

        m_notifier = new QSocketNotifier(pw_loop_get_fd(m_loop), QSocketNotifier::Read, this);
        connect(m_notifier, &QSocketNotifier::activated, this, &PipeWireCamcorderMonitor::onLoopReady);

        pw_loop_iterate(m_loop, 0);
    }

    void disconnectPipeWire()
    {
        m_disconnectQueued = false;
        if (m_notifier) {
            delete m_notifier;
            m_notifier = nullptr;
        }
        for (TrackedNode *node : std::as_const(m_nodes)) {
            if (node->proxy) {
                spa_hook_remove(&node->listener);
                pw_proxy_destroy(node->proxy);
            }
            delete node;
        }
        m_nodes.clear();

        if (m_registry) {
            spa_hook_remove(&m_registryListener);
            pw_proxy_destroy(reinterpret_cast<pw_proxy *>(m_registry));
            m_registry = nullptr;
        }
        if (m_core) {
            spa_hook_remove(&m_coreListener);
            pw_core_disconnect(m_core);
            m_core = nullptr;
        }
        if (m_context) {
            pw_context_destroy(m_context);
            m_context = nullptr;
        }
        if (m_loop) {
            pw_loop_destroy(m_loop);
            m_loop = nullptr;
        }
        recompute();
    }

    void queueReconnect()
    {
        if (m_disconnectQueued)
            return;
        m_disconnectQueued = true;
        QTimer::singleShot(0, this, [this]() {
            disconnectPipeWire();
            m_reconnectTimer.start();
        });
    }

    void onLoopReady()
    {
        if (!m_loop)
            return;
        if (pw_loop_iterate(m_loop, 0) < 0)
            queueReconnect();
    }

    void recompute()
    {
        bool videoActive = false;
        bool audioInActive = false;
        bool audioOutActive = false;

        for (const TrackedNode *node : std::as_const(m_nodes)) {
            if (!node->running)
                continue;
            switch (node->kind) {
            case NodeKind::VideoSource:
                videoActive = true;
                break;
            case NodeKind::AudioIn:
                audioInActive = true;
                break;
            case NodeKind::AudioOut:
                audioOutActive = true;
                break;
            }
        }

        const bool active = videoActive && audioInActive && !audioOutActive;
        if (m_active != active) {
            m_active = active;
            Q_EMIT activeChanged(m_active);
        }
    }

    static void onCoreError(void *data, uint32_t id, int seq, int res, const char *message)
    {
        (void)seq;
        (void)message;
        auto *self = static_cast<PipeWireCamcorderMonitor *>(data);
        if (id == PW_ID_CORE && res == -EPIPE)
            self->queueReconnect();
    }

    static void onRegistryGlobal(void *data, uint32_t id, uint32_t permissions,
                                 const char *type, uint32_t version, const spa_dict *props)
    {
        (void)permissions;
        (void)version;
        auto *self = static_cast<PipeWireCamcorderMonitor *>(data);
        if (!props || std::strcmp(type, PW_TYPE_INTERFACE_Node) != 0)
            return;

        const char *mediaClass = spa_dict_lookup(props, PW_KEY_MEDIA_CLASS);
        if (!mediaClass)
            return;

        NodeKind kind;
        if (std::strcmp(mediaClass, "Video/Source") == 0)
            kind = NodeKind::VideoSource;
        else if (std::strcmp(mediaClass, "Stream/Input/Audio") == 0)
            kind = NodeKind::AudioIn;
        else if (std::strcmp(mediaClass, "Stream/Output/Audio") == 0)
            kind = NodeKind::AudioOut;
        else
            return;

        if (self->m_nodes.contains(id))
            return;

        auto *proxy = static_cast<pw_proxy *>(
            pw_registry_bind(self->m_registry, id, type, PW_VERSION_NODE, 0));
        if (!proxy)
            return;

        auto *node = new TrackedNode();
        node->monitor = self;
        node->id = id;
        node->kind = kind;
        node->proxy = proxy;

        pw_node_add_listener(reinterpret_cast<pw_node *>(proxy), &node->listener,
                             &self->m_nodeEvents, node);
        self->m_nodes.insert(id, node);
    }

    static void onRegistryGlobalRemove(void *data, uint32_t id)
    {
        auto *self = static_cast<PipeWireCamcorderMonitor *>(data);
        TrackedNode *node = self->m_nodes.take(id);
        if (!node)
            return;
        if (node->proxy) {
            spa_hook_remove(&node->listener);
            pw_proxy_destroy(node->proxy);
        }
        delete node;
        self->recompute();
    }

    static void onNodeInfo(void *data, const pw_node_info *info)
    {
        auto *node = static_cast<TrackedNode *>(data);
        if (!info)
            return;
        const bool running = (info->state == PW_NODE_STATE_RUNNING);
        if (node->running != running) {
            node->running = running;
            node->monitor->recompute();
        }
    }

    pw_loop *m_loop = nullptr;
    pw_context *m_context = nullptr;
    pw_core *m_core = nullptr;
    pw_registry *m_registry = nullptr;
    spa_hook m_coreListener = {};
    spa_hook m_registryListener = {};
    pw_core_events m_coreEvents = {};
    pw_registry_events m_registryEvents = {};
    pw_node_events m_nodeEvents = {};
    QSocketNotifier *m_notifier = nullptr;
    QTimer m_reconnectTimer;
    QHash<uint32_t, TrackedNode *> m_nodes;
    bool m_active = false;
    bool m_disconnectQueued = false;
};

class AudioTuningDaemon : public QObject
{
    Q_OBJECT

public:
    explicit AudioTuningDaemon(QObject *parent = nullptr)
        : QObject(parent)
        , m_ctl(kCardName, SND_CTL_NONBLOCK)
        , m_camcorder(this)
    {
        m_routeDebounce.setSingleShot(true);
        m_routeDebounce.setInterval(80);
        connect(&m_routeDebounce, &QTimer::timeout, this, &AudioTuningDaemon::applyMicProfile);
        connect(&m_camcorder, &PipeWireCamcorderMonitor::activeChanged, this, [this](bool) {
            if (m_autoMic)
                m_routeDebounce.start();
        });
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
        m_camcorder.start();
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
        const QString target = m_autoMic
                                   ? resolveAutoMicProfile(m_ctl.get(), m_camcorder.isActive())
                                   : m_manualMicProfile;
        if (target.isEmpty())
            return;

        const QString current = readEnumControlName(m_ctl.get(), kCtlMicProfile);
        if (current == target)
            return;

        QString err;
        if (!writeEnumControlByName(m_ctl.get(), kCtlMicProfile, target, &err)) {
            QTextStream(stderr) << "alphaplus-audio-tuningd: failed to set mic profile '"
                                << target << "': " << err << '\n';
        } else {
            QTextStream(stderr) << "alphaplus-audio-tuningd: Q6ADM TX Profile -> "
                                << target << '\n';
        }
    }

private:
    void restoreStaticControls()
    {
        QTextStream errStream(stderr);
        const QString savedFilter = loadSetting(QStringLiteral("digitalFilter"));
        const QString savedProfile = loadSetting(QStringLiteral("speakerProfile"));
        const QString savedBtMic = loadSetting(QStringLiteral("btMicProfile"));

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
        if (!savedBtMic.isEmpty()) {
            QString err;
            if (!writeEnumControlByName(m_ctl.get(), kCtlBtMicProfile, savedBtMic, &err)) {
                errStream << "alphaplus-audio-tuningd: failed to restore BT mic profile '"
                          << savedBtMic << "': " << err << '\n';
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
    PipeWireCamcorderMonitor m_camcorder;
    QFileSystemWatcher m_watcher;
    QTimer m_routeDebounce;
    bool m_autoMic = true;
    QString m_manualMicProfile;
};

} // namespace

int main(int argc, char *argv[])
{
    pw_init(&argc, &argv);
    QCoreApplication app(argc, argv);

    int rc = 1;
    {
        AudioTuningDaemon daemon;
        if (daemon.start())
            rc = app.exec();
    }

    pw_deinit();
    return rc;
}

#include "daemon.moc"
