import QtQuick
import QtQuick.Layouts

// Preview a backup, then import it. Plaintext files need an explicit
// acknowledgement; encrypted files need their backup phrase.
SubPage {
    id: root
    objectName: "importPage"
    title: T.t("data.import")
    property string error: ""
    property bool plaintext: false
    property var preview: null

    function reset() {
        preview = null
        error = ""
    }

    function runPreview() {
        reset()
        if (pathField.text.trim() === "") {
            error = T.t("data.path_required")
            return
        }
        const encrypted = app.backupFileIsEncrypted(pathField.text.trim())
        if (!encrypted && !root.plaintext) {
            error = T.t("data.plaintext_required")
            return
        }
        preview = app.previewBackup(pathField.text.trim(), phraseField.text)
        if (!preview.ok)
            error = preview.errors && preview.errors.length > 0
                    ? preview.errors.join(" ") : T.t("data.preview_failed")
    }

    function runImport() {
        error = ""
        if (!preview || !preview.ok) {
            error = T.t("data.preview_first")
            return
        }
        const result = app.importBackup(pathField.text.trim(), phraseField.text)
        if (!result.applied) {
            error = result.errors && result.errors.length > 0
                    ? result.errors.join(" ") : T.t("data.import_failed")
            return
        }
        preview = result
    }

    UiText {
        Layout.fillWidth: true
        Layout.topMargin: 8
        text: T.t("data.import_note")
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
        placeholderText: T.t("data.import_path_placeholder")
        onTextChanged: root.reset()
    }

    AppTextField {
        id: phraseField
        Layout.fillWidth: true
        Layout.topMargin: 16
        echoMode: TextInput.Password
        placeholderText: T.t("data.backup_phrase_placeholder")
        onTextChanged: root.reset()
    }

    SettingsRow {
        Layout.topMargin: 20
        title: T.t("data.plaintext")
        description: T.t("data.plaintext_import_desc")
        value: root.plaintext ? T.t("data.on") : T.t("data.off")
        onClicked: {
            root.plaintext = !root.plaintext
            root.reset()
        }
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

    AppButton {
        Layout.fillWidth: true
        Layout.topMargin: 20
        text: T.t("btn.preview")
        enabled: app.vaultState === "unlocked"
        onClicked: root.runPreview()
    }

    ColumnLayout {
        Layout.fillWidth: true
        Layout.topMargin: 20
        visible: root.preview && root.preview.ok
        spacing: 4

        UiText {
            text: T.t("data.preview_title")
            font.weight: Font.Medium
        }

        Repeater {
            model: root.preview && root.preview.counts
                   ? Object.keys(root.preview.counts) : []
            delegate: UiText {
                Layout.fillWidth: true
                text: {
                    if (!root.preview || !root.preview.counts)
                        return ""
                    const count = root.preview.counts[modelData]
                    return T.t("mode." + modelData) + ": " +
                           count.events + " " + T.t("data.events") + ", " +
                           count.labResults + " " + T.t("data.lab") + ", " +
                           count.deletions + " " + T.t("data.deletions")
                }
                size: Theme.caption
                color: Theme.textMuted
            }
        }

        UiText {
            Layout.fillWidth: true
            visible: root.preview && root.preview.stats &&
                     (root.preview.stats.added + root.preview.stats.updated +
                      root.preview.stats.skipped + root.preview.stats.removed) > 0
            text: root.preview
                  ? T.t("data.stats", [root.preview.stats.added,
                                       root.preview.stats.updated,
                                       root.preview.stats.skipped,
                                       root.preview.stats.removed])
                  : ""
            size: Theme.caption
            color: Theme.textMuted
            wrapMode: Text.Wrap
        }

        UiText {
            Layout.fillWidth: true
            visible: root.preview && root.preview.blocked &&
                     root.preview.blocked.length > 0
            text: T.t("data.blocked") + " " + (root.preview
                  ? root.preview.blocked.join(", ") : "")
            size: Theme.caption
            color: Theme.danger
            wrapMode: Text.Wrap
        }

        UiText {
            Layout.fillWidth: true
            visible: root.preview && root.preview.issues &&
                     root.preview.issues.length > 0
            text: T.t("data.issues") + " " + root.preview.issues.join(" ")
            size: Theme.caption
            color: Theme.danger
            wrapMode: Text.Wrap
        }

        UiText {
            Layout.fillWidth: true
            visible: root.preview && root.preview.missing &&
                     root.preview.missing.length > 0
            text: T.t("data.missing") + " " + root.preview.missing.join(" ")
            size: Theme.caption
            color: Theme.danger
            wrapMode: Text.Wrap
        }

        UiText {
            Layout.fillWidth: true
            visible: root.preview && root.preview.removedIds &&
                     root.preview.removedIds.length > 0
            text: T.t("data.removed_ids") + " " +
                  root.preview.removedIds.length
            size: Theme.caption
            color: Theme.danger
            wrapMode: Text.Wrap
        }

        UiText {
            Layout.fillWidth: true
            visible: root.preview && root.preview.applied === true
            text: root.preview
                  ? T.t("data.imported", [root.preview.stats.added,
                                          root.preview.stats.updated,
                                          root.preview.stats.skipped,
                                          root.preview.stats.removed])
                  : ""
            size: Theme.caption
            color: Theme.textMuted
            wrapMode: Text.Wrap
        }
    }

    AppButton {
        Layout.fillWidth: true
        Layout.topMargin: 20
        text: T.t("btn.import")
        enabled: app.vaultState === "unlocked" && root.preview &&
                 root.preview.ok
        onClicked: root.runImport()
    }
}
