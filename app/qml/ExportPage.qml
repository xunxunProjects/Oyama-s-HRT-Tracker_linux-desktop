import QtQuick
import QtQuick.Layouts

// Export a backup. Encrypted is the default; plaintext requires an explicit
// toggle and shows the same warning as the CLI.
SubPage {
    id: root
    objectName: "exportPage"
    title: T.t("data.export")
    property string error: ""
    property string message: ""
    property bool plaintext: false

    function run() {
        error = ""
        if (pathField.text.trim() === "") {
            error = T.t("data.path_required")
            return
        }
        if (!app.exportBackup(pathField.text.trim(), root.plaintext,
                              phraseField.text)) {
            error = app.statusKey ? T.t(app.statusKey, app.statusArgs) : app.status
            message = ""
        } else {
            message = T.t("data.exported", [pathField.text.trim()])
        }
    }

    UiText {
        Layout.fillWidth: true
        Layout.topMargin: 8
        text: T.t("data.export_note")
        size: Theme.caption
        color: Theme.textMuted
        wrapMode: Text.Wrap
        lineHeightMode: Text.ProportionalHeight
        lineHeight: 1.0
    }

    UiText {
        Layout.fillWidth: true
        Layout.topMargin: 24
        text: T.t("data.path")
        size: Theme.caption
        color: Theme.textMuted
    }

    AppTextField {
        id: pathField
        Layout.fillWidth: true
        placeholderText: T.t("data.path_placeholder")
        Component.onCompleted: text = app.defaultBackupPath(!root.plaintext)
    }

    SettingsRow {
        Layout.topMargin: 20
        title: T.t("data.plaintext")
        description: T.t("data.plaintext_desc")
        value: root.plaintext ? T.t("data.on") : T.t("data.off")
        onClicked: {
            const oldDefault = app.defaultBackupPath(!root.plaintext)
            root.plaintext = !root.plaintext
            if (pathField.text === oldDefault)
                pathField.text = app.defaultBackupPath(!root.plaintext)
            root.message = ""
        }
    }

    UiText {
        Layout.fillWidth: true
        Layout.topMargin: 12
        visible: root.plaintext
        text: T.t("data.plaintext_warning")
        size: Theme.caption
        color: Theme.danger
        wrapMode: Text.Wrap
        lineHeightMode: Text.ProportionalHeight
        lineHeight: 1.0
    }

    UiText {
        Layout.fillWidth: true
        Layout.topMargin: 24
        visible: !root.plaintext
        text: T.t("data.phrase")
        size: Theme.caption
        color: Theme.textMuted
    }

    AppTextField {
        id: phraseField
        Layout.fillWidth: true
        visible: !root.plaintext
        echoMode: TextInput.Password
        placeholderText: T.t("data.phrase_placeholder")
    }

    UiText {
        Layout.fillWidth: true
        Layout.topMargin: 12
        visible: root.error !== ""
        text: root.error
        size: Theme.caption
        color: Theme.danger
        wrapMode: Text.Wrap
    }

    UiText {
        Layout.fillWidth: true
        Layout.topMargin: 12
        visible: root.message !== ""
        text: root.message
        size: Theme.caption
        color: Theme.textMuted
        wrapMode: Text.Wrap
    }

    AppButton {
        Layout.fillWidth: true
        Layout.topMargin: 24
        text: T.t("btn.export")
        enabled: app.vaultState === "unlocked"
        onClicked: root.run()
    }
}
