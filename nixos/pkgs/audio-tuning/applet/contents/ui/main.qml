// SPDX-License-Identifier: GPL-2.0-or-later
import QtQuick
import QtQuick.Layouts
import org.kde.kirigami as Kirigami
import org.kde.plasma.components as PlasmaComponents
import org.kde.plasma.core as PlasmaCore
import org.kde.plasma.plasmoid
import "backend" as Backend

PlasmoidItem {
    id: root

    function displayFilterName(name) {
        if (name === "Minimum Phase Fast")
            return i18n("Minimum Phase Fast (Short)")
        if (name === "Linear Phase Fast")
            return i18n("Linear Phase Fast (Sharp)")
        if (name === "Linear Phase Slow")
            return i18n("Linear Phase Slow (Slow)")
        return name
    }

    function displayProfileName(name) {
        if (name === "stereo")
            return i18n("Stereo (Default)")
        if (name === "boombox")
            return i18n("Boombox (Loud)")
        if (name === "spkphone")
            return i18n("Speakerphone (Voice)")
        if (name === "combo")
            return i18n("Combo")
        if (name === "bypass")
            return i18n("Bypass")
        return name
    }

    Plasmoid.icon: tuning.error ? "dialog-warning" : "audio-card"
    Plasmoid.status: tuning.available ? PlasmaCore.Types.PassiveStatus : PlasmaCore.Types.HiddenStatus
    toolTipMainText: i18n("Audio Tuning")
    toolTipSubText: {
        if (tuning.error)
            return tuning.error
        var parts = []
        if (tuning.digitalFilter >= 0 && tuning.digitalFilter < tuning.digitalFilters.length)
            parts.push(i18n("DAC: %1", displayFilterName(tuning.digitalFilters[tuning.digitalFilter])))
        if (tuning.speakerProfile >= 0 && tuning.speakerProfile < tuning.speakerProfiles.length)
            parts.push(i18n("Speaker: %1", displayProfileName(tuning.speakerProfiles[tuning.speakerProfile])))
        return parts.join(" · ")
    }

    onExpandedChanged: {
        if (root.expanded)
            tuning.refresh()
    }

    // libplasma's ComboBox binds its focus ring to activeFocus instead of
    // visualFocus, leaving a stuck focus outline after touch/click selection.
    component TuningComboBox: PlasmaComponents.ComboBox {
        Layout.fillWidth: true
        focusPolicy: Qt.TabFocus
        hoverEnabled: !Kirigami.Settings.tabletMode
        onActiveFocusChanged: {
            if (activeFocus && !visualFocus)
                focus = false
        }
    }

    fullRepresentation: Item {
        Layout.minimumWidth: Kirigami.Units.gridUnit * 16
        Layout.minimumHeight: contentColumn.implicitHeight + Kirigami.Units.largeSpacing * 2
        Layout.preferredWidth: Kirigami.Units.gridUnit * 18
        Layout.preferredHeight: contentColumn.implicitHeight + Kirigami.Units.largeSpacing * 2

        ColumnLayout {
            id: contentColumn
            anchors {
                fill: parent
                margins: Kirigami.Units.largeSpacing
            }
            spacing: Kirigami.Units.smallSpacing

            Kirigami.Heading {
                Layout.fillWidth: true
                level: 4
                text: i18n("Audio Tuning")
            }

            PlasmaComponents.Label {
                Layout.fillWidth: true
                text: i18n("ES9218P Digital Filter")
                font.bold: true
                visible: tuning.digitalFilters.length > 0
            }

            TuningComboBox {
                id: filterCombo
                visible: tuning.digitalFilters.length > 0
                model: tuning.digitalFilters.map(root.displayFilterName)
                currentIndex: tuning.digitalFilter
                onActivated: function(index) {
                    tuning.setDigitalFilter(index)
                }
            }

            PlasmaComponents.Label {
                Layout.fillWidth: true
                visible: tuning.ampMode.length > 0 || tuning.dacState.length > 0
                opacity: 0.75
                font: Kirigami.Theme.smallFont
                text: {
                    var info = []
                    if (tuning.ampMode.length > 0)
                        info.push(i18n("Gain: %1", tuning.ampMode))
                    if (tuning.dacState.length > 0)
                        info.push(i18n("State: %1", tuning.dacState))
                    return info.join(" · ")
                }
            }

            Kirigami.Separator {
                Layout.fillWidth: true
                Layout.topMargin: Kirigami.Units.smallSpacing
                Layout.bottomMargin: Kirigami.Units.smallSpacing
                visible: tuning.digitalFilters.length > 0 && tuning.speakerProfiles.length > 0
            }

            PlasmaComponents.Label {
                Layout.fillWidth: true
                text: i18n("TFA9872 Speaker Profile")
                font.bold: true
                visible: tuning.speakerProfiles.length > 0
            }

            TuningComboBox {
                id: profileCombo
                visible: tuning.speakerProfiles.length > 0
                model: tuning.speakerProfiles.map(root.displayProfileName)
                currentIndex: tuning.speakerProfile
                onActivated: function(index) {
                    tuning.setSpeakerProfile(index)
                }
            }

            Kirigami.InlineMessage {
                Layout.fillWidth: true
                Layout.topMargin: Kirigami.Units.smallSpacing
                type: Kirigami.MessageType.Error
                visible: tuning.error.length > 0
                text: tuning.error
            }
        }
    }

    Backend.AudioTuning {
        id: tuning
    }
}
