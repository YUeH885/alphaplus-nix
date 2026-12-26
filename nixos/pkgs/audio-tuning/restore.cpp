// SPDX-License-Identifier: GPL-2.0-or-later
#include <QCoreApplication>
#include <QFileInfo>
#include <QTextStream>

#include "audio-tuning-alsa.hpp"

using namespace alphaplus::audio;

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QTextStream errStream(stderr);

    const QString savedFilter = loadSetting(QStringLiteral("digitalFilter"));
    const QString savedProfile = loadSetting(QStringLiteral("speakerProfile"));
    const QString savedMicProfile = loadSetting(QStringLiteral("micProfile"));
    if (savedFilter.isEmpty() && savedProfile.isEmpty() && savedMicProfile.isEmpty())
        return 0;

    AlsaCtlHandle ctl;
    if (!ctl.isOpen()) {
        errStream << "alphaplus-audio-tuning-restore: failed to open " << kCardName
                  << ": " << snd_strerror(ctl.error()) << '\n';
        return 1;
    }

    int rc = 0;
    if (!savedFilter.isEmpty()) {
        QString err;
        if (!writeEnumControlByName(ctl.get(), kCtlDigitalFilter, savedFilter, &err)) {
            errStream << "alphaplus-audio-tuning-restore: failed to restore filter '"
                      << savedFilter << "': " << err << '\n';
            rc = 1;
        }
    }
    if (!savedProfile.isEmpty()) {
        QString err;
        if (!writeEnumControlByName(ctl.get(), kCtlSpeakerProfile, savedProfile, &err)) {
            errStream << "alphaplus-audio-tuning-restore: failed to restore profile '"
                      << savedProfile << "': " << err << '\n';
            rc = 1;
        }
    }
    if (!savedMicProfile.isEmpty()) {
        QString err;
        if (!writeEnumControlByName(ctl.get(), kCtlMicProfile, savedMicProfile, &err)) {
            errStream << "alphaplus-audio-tuning-restore: failed to restore mic profile '"
                      << savedMicProfile << "': " << err << '\n';
            rc = 1;
        }
    }
    return rc;
}
