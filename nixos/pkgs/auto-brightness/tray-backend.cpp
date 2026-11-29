// SPDX-License-Identifier: GPL-2.0-or-later

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusServiceWatcher>
#include <QQmlExtensionPlugin>
#include <qqml.h>

using namespace Qt::StringLiterals;

namespace
{
const auto service = u"org.kde.KWin"_s;
const auto path = u"/org/alphaplus/AutomaticBrightness"_s;
const auto interface = u"org.alphaplus.AutomaticBrightness"_s;
}

class AutomaticBrightnessControl : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool available READ available NOTIFY stateChanged)
    Q_PROPERTY(bool active READ active NOTIFY stateChanged)
    Q_PROPERTY(QString error READ error NOTIFY stateChanged)

public:
    explicit AutomaticBrightnessControl(QObject *parent = nullptr)
        : QObject(parent)
        , m_watcher(service, QDBusConnection::sessionBus(), QDBusServiceWatcher::WatchForOwnerChange)
    {
        QDBusConnection::sessionBus().connect(service, path, interface, u"StateChanged"_s,
                                               this, SLOT(updateState(bool,bool)));
        connect(&m_watcher, &QDBusServiceWatcher::serviceOwnerChanged, this, [this] {
            ++m_generation;
            updateState(false, false);
            refresh();
        });
        refresh();
    }

    bool available() const { return m_available; }
    bool active() const { return m_active; }
    QString error() const { return m_error; }

    Q_INVOKABLE void toggle()
    {
        if (!m_available) {
            return;
        }
        auto message = QDBusMessage::createMethodCall(service, path, interface, u"SetEnabled"_s);
        message << !m_active;
        auto *watcher = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(message), this);
        connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, generation = m_generation](auto *call) {
            const QDBusPendingReply<> reply = *call;
            call->deleteLater();
            if (generation != m_generation) {
                return;
            }
            const QString error = reply.isError() ? tr("Could not change automatic brightness") : QString();
            if (m_error != error) {
                m_error = error;
                Q_EMIT stateChanged();
            }
        });
    }

Q_SIGNALS:
    void stateChanged();

private Q_SLOTS:
    void updateState(bool enabled, bool available)
    {
        if (m_active != enabled || m_available != available) {
            m_active = enabled;
            m_available = available;
            Q_EMIT stateChanged();
        }
    }

private:
    void refresh()
    {
        const auto message = QDBusMessage::createMethodCall(service, path, interface, u"State"_s);
        auto *watcher = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(message), this);
        connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, generation = m_generation](auto *call) {
            const QDBusPendingReply<QVariantMap> reply = *call;
            call->deleteLater();
            if (generation == m_generation && !reply.isError()) {
                const auto state = reply.value();
                updateState(state.value(u"enabled"_s).toBool(), state.value(u"available"_s).toBool());
            }
        });
    }

    QDBusServiceWatcher m_watcher;
    unsigned m_generation = 0;
    bool m_available = false;
    bool m_active = false;
    QString m_error;
};

class AutomaticBrightnessControlPlugin : public QQmlExtensionPlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID QQmlExtensionInterface_iid)

public:
    void registerTypes(const char *uri) override
    {
        qmlRegisterType<AutomaticBrightnessControl>(uri, 1, 0, "AutomaticBrightnessControl");
    }
};

#include "tray-backend.moc"
