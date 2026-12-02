// SPDX-License-Identifier: GPL-2.0-or-later
import QtQuick
import QtQuick.Controls as Controls
import QtQuick.Layouts
import org.kde.kirigami as Kirigami
import org.kde.plasma.components as PlasmaComponents
import org.kde.plasma.core as PlasmaCore
import org.kde.plasma.plasmoid
import "backend" as Backend

PlasmoidItem {
    id: root

    readonly property string brightnessIcon: brightness.active
        ? "alphaplus-auto-brightness-active-symbolic"
        : "alphaplus-auto-brightness-inactive-symbolic"
    readonly property string label: !brightness.available ? i18n("Automatic brightness unavailable")
        : brightness.active ? i18n("Disable automatic brightness") : i18n("Enable automatic brightness")

    Plasmoid.icon: brightness.error ? "dialog-warning" : brightnessIcon
    Plasmoid.status: brightness.active ? PlasmaCore.Types.ActiveStatus : PlasmaCore.Types.PassiveStatus
    Plasmoid.onActivated: brightness.toggle()
    activationTogglesExpanded: false
    toolTipMainText: label
    toolTipSubText: brightness.error
    preferredRepresentation: compactRepresentation
    compactRepresentation: toggle
    fullRepresentation: toggle

    Component {
        id: toggle

        PlasmaComponents.ToolButton {
            Layout.minimumWidth: Kirigami.Units.iconSizes.small
            Layout.minimumHeight: Kirigami.Units.iconSizes.small
            display: Controls.AbstractButton.IconOnly
            icon.name: Plasmoid.icon
            text: root.label
            enabled: brightness.available && !brightness.busy
            Controls.ToolTip.visible: hovered
            Controls.ToolTip.text: brightness.error || root.label
            onClicked: brightness.toggle()
        }
    }

    Backend.AutomaticBrightnessControl {
        id: brightness
    }
}
