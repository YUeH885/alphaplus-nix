// SPDX-License-Identifier: GPL-2.0-or-later

#include "sw43410brightness.h"

#include <core/backendoutput.h>
#include <core/outputbackend.h>
#include <core/outputconfiguration.h>
#include <main.h>
#include <plugin.h>
#include <workspace.h>

#include <KConfigGroup>
#include <KSharedConfig>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusServiceWatcher>
#include <QPointer>
#include <QScopedValueRollback>
#include <QTimer>

using namespace KWin;
using namespace Qt::StringLiterals;

namespace
{
const auto sensorService = u"net.hadess.SensorProxy"_s;
const auto sensorPath = u"/net/hadess/SensorProxy"_s;
const auto propertiesInterface = u"org.freedesktop.DBus.Properties"_s;
const auto controlPath = u"/org/alphaplus/AutomaticBrightness"_s;
const auto sensorConnection = u"alphaplus-automatic-brightness"_s;
}

class AutomaticBrightness final : public Plugin
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.alphaplus.AutomaticBrightness")

public:
    AutomaticBrightness()
        : m_config(kwinApp()->config(), u"SW43410Brightness"_s)
        , m_sensorBus(QDBusConnection::connectToBus(QDBusConnection::SystemBus, sensorConnection))
        , m_sensorWatcher(sensorService, m_sensorBus, QDBusServiceWatcher::WatchForOwnerChange)
        , m_enabled(m_config.readEntry("Enabled", false))
    {
        m_policy.setPreference(m_config.readEntry("Lux", -1.0), m_config.readEntry("Index", -1));
        m_timer.setSingleShot(true);
        m_timer.setTimerType(Qt::PreciseTimer);
        connect(&m_timer, &QTimer::timeout, this, &AutomaticBrightness::updateBrightness);

        m_sensorBus.connect(sensorService, sensorPath, propertiesInterface, u"PropertiesChanged"_s,
                            this, SLOT(sensorChanged(QString,QVariantMap,QStringList)));
        connect(&m_sensorWatcher, &QDBusServiceWatcher::serviceOwnerChanged, this, [this] {
            ++m_sensorGeneration;
            m_claimRequested = false;
            m_claimed = false;
            m_sensorAvailable = false;
            m_unit.clear();
            resetReading();
            refreshSensor();
            updateSubscription();
        });

        if (!QDBusConnection::sessionBus().registerObject(controlPath, this,
                  QDBusConnection::ExportScriptableSlots | QDBusConnection::ExportScriptableSignals)) {
            qWarning("Could not register the automatic brightness control");
        }

        connect(kwinApp()->outputBackend(), &OutputBackend::outputsQueried,
                this, &AutomaticBrightness::refreshPanel, Qt::QueuedConnection);
        refreshSensor();
        refreshPanel();
    }

    ~AutomaticBrightness() override
    {
        QDBusConnection::disconnectFromBus(sensorConnection);
        QDBusConnection::sessionBus().unregisterObject(controlPath);
    }

public Q_SLOTS:
    Q_SCRIPTABLE QVariantMap State() const
    {
        return {{u"enabled"_s, m_enabled}, {u"available"_s, available()}};
    }

    Q_SCRIPTABLE void SetEnabled(bool enabled)
    {
        if (m_enabled == enabled) {
            return;
        }
        m_enabled = enabled;
        m_config.writeEntry("Enabled", enabled);
        m_config.sync();
        updateSubscription();
        syncPanel();
    }

Q_SIGNALS:
    Q_SCRIPTABLE void StateChanged(bool enabled, bool available);

private Q_SLOTS:
    void sensorChanged(const QString &interface, const QVariantMap &changed, const QStringList &invalidated)
    {
        if (interface != sensorService) {
            return;
        }
        if (invalidated.contains(u"HasAmbientLight"_s) || invalidated.contains(u"LightLevelUnit"_s)
            || invalidated.contains(u"LightLevel"_s)) {
            refreshSensor();
        }
        readSensorProperties(changed);
    }

private:
    bool available() const { return m_panel && m_sensorAvailable; }

    void setLightSubscription(bool requested)
    {
        m_claimRequested = requested;
        m_claimed = false;
        ++m_sensorGeneration;
        resetReading();

        const auto request = QDBusMessage::createMethodCall(sensorService, sensorPath, sensorService,
                                                           requested ? u"ClaimLight"_s : u"ReleaseLight"_s);
        if (!requested) {
            m_sensorBus.call(request, QDBus::NoBlock);
            return;
        }

        // SensorProxy can still expose the previous light level until ClaimLight returns.
        auto *watcher = new QDBusPendingCallWatcher(m_sensorBus.asyncCall(request), this);
        connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, generation = m_sensorGeneration](auto *call) {
            const QDBusPendingReply<> reply = *call;
            call->deleteLater();
            if (generation != m_sensorGeneration) {
                return;
            }
            if (reply.isError()) {
                qWarning("Could not claim ambient light readings: %s", qPrintable(reply.error().message()));
                return;
            }
            m_claimed = true;
            refreshSensor();
        });
    }

    void refreshSensor()
    {
        auto request = QDBusMessage::createMethodCall(sensorService, sensorPath, propertiesInterface, u"GetAll"_s);
        request << sensorService;
        auto *watcher = new QDBusPendingCallWatcher(m_sensorBus.asyncCall(request), this);
        connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, generation = m_sensorGeneration](auto *call) {
            const QDBusPendingReply<QVariantMap> reply = *call;
            call->deleteLater();
            if (generation == m_sensorGeneration && !reply.isError()) {
                readSensorProperties(reply.value());
            }
        });
    }

    void readSensorProperties(const QVariantMap &properties)
    {
        if (const auto available = properties.constFind(u"HasAmbientLight"_s); available != properties.cend()) {
            m_sensorAvailable = available->toBool();
        }
        if (const auto unit = properties.constFind(u"LightLevelUnit"_s); unit != properties.cend()) {
            m_unit = unit->toString();
        }
        updateSubscription();
        if (!m_claimed || m_unit != u"lux"_s) {
            resetReading();
            return;
        }
        if (const auto value = properties.constFind(u"LightLevel"_s); value != properties.cend()) {
            bool valid = false;
            const double lux = value->toDouble(&valid);
            if (valid && std::isfinite(lux) && lux >= 0) {
                m_lux = lux;
                updateBrightness();
            }
        }
    }

    void refreshPanel()
    {
        auto *panel = kwinApp()->outputBackend()->findOutput(u"DSI-1"_s);
        if (panel && !panel->isInternal()) {
            panel = nullptr;
        }
        if (m_panel != panel) {
            if (m_panel) {
                disconnect(m_panel, nullptr, this, nullptr);
            }
            m_panel = panel;
            resetReading();
            if (panel) {
                for (const auto signal : {&BackendOutput::capabilitiesChanged, &BackendOutput::enabledChanged,
                                          &BackendOutput::dpmsModeChanged, &BackendOutput::automaticBrightnessChanged}) {
                    connect(panel, signal, this, &AutomaticBrightness::syncPanel, Qt::QueuedConnection);
                }
                connect(panel, &BackendOutput::brightnessChanged, this, [this] {
                    if (!m_applying) {
                        QMetaObject::invokeMethod(this, &AutomaticBrightness::manualBrightnessChanged, Qt::QueuedConnection);
                    }
                });
            }
        }
        syncPanel();
    }

    void syncPanel()
    {
        updateSubscription();
        if (!m_panel) {
            return;
        }

        // The tray policy owns auto-brightness for the panel. KWin can
        // announce its own sensor availability again after output changes.
        if (m_panel->capabilities() & BackendOutput::Capability::AutomaticBrightness) {
            m_panel->setAutoBrightnessAvailable(false);
        }
        const bool nativeAuto = m_panel->automaticBrightness();
        const bool manual = !m_enabled || m_panel->lastBrightnessAdjustmentReason() == BackendOutput::BrightnessReason::ManualAdjustment;
        const double brightness = m_panel->brightnessSetting();
        const double target = manual ? Sw43410Brightness::clampManualBrightness(brightness) : brightness;
        if (nativeAuto || target != brightness) {
            applyBrightness(target, manual ? BackendOutput::BrightnessReason::ManualAdjustment
                                           : BackendOutput::BrightnessReason::AutomaticBrightness);
        }
    }

    void updateSubscription()
    {
        const bool claim = m_enabled && available() && m_panel->isEnabled()
            && m_panel->dpmsMode() == BackendOutput::DpmsMode::On;
        if (claim != m_claimRequested) {
            setLightSubscription(claim);
        }
        if (m_reportedAvailable != available() || m_reportedEnabled != m_enabled) {
            m_reportedAvailable = available();
            m_reportedEnabled = m_enabled;
            Q_EMIT StateChanged(m_enabled, available());
        }
    }

    void resetReading()
    {
        m_timer.stop();
        m_lux.reset();
        m_policy.reset();
    }

    void updateBrightness()
    {
        if (!m_claimed || !m_panel || !m_lux || m_panel->dpmsMode() != BackendOutput::DpmsMode::On) {
            return;
        }
        const auto now = Sw43410Brightness::Clock::now();
        const auto update = m_policy.update(*m_lux, now);
        m_timer.stop();
        if (update.deadline) {
            m_timer.start(std::chrono::ceil<std::chrono::milliseconds>(*update.deadline - now));
        }
        if (update.brightness && *update.brightness != m_panel->brightnessSetting()) {
            applyBrightness(*update.brightness, BackendOutput::BrightnessReason::AutomaticBrightness);
        }
    }

    void manualBrightnessChanged()
    {
        if (!m_panel || m_panel->lastBrightnessAdjustmentReason() != BackendOutput::BrightnessReason::ManualAdjustment) {
            return;
        }
        syncPanel();
        if (m_claimed && m_lux) {
            const int index = Sw43410Brightness::preferenceIndex(m_panel->brightnessSetting());
            m_policy.setPreference(*m_lux, index);
            m_config.writeEntry("Lux", *m_lux);
            m_config.writeEntry("Index", index);
            m_config.sync();
        }
    }

    void applyBrightness(double brightness, BackendOutput::BrightnessReason reason)
    {
        const QScopedValueRollback applying(m_applying, true);
        OutputConfiguration config;
        const auto change = config.changeSet(m_panel);
        change->automaticBrightness = false;
        change->brightness = brightness;
        change->brightnessReason = reason;
        if (const auto result = workspace()->applyOutputConfiguration(config); !result) {
            qWarning("Could not apply SW43410 brightness: %s", qPrintable(result.error().message));
        }
    }

    KConfigGroup m_config;
    QDBusConnection m_sensorBus;
    QDBusServiceWatcher m_sensorWatcher;
    QPointer<BackendOutput> m_panel;
    QTimer m_timer;
    Sw43410Brightness m_policy;
    std::optional<double> m_lux;
    QString m_unit;
    unsigned m_sensorGeneration = 0;
    bool m_enabled;
    bool m_sensorAvailable = false;
    bool m_reportedEnabled = false;
    bool m_reportedAvailable = false;
    bool m_claimRequested = false;
    bool m_claimed = false;
    bool m_applying = false;
};

class AutomaticBrightnessFactory final : public PluginFactory
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID PluginFactory_iid FILE "auto-brightness.json")
    Q_INTERFACES(KWin::PluginFactory)

public:
    std::unique_ptr<Plugin> create() const override
    {
        return std::make_unique<AutomaticBrightness>();
    }
};

#include "auto-brightness.moc"
