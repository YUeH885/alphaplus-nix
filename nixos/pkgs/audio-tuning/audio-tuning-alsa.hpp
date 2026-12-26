// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <QDir>
#include <QFileInfo>
#include <QSettings>
#include <QStandardPaths>
#include <QString>
#include <QStringList>

#include <alsa/asoundlib.h>

namespace alphaplus::audio {

inline constexpr const char *kCardName = "hw:0";
inline constexpr const char *kCtlDigitalFilter = "Es9218 Digital Filter";
inline constexpr const char *kCtlSpeakerProfile = "TFA9872 Profile";
inline constexpr const char *kCtlMicProfile = "Q6ADM TX Profile";
inline constexpr const char *kCtlBtMicProfile = "Q6ADM BT TX Profile";
inline constexpr const char *kCtlAmpMode = "Es9218 Amplifier Mode";
inline constexpr const char *kCtlDacState = "Es9018 State";
inline constexpr const char *kCtlAmicMux5 = "AMIC MUX5";
inline constexpr const char *kCtlTfaSwitch = "TFA9872 Switch";
inline constexpr const char *kCtlSmaSwitch = "SMA6101 Switch";
inline constexpr const char *kMicProfileAuto = "Auto";

struct EnumControl {
    QStringList items;
    int current = -1;
};

class AlsaCtlHandle
{
public:
    explicit AlsaCtlHandle(const char *card = kCardName, int mode = 0)
    {
        m_err = snd_ctl_open(&m_ctl, card, mode);
    }

    ~AlsaCtlHandle()
    {
        if (m_ctl)
            snd_ctl_close(m_ctl);
    }

    AlsaCtlHandle(const AlsaCtlHandle &) = delete;
    AlsaCtlHandle &operator=(const AlsaCtlHandle &) = delete;

    bool isOpen() const { return m_ctl != nullptr && m_err >= 0; }
    int error() const { return m_err; }
    snd_ctl_t *get() const { return m_ctl; }

private:
    snd_ctl_t *m_ctl = nullptr;
    int m_err = -ENODEV;
};

inline QString configFilePath()
{
    const QString base = QStandardPaths::writableLocation(QStandardPaths::ConfigLocation);
    return base + QStringLiteral("/alphaplus/audio-tuning.conf");
}

inline bool readEnumControl(snd_ctl_t *ctl, const char *name, EnumControl *out,
                            QString *errorOut = nullptr)
{
    snd_ctl_elem_id_t *id = nullptr;
    snd_ctl_elem_info_t *info = nullptr;
    snd_ctl_elem_value_t *val = nullptr;
    snd_ctl_elem_id_alloca(&id);
    snd_ctl_elem_info_alloca(&info);
    snd_ctl_elem_value_alloca(&val);

    snd_ctl_elem_id_set_interface(id, SND_CTL_ELEM_IFACE_MIXER);
    snd_ctl_elem_id_set_name(id, name);
    snd_ctl_elem_info_set_id(info, id);

    int err = snd_ctl_elem_info(ctl, info);
    if (err < 0) {
        if (errorOut)
            *errorOut = QString::fromUtf8(snd_strerror(err));
        return false;
    }

    if (snd_ctl_elem_info_get_type(info) != SND_CTL_ELEM_TYPE_ENUMERATED) {
        if (errorOut)
            *errorOut = QStringLiteral("Control is not enumerated");
        return false;
    }

    const unsigned int count = snd_ctl_elem_info_get_items(info);
    QStringList items;
    items.reserve(static_cast<int>(count));
    for (unsigned int i = 0; i < count; ++i) {
        snd_ctl_elem_info_set_item(info, i);
        err = snd_ctl_elem_info(ctl, info);
        if (err < 0) {
            if (errorOut)
                *errorOut = QString::fromUtf8(snd_strerror(err));
            return false;
        }
        items.append(QString::fromUtf8(snd_ctl_elem_info_get_item_name(info)));
    }

    snd_ctl_elem_value_set_id(val, id);
    err = snd_ctl_elem_read(ctl, val);
    if (err < 0) {
        if (errorOut)
            *errorOut = QString::fromUtf8(snd_strerror(err));
        return false;
    }

    out->items = std::move(items);
    out->current = static_cast<int>(snd_ctl_elem_value_get_enumerated(val, 0));
    return true;
}

inline bool writeEnumControl(snd_ctl_t *ctl, const char *name, int index,
                             QString *errorOut = nullptr)
{
    if (index < 0) {
        if (errorOut)
            *errorOut = QStringLiteral("Invalid enum index");
        return false;
    }

    snd_ctl_elem_id_t *id = nullptr;
    snd_ctl_elem_value_t *val = nullptr;
    snd_ctl_elem_id_alloca(&id);
    snd_ctl_elem_value_alloca(&val);

    snd_ctl_elem_id_set_interface(id, SND_CTL_ELEM_IFACE_MIXER);
    snd_ctl_elem_id_set_name(id, name);
    snd_ctl_elem_value_set_id(val, id);
    snd_ctl_elem_value_set_enumerated(val, 0, static_cast<unsigned int>(index));

    const int err = snd_ctl_elem_write(ctl, val);
    if (err < 0) {
        if (errorOut)
            *errorOut = QString::fromUtf8(snd_strerror(err));
        return false;
    }
    return true;
}

inline bool readBoolControl(snd_ctl_t *ctl, const char *name, bool *out,
                            QString *errorOut = nullptr)
{
    snd_ctl_elem_id_t *id = nullptr;
    snd_ctl_elem_value_t *val = nullptr;
    snd_ctl_elem_id_alloca(&id);
    snd_ctl_elem_value_alloca(&val);

    snd_ctl_elem_id_set_interface(id, SND_CTL_ELEM_IFACE_MIXER);
    snd_ctl_elem_id_set_name(id, name);
    snd_ctl_elem_value_set_id(val, id);

    const int err = snd_ctl_elem_read(ctl, val);
    if (err < 0) {
        if (errorOut)
            *errorOut = QString::fromUtf8(snd_strerror(err));
        return false;
    }

    *out = snd_ctl_elem_value_get_boolean(val, 0) != 0;
    return true;
}

inline QString readEnumControlName(snd_ctl_t *ctl, const char *name)
{
    EnumControl ctrl;
    if (!readEnumControl(ctl, name, &ctrl))
        return {};
    if (ctrl.current < 0 || ctrl.current >= ctrl.items.size())
        return {};
    return ctrl.items.at(ctrl.current);
}

inline QString resolveAutoMicProfile(snd_ctl_t *ctl, bool camcorderActive = false)
{
    if (readEnumControlName(ctl, kCtlAmicMux5) == QLatin1String("ADC2"))
        return QStringLiteral("Headset ECNS");

    bool tfaOn = false;
    bool smaOn = false;
    readBoolControl(ctl, kCtlTfaSwitch, &tfaOn);
    readBoolControl(ctl, kCtlSmaSwitch, &smaOn);
    if (!tfaOn && smaOn)
        return QStringLiteral("Handset ECNS");

    if (camcorderActive)
        return QStringLiteral("Camcorder NS");

    return QStringLiteral("Speaker ECNS");
}

inline bool writeEnumControlByName(snd_ctl_t *ctl, const char *ctlName,
                                   const QString &itemName, QString *errorOut = nullptr)
{
    EnumControl ctrl;
    if (!readEnumControl(ctl, ctlName, &ctrl, errorOut))
        return false;
    const int idx = ctrl.items.indexOf(itemName);
    if (idx < 0) {
        if (errorOut)
            *errorOut = QStringLiteral("Unknown item: %1").arg(itemName);
        return false;
    }
    if (ctrl.current == idx)
        return true;
    return writeEnumControl(ctl, ctlName, idx, errorOut);
}

inline void saveSetting(const QString &key, const QString &value)
{
    const QString path = configFilePath();
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSettings settings(path, QSettings::IniFormat);
    settings.setValue(key, value);
    settings.sync();
}

inline QString loadSetting(const QString &key)
{
    QSettings settings(configFilePath(), QSettings::IniFormat);
    return settings.value(key).toString();
}

} // namespace alphaplus::audio
