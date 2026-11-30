import QtQuick
import QtQuick.Window

Window {
    width: 560
    height: 190
    visible: false
    property string modeLabel: "默认 Qt"
    title: "WinShun IME Probe · Qt Quick"

    Rectangle {
        anchors.fill: parent
        color: "#f5f6f8"
        Text {
            x: 24
            y: 20
            text: "Qt Quick TextInput · " + modeLabel
            color: "#20242b"
            font.pixelSize: 16
        }
        Rectangle {
            x: 24
            y: 58
            width: parent.width - 48
            height: 48
            color: "white"
            border.color: "#8793a5"
            radius: 4
            TextInput {
                objectName: "probeField"
                anchors.fill: parent
                anchors.margins: 10
                verticalAlignment: TextInput.AlignVCenter
                font.pixelSize: 18
                color: "#20242b"
                focus: true
                readOnly: false
                selectByMouse: true
                clip: true
            }
        }
        Text {
            x: 24
            y: 126
            text: "直接编辑此字段；日志仅记录长度与状态。关闭任一窗口退出。"
            color: "#515d6f"
            font.pixelSize: 13
        }
    }
}
