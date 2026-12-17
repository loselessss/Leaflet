import QtQuick 2.15
import QtQuick.Controls 2.15
import QtQuick.Layouts 1.15
import QtQuick.Dialogs 1.3 as Dialogs

ApplicationWindow {
    id: root
    visible: true
    width: 1100; height: 800
    minimumWidth: 720; minimumHeight: 450
    color: "#e6e9ed"
    font.family: "Malgun Gothic"
    readonly property var args: Qt.application.arguments
    readonly property string endpoint: args[args.length-3]
    readonly property bool smoke: args[args.length-1] === "smoke"
    readonly property string version: args[args.length-2]
    property int revision: 0
    property int page: 0
    property int pages: 0
    property real zoom: 1
    property string filename: ""
    property string problem: ""
    property bool opening: false
    property bool firstVisible: true
    property int generation: 0
    property bool rendering: false
    property int smokeStep: 0
    title: (filename ? filename + "  —  " : "") + "Leaflet  [QA " + version + "]"

    function openPdf(path) {
        if (opening) return
        opening = true
        var req = new XMLHttpRequest()
        req.onreadystatechange = function() {
            if (req.readyState !== XMLHttpRequest.DONE) return
            opening = false
            if (req.status !== 200) {
                problem = "PDF를 열 수 없습니다. 파일이나 암호 설정을 확인하세요."
                return
            }
            var info = JSON.parse(req.responseText)
            if (!info.pages) return
            front.source = ""
            back.source = ""
            rendering = false
            revision = info.revision
            pages = info.pages
            filename = info.name
            page = 0
            zoom = 1
            refresh()
        }
        req.open("POST", endpoint + "open")
        req.send(JSON.stringify(path))
    }
    function go(index) {
        if (index < 0 || index >= pages || index === page) return
        page = index
        paper.contentY = 0
        refresh()
    }
    function magnify(factor) {
        zoom = Math.min(8, Math.max(0.25, zoom * factor))
        refresh()
    }
    function refresh() {
        generation++
        if (pages) delay.restart()
    }
    function loadFrame() {
        if (!pages || rendering) return
        var item = firstVisible ? back : front
        item.ticket = generation
        var pixels = Math.min(8192, Math.max(1, Math.ceil(sheet.width * screen.devicePixelRatio)))
        var path = endpoint + "page/" + revision + "/" + page + "/" + pixels
        if (item.source.toString() === path && item.status === Image.Ready) {
            firstVisible = item === front
            return
        }
        rendering = true
        item.source = ""
        item.source = path
    }
    function complete(item) {
        if (item.status !== Image.Ready && item.status !== Image.Error) return
        rendering = false
        if (item.ticket !== generation) { delay.restart(); return }
        if (item.status === Image.Error) {
            problem = "페이지를 표시할 수 없습니다."
            return
        }
        problem = ""
        firstVisible = item === front
        if (smoke) {
            console.log("FRAME", page, item.sourceSize.width, item.sourceSize.height)
            if (smokeStep++ === 0) {
                if (pages > 1) go(1)
                magnify(1.25)
            } else {
                var report = new XMLHttpRequest()
                report.onreadystatechange = function() {
                    if (report.readyState === XMLHttpRequest.DONE) Qt.exit(0)
                }
                report.open("POST", endpoint + "verified")
                report.send("")
            }
        }
    }
    Timer { id: delay; interval: 35; onTriggered: loadFrame() }
    Timer { running: smoke; interval: 20000; onTriggered: Qt.exit(2) }
    Component.onCompleted: openPdf("")
    Dialogs.FileDialog {
        id: picker
        title: "PDF 열기"
        nameFilters: ["PDF 파일 (*.pdf)"]
        onAccepted: openPdf(fileUrl.toString())
    }
    Shortcut { sequence: StandardKey.Open; onActivated: picker.open() }
    Shortcut { sequence: "PgDown"; onActivated: go(page + 1) }
    Shortcut { sequence: "PgUp"; onActivated: go(page - 1) }
    Shortcut { sequence: "Ctrl+0"; onActivated: { zoom = 1; refresh() } }
    Shortcut { sequence: "Ctrl++"; onActivated: magnify(1.25) }
    Shortcut { sequence: "Ctrl+-"; onActivated: magnify(0.8) }
    header: ToolBar {
        height: 56
        background: Rectangle { color: "white" }
        RowLayout {
            anchors.fill: parent; anchors.leftMargin: 18; anchors.rightMargin: 18
            spacing: 8
            Label { text: "Leaflet"; color: "#19665b"; font.pixelSize: 21; font.bold: true }
            ToolButton { text: "PDF 열기"; enabled: !opening; onClicked: picker.open() }
            Item { Layout.fillWidth: true }
            ToolButton { text: "이전"; enabled: page > 0; onClicked: go(page - 1) }
            TextField {
                Layout.preferredWidth: 62; enabled: pages > 0
                horizontalAlignment: TextInput.AlignHCenter
                text: pages ? page + 1 : ""
                validator: IntValidator { bottom: 1; top: root.pages }
                onAccepted: { go(Number(text)-1); focus = false }
            }
            Label { text: "/  " + pages }
            ToolButton { text: "다음"; enabled: page + 1 < pages; onClicked: go(page + 1) }
            Item { Layout.fillWidth: true }
            ToolButton { text: "−"; enabled: pages > 0; onClicked: magnify(0.8) }
            ToolButton { text: Math.round(zoom * 100) + "%"; enabled: pages > 0; onClicked: { zoom = 1; refresh() } }
            ToolButton { text: "+"; enabled: pages > 0; onClicked: magnify(1.25) }
            ToolButton { text: "폭 맞춤"; enabled: pages > 0; onClicked: { zoom = 1; refresh() } }
        }
    }
    Flickable {
        id: paper
        anchors.fill: parent
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        contentWidth: Math.max(width, sheet.width + 40)
        contentHeight: Math.max(height, sheet.height + 40)
        onWidthChanged: if (pages && delay) refresh()
        ScrollBar.vertical: ScrollBar {}
        ScrollBar.horizontal: ScrollBar {}
        Item {
            id: sheet
            x: (paper.contentWidth - width) / 2; y: 20
            width: Math.max(1, paper.width - 48) * zoom
            readonly property size pixels: firstVisible ? front.sourceSize : back.sourceSize
            height: pixels.width > 0 ? width * pixels.height / pixels.width : 0
            Image {
                id: front
                property int ticket: -1
                visible: firstVisible; anchors.fill: parent
                asynchronous: true; cache: false
                onStatusChanged: complete(front)
            }
            Image {
                id: back
                property int ticket: -1
                visible: !firstVisible; anchors.fill: parent
                asynchronous: true; cache: false
                onStatusChanged: complete(back)
            }
        }
        WheelHandler {
            acceptedModifiers: Qt.ControlModifier
            onWheel: { magnify(event.angleDelta.y > 0 ? 1.25 : 0.8); event.accepted = true }
        }
    }
    Column {
        anchors.centerIn: parent; spacing: 15; visible: !pages && !opening
        Label { text: "PDF를 열어 읽기"; font.pixelSize: 24; color: "#203743" }
        Button { text: "파일 선택"; anchors.horizontalCenter: parent.horizontalCenter; onClicked: picker.open() }
    }
    BusyIndicator { anchors.centerIn: parent; running: opening || (rendering && !sheet.height) }
    Label {
        visible: problem !== ""; text: problem; padding: 12; color: "white"
        anchors.bottom: parent.bottom; anchors.horizontalCenter: parent.horizontalCenter
        background: Rectangle { color: "#82332a" }
    }
}
