// SPDX-License-Identifier: GPL-2.0-or-later
#include <KAuth/Action>
#include <KAuth/ExecuteJob>
#include <QDBusConnection>
#include <QFile>
#include <QQmlExtensionPlugin>
#include <QRegularExpression>
#include <QStringList>
#include <qqml.h>

namespace {
const auto chargeBehaviourPath = QStringLiteral("/sys/class/power_supply/battery/charge_behaviour");
const auto chargeControlPath = QStringLiteral("/org/alphaplus/ChargeControl");
const auto chargeControlIface = QStringLiteral("org.alphaplus.ChargeControl");

QStringList readTokens(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};

    const QString text = QString::fromUtf8(file.readAll()).trimmed();
    if (text.isEmpty())
        return {};

    static const QRegularExpression whitespace(QStringLiteral("\\s+"));
    return text.split(whitespace, Qt::SkipEmptyParts);
}
}

class BypassCharging : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool available READ available NOTIFY stateChanged)
    Q_PROPERTY(bool active READ active NOTIFY stateChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged)

public:
    explicit BypassCharging(QObject *parent = nullptr) : QObject(parent)
    {
        QDBusConnection::systemBus().connect(
            {}, chargeControlPath, chargeControlIface, QStringLiteral("SettingsChanged"),
            this, SLOT(refresh()));
        refresh();
    }

    bool available() const { return m_available; }
    bool active() const { return m_active; }
    bool busy() const { return m_busy; }
    QString error() const { return m_error; }

public Q_SLOTS:
    Q_INVOKABLE void refresh()
    {
        const QStringList tokens = readTokens(chargeBehaviourPath);
        const bool available = tokens.contains(QStringLiteral("inhibit-charge"))
            || tokens.contains(QStringLiteral("[inhibit-charge]"));
        const bool active = tokens.contains(QStringLiteral("[inhibit-charge]"));

        if (m_available == available && m_active == active)
            return;

        m_available = available;
        m_active = active;
        Q_EMIT stateChanged();
    }

    Q_INVOKABLE void toggle()
    {
        if (m_busy)
            return;
        refresh();
        if (!m_available) {
            setError(tr("Bypass charging is unavailable"));
            return;
        }

        KAuth::Action action(QStringLiteral("org.kde.powerdevil.chargethresholdhelper.setbypasscharging"));
        action.setHelperId(QStringLiteral("org.kde.powerdevil.chargethresholdhelper"));
        action.setArguments({{QStringLiteral("enabled"), !m_active}});
        auto *job = action.execute();
        m_busy = true;
        Q_EMIT busyChanged();
        connect(job, &KJob::result, this, [this, job] {
            setError(job->error() ? tr("Could not set bypass charging: %1").arg(job->errorText()) : QString());
            refresh();
            m_busy = false;
            Q_EMIT busyChanged();
        });
        job->start();
    }

Q_SIGNALS:
    void stateChanged();
    void busyChanged();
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
    bool m_active = false;
    bool m_busy = false;
    QString m_error;
};

class BypassChargingPlugin : public QQmlExtensionPlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID QQmlExtensionInterface_iid)

public:
    void registerTypes(const char *uri) override
    {
        qmlRegisterType<BypassCharging>(uri, 1, 0, "BypassCharging");
    }
};

#include "bypass-charging.moc"
