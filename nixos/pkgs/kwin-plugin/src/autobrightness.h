// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "sw43410brightness.h"

#include <core/backendoutput.h>

#include <QDBusConnection>
#include <QDBusServiceWatcher>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <QVariantMap>

#include <optional>

namespace KWin
{

class AutomaticBrightnessController final : public QObject
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.alphaplus.AutomaticBrightness")

public:
    explicit AutomaticBrightnessController(QObject *parent = nullptr);
    ~AutomaticBrightnessController() override;

public Q_SLOTS:
    Q_SCRIPTABLE QVariantMap State() const;
    Q_SCRIPTABLE void SetEnabled(bool enabled);

Q_SIGNALS:
    Q_SCRIPTABLE void StateChanged(bool enabled, bool available);

private Q_SLOTS:
    void sensorChanged(const QString &interface, const QVariantMap &changed, const QStringList &invalidated);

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

    void loadState();
    void saveState() const;
    bool available() const;
    void setSubscription(Sensor &sensor, bool requested);
    void refreshAvailability();
    void refreshReading(Sensor &sensor);
    void readAvailability(const QVariantMap &properties);
    void readSensor(Sensor &sensor, const QVariant &reading);
    std::optional<double> lightLevel() const;
    void refreshPanel();
    void syncPanel();
    void syncSensors();
    void resetBrightness();
    void updateBrightness();
    bool useDirectBacklight() const;
    void applyDirectBacklight(double brightness);
    bool setSunlightEnhancement(bool enabled);
    void stopSunlightEnhancement();
    void manualBrightnessChanged();
    void applyBrightness(double brightness, BackendOutput::BrightnessReason reason);

    QDBusConnection m_sensorBus;
    QDBusServiceWatcher m_sensorWatcher;
    QPointer<BackendOutput> m_panel;
    QTimer m_timer;
    QTimer m_sunlightTimer;
    Sw43410Brightness m_policy;
    Sensor m_light;
    Sensor m_orientation;
    Sensor m_proximity;
    QString m_unit;
    std::optional<quint32> m_directLevel;
    unsigned m_ownerGeneration = 0;
    bool m_enabled = false;
    bool m_reportedEnabled = false;
    bool m_reportedAvailable = false;
    bool m_occluded = false;
    bool m_applying = false;
    bool m_registeredOnSessionBus = false;
};

} // namespace KWin
