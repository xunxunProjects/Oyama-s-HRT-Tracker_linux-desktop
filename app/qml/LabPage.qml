import QtQuick
import QtQuick.Layouts

// Lab results are read-only in this milestone: they arrive through backup
// import or legacy migration. Editing follows with the lab form.
SubPage {
    id: root
    objectName: "labPage"
    title: T.t("data.lab")

    UiText {
        Layout.fillWidth: true
        Layout.topMargin: 8
        text: T.t("data.lab_readonly")
        size: Theme.caption
        color: Theme.textMuted
        wrapMode: Text.Wrap
        lineHeightMode: Text.ProportionalHeight
        lineHeight: 1.0
    }

    UiText {
        Layout.fillWidth: true
        Layout.topMargin: 32
        visible: app.labResults.length === 0
        text: T.t("data.lab_empty")
        color: Theme.textMuted
        wrapMode: Text.Wrap
    }

    Repeater {
        model: app.labResults
        delegate: SettingsRow {
            Layout.fillWidth: true
            clickable: false
            title: modelData.timeLabel
            description: modelData.assay !== "" ? modelData.assay
                                                 : T.t("data.lab")
            value: Number(modelData.value).toFixed(2) + " " + modelData.unit
        }
    }
}
