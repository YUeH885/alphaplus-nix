// SPDX-License-Identifier: GPL-2.0-or-later

#include "autobrightness.h"

#include <core/outputbackend.h>
#include <core/outputconfiguration.h>
#include <main.h>
#include <workspace.h>

#include <KSharedConfig>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QFile>
#include <QScopedValueRollback>

#include <cmath>

using namespace Qt::StringLiterals;

namespace KWin
{

namespace
{
const auto sensorService = u"net.hadess.SensorProxy"_s;
const auto sensorPath = u"/net/hadess/SensorProxy"_s;
const auto propertiesInterface = u"org.freedesktop.DBus.Properties"_s;
const auto controlPath = u"/org/alphaplus/AutomaticBrightness"_s;
const auto sensorConnection = u"alphaplus-automatic-brightness"_s;
const auto sunlightControl = u"/sys/class/backlight/ae94000.dsi.0/device/sunlight_enhancement"_s;
} // namespace

AutomaticBrightnessController::AutomaticBrightnessController(QObject *parent)
    : QObject(parent)
    , m_config(kwinApp()->config(), u"SW43410Brightness"_s)
    , m_sensorBus(QDBusConnection::connectToBus(QDBusConnection::SystemBus, sensorConnection))
    , m_sensorWatcher(sensorService, m_sensorBus, QDBusServiceWatcher::WatchForOwnerChange)
    , m_light{u"Light"_s, u"HasAmbientLight"_s, u"LightLevel"_s}
    , m_orientation{u"Accelerometer"_s, u"HasAccelerometer"_s, u"AccelerometerOrientation"_s}
    , m_proximity{u"Proximity"_s, u"HasProximity"_s, u"ProximityNear"_s}
    , m_enabled(m_config.readEntry("Enabled", false))
{
    m_policy.setPreference(m_config.readEntry("Lux", -1.0), m_config.readEntry("Index", -1));
    m_timer.setSingleShot(true);
    m_timer.setTimerType(Qt::PreciseTimer);
    connect(&m_timer, &QTimer::timeout, this, &AutomaticBrightnessController::updateBrightness);

    m_sunlightTimer.setSingleShot(true);
    m_sunlightTimer.setTimerType(Qt::PreciseTimer);
    connect(&m_sunlightTimer, &QTimer::timeout, this, [this] {
        m_policy.expireSunlight();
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

    auto sessionBus = QDBusConnection::sessionBus();
    if (sessionBus.isConnected()) {
        m_registeredOnSessionBus = sessionBus.registerObject(
            controlPath, this,
            QDBusConnection::ExportScriptableSlots | QDBusConnection::ExportScriptableSignals);
        if (!m_registeredOnSessionBus) {
            qWarning("Could not register the automatic brightness control");
        }
    }

    connect(kwinApp()->outputBackend(), &OutputBackend::outputsQueried,
            this, &AutomaticBrightnessController::refreshPanel, Qt::QueuedConnection);
    refreshAvailability();
    refreshPanel();
}

AutomaticBrightnessController::~AutomaticBrightnessController()
{
    stopSunlightEnhancement();
    QDBusConnection::disconnectFromBus(sensorConnection);
    if (m_registeredOnSessionBus) {
        QDBusConnection::sessionBus().unregisterObject(controlPath);
    }
}

QVariantMap AutomaticBrightnessController::State() const
{
    return {{u"enabled"_s, m_enabled}, {u"available"_s, available()}};
}

void AutomaticBrightnessController::SetEnabled(bool enabled)
{
    if (m_enabled == enabled) {
        return;
    }
    m_enabled = enabled;
    m_config.writeEntry("Enabled", enabled);
    m_config.sync();
    syncPanel();
}

void AutomaticBrightnessController::sensorChanged(
    const QString &interface, const QVariantMap &changed, const QStringList &invalidated)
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

bool AutomaticBrightnessController::available() const
{
    return m_panel && m_light.available && m_unit == u"lux"_s;
}

void AutomaticBrightnessController::setSubscription(Sensor &sensor, bool requested)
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

    const auto request = QDBusMessage::createMethodCall(
        sensorService, sensorPath, sensorService,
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

void AutomaticBrightnessController::refreshAvailability()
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

void AutomaticBrightnessController::refreshReading(Sensor &sensor)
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

void AutomaticBrightnessController::readAvailability(const QVariantMap &properties)
{
    for (auto *sensor : {&m_light, &m_orientation, &m_proximity}) {
        if (const auto avail = properties.constFind(sensor->availabilityProperty); avail != properties.cend()) {
            sensor->available = avail->toBool();
        }
    }
    if (const auto unit = properties.constFind(u"LightLevelUnit"_s); unit != properties.cend()) {
        m_unit = unit->toString();
    }
}

void AutomaticBrightnessController::readSensor(Sensor &sensor, const QVariant &reading)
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

std::optional<double> AutomaticBrightnessController::lightLevel() const
{
    if (m_occluded || m_light.state != Sensor::Claimed || m_unit != u"lux"_s) {
        return std::nullopt;
    }
    bool valid = false;
    const double lux = m_light.reading.toDouble(&valid);
    return valid && std::isfinite(lux) && lux >= 0 ? std::optional{lux} : std::nullopt;
}

void AutomaticBrightnessController::refreshPanel()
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
                connect(panel, signal, this, &AutomaticBrightnessController::syncPanel, Qt::QueuedConnection);
            }
            connect(panel, &BackendOutput::brightnessChanged, this, [this] {
                if (!m_applying) {
                    QMetaObject::invokeMethod(this, &AutomaticBrightnessController::manualBrightnessChanged, Qt::QueuedConnection);
                }
            });
        }
    }
    syncPanel();
}

void AutomaticBrightnessController::syncPanel()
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

void AutomaticBrightnessController::syncSensors()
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

void AutomaticBrightnessController::resetBrightness()
{
    m_timer.stop();
    stopSunlightEnhancement();
    m_light.reading.clear();
    m_policy.reset();
}

void AutomaticBrightnessController::updateBrightness()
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
        switch (m_policy.evaluateSunlight(*lux)) {
        case Sw43410Brightness::SunlightAction::Disable:
            m_sunlightTimer.stop();
            setSunlightEnhancement(false);
            break;
        case Sw43410Brightness::SunlightAction::Enable:
            if (setSunlightEnhancement(true)) {
                m_policy.markSunlightActive(true);
                // LG limits each period of enhanced contrast to three minutes.
                m_sunlightTimer.start(std::chrono::minutes(3));
            }
            break;
        case Sw43410Brightness::SunlightAction::None:
            break;
        }
    }
}

bool AutomaticBrightnessController::setSunlightEnhancement(bool enabled)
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

void AutomaticBrightnessController::stopSunlightEnhancement()
{
    if (m_sunlightTimer.isActive() || m_policy.sunlightActive()) {
        m_sunlightTimer.stop();
        m_policy.markSunlightActive(false);
        setSunlightEnhancement(false);
    }
}

void AutomaticBrightnessController::manualBrightnessChanged()
{
    if (!m_panel || m_panel->lastBrightnessAdjustmentReason() != BackendOutput::BrightnessReason::ManualAdjustment) {
        return;
    }
    syncPanel();
    m_timer.stop();
    if (const auto lux = lightLevel()) {
        const int index = Sw43410Brightness::preferenceIndex(m_panel->brightnessSetting());
        m_policy.setManualPreference(*lux, index);
        m_config.writeEntry("Lux", *lux);
        m_config.writeEntry("Index", index);
        m_config.sync();
    } else {
        m_policy.cancelTransition();
    }
}

void AutomaticBrightnessController::applyBrightness(double brightness, BackendOutput::BrightnessReason reason)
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

} // namespace KWin
