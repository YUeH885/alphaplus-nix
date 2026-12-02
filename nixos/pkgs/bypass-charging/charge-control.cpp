// SPDX-License-Identifier: GPL-2.0-or-later
#include <KAuth/ActionReply>
#include <KAuth/HelperSupport>
#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QSaveFile>
#include <QVariantMap>
#include <stdexcept>

using KAuth::ActionReply;
using namespace Qt::StringLiterals;

namespace {
const auto batteryPath = u"/sys/class/power_supply/battery/"_s;
const auto statePath = u"/var/lib/alphaplus-charge-control/settings.json"_s;
const auto startAttribute = u"charge_control_start_threshold"_s;
const auto endAttribute = u"charge_control_end_threshold"_s;
const auto behaviourAttribute = u"charge_behaviour"_s;

struct Settings {
    int start;
    int end;
    QByteArray behaviour;
};

[[noreturn]] void fail(const QString &message)
{
    throw std::runtime_error(message.toStdString());
}

QByteArray readFile(QFile &file)
{
    if (!file.open(QIODevice::ReadOnly))
        fail(u"Could not read %1: %2"_s.arg(file.fileName(), file.errorString()));
    const auto data = file.readAll();
    if (file.error() != QFileDevice::NoError)
        fail(u"Could not read %1: %2"_s.arg(file.fileName(), file.errorString()));
    return data.trimmed();
}

QByteArray readAttribute(const QString &name)
{
    QFile file(batteryPath + name);
    return readFile(file);
}

void writeAttribute(const QString &name, const QByteArray &value)
{
    QFile file(batteryPath + name);
    const auto data = value + '\n';
    if (!file.open(QIODevice::WriteOnly | QIODevice::Unbuffered) || file.write(data) != data.size())
        fail(u"Could not write %1: %2"_s.arg(file.fileName(), file.errorString()));
}

void validate(const Settings &settings)
{
    if (settings.start < 0 || settings.end > 100 || settings.start >= settings.end)
        fail(u"The start threshold must be lower than the stop threshold (0–100%)"_s);
    if (settings.behaviour != "auto" && settings.behaviour != "inhibit-charge" && settings.behaviour != "force-discharge")
        fail(u"Invalid charge behaviour"_s);
}

Settings readSettings()
{
    bool startOk = false;
    bool endOk = false;
    const int start = readAttribute(startAttribute).toInt(&startOk);
    const int end = readAttribute(endAttribute).toInt(&endOk);
    if (!startOk || !endOk)
        fail(u"The battery returned invalid charge thresholds"_s);

    const auto behaviours = readAttribute(behaviourAttribute);
    const auto openBracket = behaviours.indexOf('[');
    const auto closeBracket = behaviours.indexOf(']', openBracket + 1);
    if (openBracket < 0 || closeBracket < 0)
        fail(u"The battery did not report its active charge behaviour"_s);

    Settings settings{start, end, behaviours.mid(openBracket + 1, closeBracket - openBracket - 1)};
    validate(settings);
    return settings;
}

void applySettings(const Settings &current, const Settings &target)
{
    validate(target);
    const bool behaviourChanged = target.behaviour != current.behaviour;
    // Keep charging inhibited while restoring thresholds if the target calls for it.
    if (behaviourChanged && target.behaviour != "auto")
        writeAttribute(behaviourAttribute, target.behaviour);

    // The kernel validates each write against the other live threshold.
    const bool endFirst = target.start >= current.end;
    if (endFirst)
        writeAttribute(endAttribute, QByteArray::number(target.end));
    if (target.start != current.start)
        writeAttribute(startAttribute, QByteArray::number(target.start));
    if (!endFirst && target.end != current.end)
        writeAttribute(endAttribute, QByteArray::number(target.end));

    if (behaviourChanged && target.behaviour == "auto")
        writeAttribute(behaviourAttribute, target.behaviour);

    const auto actual = readSettings();
    if (actual.start != target.start || actual.end != target.end || actual.behaviour != target.behaviour)
        fail(u"The battery did not apply the requested charge settings"_s);
}

void saveSettings(const Settings &settings)
{
    const auto dirPath = QFileInfo(statePath).absolutePath();
    if (!QDir().mkpath(dirPath))
        fail(u"Could not create %1"_s.arg(dirPath));

    const auto data = QJsonDocument(QJsonObject{
        {u"start"_s, settings.start},
        {u"end"_s, settings.end},
        {u"behaviour"_s, QString::fromLatin1(settings.behaviour)},
    }).toJson(QJsonDocument::Compact);
    QSaveFile file(statePath);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit())
        fail(u"Could not save %1: %2"_s.arg(file.fileName(), file.errorString()));
}

void notifySettingsChanged()
{
    auto bus = QDBusConnection::systemBus();
    if (!bus.isConnected())
        return;
    const auto signal = QDBusMessage::createSignal(
        u"/org/alphaplus/ChargeControl"_s,
        u"org.alphaplus.ChargeControl"_s,
        u"SettingsChanged"_s);
    bus.send(signal);
}

void changeSettings(const Settings &current, const Settings &target, bool persist)
{
    validate(target);
    try {
        applySettings(current, target);
        if (persist)
            saveSettings(target);
        notifySettingsChanged();
    } catch (const std::exception &) {
        try {
            applySettings(readSettings(), current);
        } catch (const std::exception &error) {
            qWarning("Could not restore the previous charge settings: %s", error.what());
        }
        throw;
    }
}

void restoreSettings()
{
    const auto current = readSettings();
    QFile file(statePath);
    if (!file.exists()) {
        saveSettings(current);
        return;
    }

    QJsonParseError parseError{};
    const auto doc = QJsonDocument::fromJson(readFile(file), &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        qWarning("Discarding corrupt charge settings %s: %s",
                 qUtf8Printable(statePath), qUtf8Printable(parseError.errorString()));
        saveSettings(current);
        return;
    }

    const auto saved = doc.object();
    const Settings target{
        saved.value(u"start"_s).toInt(-1),
        saved.value(u"end"_s).toInt(-1),
        saved.value(u"behaviour"_s).toString().toLatin1(),
    };
    try {
        validate(target);
    } catch (const std::exception &error) {
        qWarning("Discarding invalid charge settings %s: %s",
                 qUtf8Printable(statePath), error.what());
        saveSettings(current);
        return;
    }
    changeSettings(current, target, false);
}

ActionReply errorReply(const QString &message)
{
    auto reply = ActionReply::HelperErrorReply();
    reply.setErrorDescription(message);
    return reply;
}

int requestedThreshold(const QVariantMap &arguments, const QString &key, int current)
{
    bool ok = false;
    const int value = arguments.value(key, -1).toInt(&ok);
    if (!ok)
        fail(u"Invalid value for %1"_s.arg(key));
    return value == -1 ? current : value;
}
}

class ChargeControl : public QObject
{
    Q_OBJECT

public Q_SLOTS:
    ActionReply getthreshold(const QVariantMap &)
    {
        try {
            const auto settings = readSettings();
            ActionReply reply;
            reply.setData({{u"chargeStartThreshold"_s, settings.start}, {u"chargeStopThreshold"_s, settings.end}});
            return reply;
        } catch (const std::exception &error) {
            return errorReply(QString::fromUtf8(error.what()));
        }
    }

    ActionReply setthreshold(const QVariantMap &arguments)
    {
        try {
            const auto current = readSettings();
            auto target = current;
            target.start = requestedThreshold(arguments, u"chargeStartThreshold"_s, current.start);
            target.end = requestedThreshold(arguments, u"chargeStopThreshold"_s, current.end);
            changeSettings(current, target, true);
            return ActionReply();
        } catch (const std::exception &error) {
            return errorReply(QString::fromUtf8(error.what()));
        }
    }

    ActionReply setbypasscharging(const QVariantMap &arguments)
    {
        const auto enabled = arguments.value(u"enabled"_s);
        if (enabled.metaType().id() != QMetaType::Bool)
            return errorReply(u"A boolean bypass setting is required"_s);

        try {
            const auto current = readSettings();
            auto target = current;
            target.behaviour = enabled.toBool() ? "inhibit-charge" : "auto";
            changeSettings(current, target, true);
            return ActionReply();
        } catch (const std::exception &error) {
            return errorReply(QString::fromUtf8(error.what()));
        }
    }

    ActionReply getconservationmode(const QVariantMap &)
    {
        return errorReply(u"Battery conservation mode is not supported"_s);
    }
};

int main(int argc, char **argv)
{
    if (argc == 2 && QByteArrayView(argv[1]) == "--restore") {
        QCoreApplication app(argc, argv);
        try {
            restoreSettings();
            return 0;
        } catch (const std::exception &error) {
            qCritical("Could not restore charge settings: %s", error.what());
            return 1;
        }
    }
    return KAuth::HelperSupport::helperMain(argc, argv, "org.kde.powerdevil.chargethresholdhelper", new ChargeControl);
}

#include "charge-control.moc"
