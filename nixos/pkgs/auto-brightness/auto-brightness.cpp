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
#include <QFile>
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
const auto sunlightControl = u"/sys/class/backlight/ae94000.dsi.0/device/sunlight_enhancement"_s;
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
        m_sunlightTimer.setSingleShot(true);
        m_sunlightTimer.setTimerType(Qt::PreciseTimer);
        connect(&m_sunlightTimer, &QTimer::timeout, this, [this] {
            setSunlightEnhancement(false);
        });

        m_sensorBus.connect(sensorService, sensorPath, propertiesInterface, u"PropertiesChanged"_s,
                            this, SLOT(sensorChanged(QString,QVariantMap,QStringList)));
        connect(&m_sensorWatcher, &QDBusServiceWatcher::serviceOwnerChanged, this, [this] {
            ++m_ownerGeneration;
            for (auto *sensor : {&m_light, &m_orientation, &m_proximity}) {
                ++sensor->generation;
                sensor->state = Sensor::Inactive;
                sensor->available = false;
                sensor->reading.clear();
            }
            m_unit.clear();
            resetBrightness();
            syncSensors();
            refreshAvailability();
        });

        if (!QDBusConnection::sessionBus().registerObject(controlPath, this,
                  QDBusConnection::ExportScriptableSlots | QDBusConnection::ExportScriptableSignals)) {
            qWarning("Could not register the automatic brightness control");
        }

        connect(kwinApp()->outputBackend(), &OutputBackend::outputsQueried,
                this, &AutomaticBrightness::refreshPanel, Qt::QueuedConnection);
        refreshAvailability();
        refreshPanel();
    }

    ~AutomaticBrightness() override
    {
        stopSunlightEnhancement();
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
        if (invalidated.contains(u"HasAmbientLight"_s) || invalidated.contains(u"HasAccelerometer"_s)
            || invalidated.contains(u"HasProximity"_s) || invalidated.contains(u"LightLevelUnit"_s)) {
            refreshAvailability();
        }
        readAvailability(changed);
        for (auto *sensor : {&m_light, &m_orientation, &m_proximity}) {
            if (const auto value = changed.constFind(sensor->readingProperty); value != changed.cend()) {
                readSensor(*sensor, *value);
            } else if (invalidated.contains(sensor->readingProperty)) {
                refreshReading(*sensor);
            }
        }
        syncSensors();
        updateBrightness();
    }

private:
    struct Sensor {
        enum State { Inactive, Pending, Claimed, Failed };

        const QString name;
        const QString availabilityProperty;
        const QString readingProperty;
        State state = Inactive;
        unsigned generation = 0;
        bool available = false;
        QVariant reading{};
    };

    bool available() const { return m_panel && m_light.available && m_unit == u"lux"_s; }

    void setSubscription(Sensor &sensor, bool requested)
    {
        if (requested == (sensor.state != Sensor::Inactive)) {
            return;
        }
        sensor.state = requested ? Sensor::Pending : Sensor::Inactive;
        ++sensor.generation;
        sensor.reading.clear();
        if (&sensor == &m_light) {
            resetBrightness();
        }

        const auto request = QDBusMessage::createMethodCall(sensorService, sensorPath, sensorService,
                                                           (requested ? u"Claim"_s : u"Release"_s) + sensor.name);
        if (!requested) {
            m_sensorBus.call(request, QDBus::NoBlock);
            return;
        }

        // SensorProxy can keep the previous sample until the claim completes.
        auto *watcher = new QDBusPendingCallWatcher(m_sensorBus.asyncCall(request), this);
        connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, &sensor, generation = sensor.generation](auto *call) {
            const QDBusPendingReply<> reply = *call;
            call->deleteLater();
            if (generation != sensor.generation) {
                return;
            }
            if (reply.isError()) {
                qWarning("Could not claim %s sensor: %s", qPrintable(sensor.name), qPrintable(reply.error().message()));
                sensor.state = Sensor::Failed;
            } else {
                sensor.state = Sensor::Claimed;
                refreshReading(sensor);
            }
            syncSensors();
        });
    }

    void refreshAvailability()
    {
        auto request = QDBusMessage::createMethodCall(sensorService, sensorPath, propertiesInterface, u"GetAll"_s);
        request << sensorService;
        auto *watcher = new QDBusPendingCallWatcher(m_sensorBus.asyncCall(request), this);
        connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, generation = m_ownerGeneration](auto *call) {
            const QDBusPendingReply<QVariantMap> reply = *call;
            call->deleteLater();
            if (generation == m_ownerGeneration && !reply.isError()) {
                readAvailability(reply.value());
                syncSensors();
            }
        });
    }

    void refreshReading(Sensor &sensor)
    {
        if (sensor.state != Sensor::Claimed) {
            return;
        }
        auto request = QDBusMessage::createMethodCall(sensorService, sensorPath, propertiesInterface, u"Get"_s);
        request << sensorService << sensor.readingProperty;
        auto *watcher = new QDBusPendingCallWatcher(m_sensorBus.asyncCall(request), this);
        connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, &sensor, generation = sensor.generation](auto *call) {
            const QDBusPendingReply<QDBusVariant> reply = *call;
            call->deleteLater();
            if (generation == sensor.generation && !reply.isError()) {
                readSensor(sensor, reply.value().variant());
                syncSensors();
                updateBrightness();
            }
        });
    }

    void readAvailability(const QVariantMap &properties)
    {
        for (auto *sensor : {&m_light, &m_orientation, &m_proximity}) {
            if (const auto available = properties.constFind(sensor->availabilityProperty); available != properties.cend()) {
                sensor->available = available->toBool();
            }
        }
        if (const auto unit = properties.constFind(u"LightLevelUnit"_s); unit != properties.cend()) {
            m_unit = unit->toString();
        }
    }

    void readSensor(Sensor &sensor, const QVariant &reading)
    {
        if (sensor.state != Sensor::Claimed) {
            return;
        }
        // An indeterminate angle keeps the last known grip orientation.
        if (&sensor == &m_orientation && reading.toString() == u"undefined"_s) {
            return;
        }
        sensor.reading = reading;
    }

    std::optional<double> lightLevel() const
    {
        if (m_occluded || m_light.state != Sensor::Claimed || m_unit != u"lux"_s) {
            return std::nullopt;
        }
        bool valid = false;
        const double lux = m_light.reading.toDouble(&valid);
        return valid && std::isfinite(lux) && lux >= 0 ? std::optional{lux} : std::nullopt;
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
            resetBrightness();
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
        syncSensors();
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

    void syncSensors()
    {
        const bool active = m_enabled && available() && m_panel->isEnabled()
            && m_panel->dpmsMode() == BackendOutput::DpmsMode::On;
        setSubscription(m_light, active);
        setSubscription(m_orientation, active && m_orientation.available && m_proximity.available);
        const auto orientation = m_orientation.reading.toString();
        const bool landscape = orientation == u"left-up"_s || orientation == u"right-up"_s;
        setSubscription(m_proximity, active && m_proximity.available && landscape);

        // Hold the target until the proximity sensor has a fresh sample.
        const bool occluded = m_proximity.state == Sensor::Pending
            || (m_proximity.state == Sensor::Claimed && (!m_proximity.reading.isValid() || m_proximity.reading.toBool()));
        if (m_occluded != occluded) {
            m_occluded = occluded;
            m_timer.stop();
            m_policy.cancelTransition();
            m_light.reading.clear();
            if (!occluded) {
                refreshReading(m_light);
            }
        }
        if (m_reportedAvailable != available() || m_reportedEnabled != m_enabled) {
            m_reportedAvailable = available();
            m_reportedEnabled = m_enabled;
            Q_EMIT StateChanged(m_enabled, available());
        }
    }

    void resetBrightness()
    {
        m_timer.stop();
        stopSunlightEnhancement();
        m_light.reading.clear();
        m_policy.reset();
    }

    void updateBrightness()
    {
        const auto lux = lightLevel();
        if (!lux || !m_panel || !m_panel->isEnabled() || m_panel->dpmsMode() != BackendOutput::DpmsMode::On) {
            return;
        }
        const auto now = Sw43410Brightness::Clock::now();
        const auto update = m_policy.update(*lux, now);
        m_timer.stop();
        if (update.deadline) {
            m_timer.start(std::chrono::ceil<std::chrono::milliseconds>(*update.deadline - now));
        }
        if (update.brightness && *update.brightness != m_panel->brightnessSetting()) {
            applyBrightness(*update.brightness, BackendOutput::BrightnessReason::AutomaticBrightness);
        }
        if (update.brightness) {
            if (*lux <= 9000) {
                stopSunlightEnhancement();
            } else if (*lux >= 20000 && !m_sunlightTimer.isActive() && setSunlightEnhancement(true)) {
                // LG limits each period of enhanced contrast to three minutes.
                m_sunlightTimer.start(std::chrono::minutes(3));
            }
        }
    }

    bool setSunlightEnhancement(bool enabled)
    {
        QFile control(sunlightControl);
        if (!control.exists()) {
            return false;
        }
        const QByteArray value = enabled ? "1\n" : "0\n";
        if (!control.open(QIODevice::WriteOnly | QIODevice::Unbuffered) || control.write(value) != value.size()) {
            qWarning("Could not change SW43410 sunlight enhancement: %s", qPrintable(control.errorString()));
            return false;
        }
        return true;
    }

    void stopSunlightEnhancement()
    {
        if (m_sunlightTimer.isActive()) {
            m_sunlightTimer.stop();
            setSunlightEnhancement(false);
        }
    }

    void manualBrightnessChanged()
    {
        if (!m_panel || m_panel->lastBrightnessAdjustmentReason() != BackendOutput::BrightnessReason::ManualAdjustment) {
            return;
        }
        syncPanel();
        if (const auto lux = lightLevel()) {
            const int index = Sw43410Brightness::preferenceIndex(m_panel->brightnessSetting());
            m_policy.setPreference(*lux, index);
            m_config.writeEntry("Lux", *lux);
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
    QTimer m_sunlightTimer;
    Sw43410Brightness m_policy;
    Sensor m_light{u"Light"_s, u"HasAmbientLight"_s, u"LightLevel"_s};
    Sensor m_orientation{u"Accelerometer"_s, u"HasAccelerometer"_s, u"AccelerometerOrientation"_s};
    Sensor m_proximity{u"Proximity"_s, u"HasProximity"_s, u"ProximityNear"_s};
    QString m_unit;
    unsigned m_ownerGeneration = 0;
    bool m_enabled;
    bool m_reportedEnabled = false;
    bool m_reportedAvailable = false;
    bool m_occluded = false;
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
