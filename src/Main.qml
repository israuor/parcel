import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

ApplicationWindow {
    id: win
    width: 980
    height: 660
    minimumWidth: 680
    minimumHeight: 440
    visible: true
    title: "Parcel"
    color: theme.background

    Material.theme: theme.light ? Material.Light : Material.Dark
    Material.accent: theme.accent
    Material.background: theme.background
    Material.foreground: theme.foreground

    readonly property bool rightToLeft: Qt.application.layoutDirection === Qt.RightToLeft
    readonly property color muted: theme.colors.dark_foreground || theme.foreground
    readonly property color panel: theme.colors.dark_background || theme.background

    // The selection follows the tracking number, not the row, because a
    // refresh re-sorts the list underneath it.
    property string selectedNumber: ""
    // The main view or the archive: which list the left pane shows.
    property bool showArchive: false
    readonly property var currentList: showArchive ? backend.archived : backend.parcels
    // Rows keep a picture's space when any parcel in the list has one.
    readonly property bool listHasPictures: currentList.some(p => !!p.imageFile)
    onShowArchiveChanged: select(0)
    readonly property var selected: {
        const list = win.showArchive ? backend.archived : backend.parcels
        for (let i = 0; i < list.length; ++i)
            if (list[i].number === selectedNumber)
                return list[i]
        return null
    }

    function select(index) {
        const list = win.showArchive ? backend.archived : backend.parcels
        if (list.length === 0) {
            selectedNumber = ""
            return
        }
        const i = Math.max(0, Math.min(list.length - 1, index))
        selectedNumber = list[i].number
        parcelList.currentIndex = i
    }
    function indexOfSelected() {
        const list = win.showArchive ? backend.archived : backend.parcels
        for (let i = 0; i < list.length; ++i)
            if (list[i].number === selectedNumber)
                return i
        return -1
    }

    Connections {
        target: backend
        function onParcelsChanged() {
            const i = win.indexOfSelected()
            if (i >= 0)
                parcelList.currentIndex = i
            else
                win.select(parcelList.currentIndex)
        }
    }
    Component.onCompleted: select(0)

    // An order without a tracking number has no tracking page of its own:
    // open the shop's page for it instead.
    function openSelected() {
        if (selected)
            backend.openParcel(selected)
    }
    // Tracked under its order number until a tracking number takes its place.
    function isOrder(parcel) {
        return !!(parcel && (parcel.unshipped || parcel.untracked))
    }
    // A package with several orders says so: its first item, and how many more.
    function title(parcel) {
        const name = parcel.name || parcel.number
        const items = parcel.items || []
        return items.length > 1 ? qsTr("%1 + %2 more").arg(name).arg(items.length - 1) : name
    }
    function addTrackingNumber() {
        if (isOrder(selected) && !showArchive)
            addDialog.openFor(selected)
    }

    // Archives the selected parcel, or restores it in the archive, and keeps
    // the selection on the row below it.
    function toggleArchive() {
        if (!selected)
            return
        const at = indexOfSelected()
        backend.archive(selected.number, !showArchive)
        select(at)
    }

    function statusText(status) {
        switch (status) {
        case "transit": return qsTr("On the way")
        case "pickup": return qsTr("Ready for pickup")
        case "delivered": return qsTr("Delivered")
        case "problem": return qsTr("Needs attention")
        default: return qsTr("Waiting for scans")
        }
    }
    function statusColor(status) {
        switch (status) {
        case "transit": return theme.colors.blue || theme.accent
        case "pickup": return theme.colors.yellow || theme.accent
        case "delivered": return theme.colors.green || theme.accent
        case "problem": return theme.colors.red || theme.accent
        default: return win.muted
        }
    }
    function sourceText(source) {
        switch (source) {
        case "aliexpress": return "AliExpress"
        case "amazon": return "Amazon"
        case "iherb": return "iHerb"
        default: return qsTr("Added by hand")
        }
    }
    function when(iso) {
        // Re-read on a language switch, so the date follows it.
        void translator.language
        if (!iso)
            return ""
        const date = new Date(iso)
        return isNaN(date) ? iso : date.toLocaleString(Qt.locale(), Locale.ShortFormat)
    }

    // Single-key shortcuts are off while a dialog has the keyboard.
    readonly property bool typing: addDialog.opened || removeDialog.opened
    Shortcut { sequence: "?"; enabled: !win.typing; onActivated: help.opened ? help.close() : help.open() }
    Shortcut { sequence: "Q"; enabled: !win.typing; onActivated: Qt.quit() }
    Shortcut { sequence: "A"; enabled: !win.typing; onActivated: addDialog.openFor(null) }
    Shortcut { sequence: "T"; enabled: !win.typing && win.isOrder(win.selected) && !win.showArchive; onActivated: win.addTrackingNumber() }
    Shortcut { sequence: "L"; enabled: !win.typing; onActivated: backend.openLog() }
    Shortcut { sequence: "U"; enabled: !win.typing && !backend.updating; onActivated: backend.updateTracking() }
    Shortcut { sequence: "R"; enabled: !win.typing && !backend.refreshing; onActivated: backend.refresh() }
    Shortcut { sequence: "G"; enabled: !win.typing && !backend.mailConnected && !backend.mailConnecting; onActivated: backend.connectMail() }
    Shortcut { sequence: "Escape"; enabled: !win.typing && backend.refreshing; onActivated: backend.cancelRefresh() }
    Shortcut { sequence: "Up"; enabled: !win.typing; onActivated: win.select(parcelList.currentIndex - 1) }
    Shortcut { sequence: "Down"; enabled: !win.typing; onActivated: win.select(parcelList.currentIndex + 1) }
    Shortcut { sequence: "O"; enabled: !win.typing && win.selected !== null; onActivated: win.openSelected() }
    Shortcut { sequence: "C"; enabled: !win.typing && win.selected !== null; onActivated: backend.copy(win.selected.number) }
    Shortcut { sequence: "E"; enabled: !win.typing && win.selected !== null; onActivated: win.toggleArchive() }
    Shortcut { sequence: "Tab"; enabled: !win.typing; onActivated: win.showArchive = !win.showArchive }
    Shortcut { sequence: "Delete"; enabled: !win.typing && win.selected !== null; onActivated: removeDialog.open() }

    // A button whose caption reads on the accent: Material colors a
    // highlighted button's caption by its own rule.
    component AccentButton: Button {
        id: accentButton
        highlighted: true
        focusPolicy: Qt.NoFocus
        Material.roundedScale: theme.radius
        contentItem: Label {
            text: accentButton.text
            font: accentButton.font
            color: theme.accentForeground
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }
    }

    component Chip: Rectangle {
        property alias text: chipLabel.text
        property color tint: win.muted
        implicitWidth: chipLabel.implicitWidth + 16
        implicitHeight: chipLabel.implicitHeight + 6
        radius: Math.min(4, theme.radius)
        color: Qt.rgba(tint.r, tint.g, tint.b, 0.16)
        Label {
            id: chipLabel
            anchors.centerIn: parent
            color: parent.tint
            font.pixelSize: 12
            font.bold: true
        }
    }

    Item {
        anchors.fill: parent
        LayoutMirroring.enabled: win.rightToLeft
        LayoutMirroring.childrenInherit: true

        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            // The top bar: the refresh's progress, and the two actions.
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 60
                color: win.panel

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 20
                    anchors.rightMargin: 12
                    spacing: 12

                    TabBar {
                        id: tabs
                        objectName: "tabs"
                        Layout.alignment: Qt.AlignBottom
                        currentIndex: win.showArchive ? 1 : 0
                        background: null
                        TabButton {
                            text: qsTr("Parcels")
                            width: implicitWidth
                            focusPolicy: Qt.NoFocus
                            font.bold: true
                            onClicked: win.showArchive = false
                        }
                        TabButton {
                            objectName: "archiveTab"
                            text: backend.archived.length > 0 ? qsTr("Archive (%1)").arg(backend.archived.length) : qsTr("Archive")
                            width: implicitWidth
                            focusPolicy: Qt.NoFocus
                            font.bold: true
                            onClicked: win.showArchive = true
                        }
                    }
                    BusyIndicator {
                        Layout.preferredWidth: 28
                        Layout.preferredHeight: 28
                        visible: backend.refreshing || backend.updating
                        running: visible
                    }
                    Label {
                        objectName: "status"
                        Layout.fillWidth: true
                        elide: Text.ElideRight
                        color: win.muted
                        text: backend.progress !== "" ? backend.progress
                              : backend.lastRefresh !== "" ? qsTr("Last checked %1").arg(win.when(backend.lastRefresh))
                              : qsTr("Not checked yet")
                    }
                    Button {
                        text: qsTr("Add")
                        flat: true
                        focusPolicy: Qt.NoFocus
                        Material.roundedScale: theme.radius
                        onClicked: addDialog.openFor(null)
                    }
                    Button {
                        objectName: "gmailButton"
                        text: qsTr("Connect Gmail")
                        flat: true
                        visible: !backend.mailConnected
                        enabled: !backend.mailConnecting
                        focusPolicy: Qt.NoFocus
                        Material.roundedScale: theme.radius
                        onClicked: backend.connectMail()
                    }
                    Button {
                        objectName: "updateButton"
                        text: qsTr("Update")
                        flat: true
                        enabled: !backend.updating
                        focusPolicy: Qt.NoFocus
                        Material.roundedScale: theme.radius
                        onClicked: backend.updateTracking()
                    }
                    AccentButton {
                        objectName: "refreshButton"
                        text: backend.refreshing ? qsTr("Stop") : qsTr("Refresh with Claude")
                        onClicked: backend.refreshing ? backend.cancelRefresh() : backend.refresh()
                    }
                }
            }

            // What went wrong, in the window.
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: errorLabel.implicitHeight + 16
                visible: backend.error !== ""
                color: Qt.rgba(win.statusColor("problem").r, win.statusColor("problem").g, win.statusColor("problem").b, 0.18)
                Label {
                    id: errorLabel
                    objectName: "error"
                    anchors.fill: parent
                    anchors.leftMargin: 20
                    anchors.rightMargin: 20
                    verticalAlignment: Text.AlignVCenter
                    wrapMode: Text.Wrap
                    text: backend.error
                    color: win.statusColor("problem")
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: 0

                // The list of parcels.
                Rectangle {
                    Layout.preferredWidth: 340
                    Layout.fillHeight: true
                    color: theme.colors.lighter_background || theme.background

                    ListView {
                        id: parcelList
                        objectName: "list"
                        anchors.fill: parent
                        anchors.margins: 8
                        clip: true
                        spacing: 2
                        model: win.currentList
                        boundsBehavior: Flickable.StopAtBounds
                        ScrollBar.vertical: ScrollBar {}

                        delegate: Rectangle {
                            id: row
                            required property int index
                            required property var modelData
                            width: ListView.view.width
                            height: 60
                            radius: Math.min(4, theme.radius)
                            color: modelData.number === win.selectedNumber ? theme.colors.selection || theme.accent : "transparent"
                            opacity: modelData.status === "delivered" ? 0.6 : 1

                            Rectangle {
                                id: dot
                                width: 10
                                height: 10
                                radius: 5
                                anchors.left: parent.left
                                anchors.leftMargin: 12
                                anchors.verticalCenter: parent.verticalCenter
                                color: win.statusColor(row.modelData.status)
                            }
                            // The item's picture, from the shop's email.
                            Rectangle {
                                id: thumb
                                objectName: "thumbnail"
                                visible: win.listHasPictures
                                width: visible ? 40 : 0
                                height: 40
                                radius: Math.min(4, theme.radius)
                                color: row.modelData.imageFile ? "white" : Qt.rgba(win.muted.r, win.muted.g, win.muted.b, 0.12)
                                clip: true
                                anchors.left: dot.right
                                anchors.leftMargin: visible ? 10 : 0
                                anchors.verticalCenter: parent.verticalCenter
                                Image {
                                    anchors.fill: parent
                                    anchors.margins: 2
                                    source: row.modelData.imageFile || ""
                                    fillMode: Image.PreserveAspectFit
                                    asynchronous: true
                                    smooth: true
                                    sourceSize.width: 80
                                    sourceSize.height: 80
                                }
                            }
                            ColumnLayout {
                                anchors.left: thumb.right
                                anchors.right: parent.right
                                anchors.leftMargin: 12
                                anchors.rightMargin: 12
                                anchors.verticalCenter: parent.verticalCenter
                                spacing: 2
                                Label {
                                    Layout.fillWidth: true
                                    text: win.title(row.modelData)
                                    font.bold: true
                                    elide: Text.ElideRight
                                }
                                Label {
                                    Layout.fillWidth: true
                                    text: row.modelData.unshipped ? qsTr("Not shipped yet")
                                          : row.modelData.summary || win.statusText(row.modelData.status)
                                    color: win.muted
                                    font.pixelSize: 12
                                    elide: Text.ElideRight
                                }
                            }
                            MouseArea {
                                anchors.fill: parent
                                onClicked: win.select(row.index)
                                onDoubleClicked: { win.select(row.index); win.openSelected() }
                            }
                        }
                    }

                    Label {
                        objectName: "empty"
                        anchors.fill: parent
                        anchors.margins: 32
                        visible: parcelList.count === 0
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                        wrapMode: Text.Wrap
                        color: win.muted
                        text: win.showArchive ? qsTr("Nothing archived yet.\nPress E on a delivered parcel to move it here.")
                              : qsTr("No parcels yet.\nPress G to read your AliExpress and Amazon orders from Gmail, R to have Claude fetch AliExpress ones, or A to add a tracking number.")
                    }
                }

                // The selected parcel.
                Item {
                    Layout.fillWidth: true
                    Layout.fillHeight: true

                    Label {
                        anchors.centerIn: parent
                        visible: win.selected === null
                        text: qsTr("Pick a parcel to see its journey")
                        color: win.muted
                    }

                    ColumnLayout {
                        anchors.fill: parent
                        anchors.margins: 28
                        spacing: 10
                        visible: win.selected !== null

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 18
                            Rectangle {
                                objectName: "detailImage"
                                visible: !!(win.selected && win.selected.imageFile)
                                Layout.preferredWidth: 96
                                Layout.preferredHeight: 96
                                Layout.alignment: Qt.AlignTop
                                radius: Math.min(6, theme.radius)
                                color: "white"
                                clip: true
                                Image {
                                    anchors.fill: parent
                                    anchors.margins: 4
                                    source: win.selected && win.selected.imageFile ? win.selected.imageFile : ""
                                    fillMode: Image.PreserveAspectFit
                                    asynchronous: true
                                    smooth: true
                                    sourceSize.width: 192
                                    sourceSize.height: 192
                                }
                            }
                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 10
                                Label {
                                    objectName: "detailName"
                                    Layout.fillWidth: true
                                    text: win.selected ? win.title(win.selected) : ""
                                    font.pixelSize: 26
                                    font.bold: true
                                    elide: Text.ElideRight
                                }
                                Label {
                                    Layout.fillWidth: true
                                    text: !win.selected ? "" : !win.isOrder(win.selected)
                                  ? (win.selected.formerNumbers && win.selected.formerNumbers.length
                                     ? qsTr("%1, earlier %2").arg(win.selected.number).arg(win.selected.formerNumbers.join(", "))
                                     : win.selected.number)
                                          : win.selected.source === "amazon" ? qsTr("Amazon order %1").arg(win.selected.order)
                                          : win.selected.source === "iherb" ? qsTr("iHerb order %1").arg(win.selected.order)
                                          : qsTr("AliExpress order %1").arg(win.selected.order)
                                    font.family: "monospace"
                                    color: win.muted
                                    elide: Text.ElideRight
                                }
                                Flow {
                                    Layout.fillWidth: true
                                    spacing: 8
                                    Chip {
                                        text: win.selected ? (win.selected.unshipped ? qsTr("Not shipped yet") : win.statusText(win.selected.status)) : ""
                                        tint: win.selected ? win.statusColor(win.selected.status) : win.muted
                                    }
                                    Chip { text: win.selected ? win.sourceText(win.selected.source) : "" }
                                    Chip {
                                        visible: !!(win.selected && win.selected.carrier)
                                        text: win.selected && win.selected.carrier ? win.selected.carrier : ""
                                    }
                                    Chip {
                                        visible: !!(win.selected && win.selected.eta)
                                        text: win.selected && win.selected.eta ? qsTr("Expected %1").arg(win.selected.eta) : ""
                                        tint: theme.accent
                                    }
                                }
                            }
                        }
                        Label {
                            Layout.fillWidth: true
                            Layout.topMargin: 6
                            visible: text !== ""
                            text: win.selected && win.selected.summary ? win.selected.summary : ""
                            wrapMode: Text.Wrap
                            font.pixelSize: 15
                        }
                        Label {
                            Layout.fillWidth: true
                            visible: !!(win.selected && win.selected.updated)
                            text: win.selected && win.selected.updated ? qsTr("Updated %1").arg(win.when(win.selected.updated)) : ""
                            color: win.muted
                            font.pixelSize: 12
                        }

                        // What is in the package, when it holds several orders.
                        GridView {
                            id: items
                            objectName: "items"
                            Layout.fillWidth: true
                            Layout.topMargin: 6
                            // Three rows at most, so the journey keeps its
                            // room; more of them scroll.
                            Layout.preferredHeight: Math.min(3, Math.ceil(count / columns)) * cellHeight
                            readonly property int columns: width >= 480 ? 2 : 1
                            visible: count > 1
                            clip: true
                            boundsBehavior: Flickable.StopAtBounds
                            cellWidth: Math.floor(width / columns)
                            cellHeight: 48
                            model: win.selected && win.selected.items ? win.selected.items : []
                            ScrollBar.vertical: ScrollBar {}
                            delegate: Item {
                                id: itemCell
                                required property var modelData
                                width: GridView.view.cellWidth
                                height: GridView.view.cellHeight
                                Rectangle {
                                    id: itemPicture
                                    width: 40
                                    height: 40
                                    radius: Math.min(4, theme.radius)
                                    color: itemCell.modelData.imageFile ? "white" : Qt.rgba(win.muted.r, win.muted.g, win.muted.b, 0.12)
                                    clip: true
                                    anchors.left: parent.left
                                    anchors.verticalCenter: parent.verticalCenter
                                    Image {
                                        anchors.fill: parent
                                        anchors.margins: 2
                                        source: itemCell.modelData.imageFile || ""
                                        fillMode: Image.PreserveAspectFit
                                        asynchronous: true
                                        smooth: true
                                        sourceSize.width: 80
                                        sourceSize.height: 80
                                    }
                                }
                                Label {
                                    anchors.left: itemPicture.right
                                    anchors.right: parent.right
                                    anchors.leftMargin: 10
                                    anchors.rightMargin: 10
                                    anchors.verticalCenter: parent.verticalCenter
                                    text: itemCell.modelData.name || itemCell.modelData.order || ""
                                    elide: Text.ElideRight
                                }
                            }
                        }

                        // The journey, newest first.
                        ListView {
                            id: events
                            objectName: "events"
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            Layout.topMargin: 8
                            clip: true
                            boundsBehavior: Flickable.StopAtBounds
                            model: win.selected && win.selected.events ? win.selected.events : []
                            ScrollBar.vertical: ScrollBar {}
                            delegate: Item {
                                id: eventRow
                                required property int index
                                required property var modelData
                                width: ListView.view.width
                                height: eventText.implicitHeight + 22

                                Rectangle {
                                    id: eventDot
                                    width: 9
                                    height: 9
                                    radius: 4.5
                                    // Anchored, not placed by x, so the
                                    // timeline mirrors in right-to-left languages.
                                    anchors.left: parent.left
                                    anchors.leftMargin: 4
                                    anchors.top: parent.top
                                    anchors.topMargin: 6
                                    color: eventRow.index === 0 ? theme.accent : win.muted
                                }
                                Rectangle {
                                    anchors.horizontalCenter: eventDot.horizontalCenter
                                    anchors.top: parent.top
                                    anchors.topMargin: 17
                                    width: 1
                                    height: parent.height - 13
                                    visible: eventRow.index < events.count - 1
                                    color: win.muted
                                    opacity: 0.5
                                }
                                ColumnLayout {
                                    id: eventText
                                    anchors.left: eventDot.right
                                    anchors.right: parent.right
                                    anchors.leftMargin: 14
                                    spacing: 2
                                    Label {
                                        Layout.fillWidth: true
                                        text: eventRow.modelData.text || ""
                                        wrapMode: Text.Wrap
                                    }
                                    Label {
                                        Layout.fillWidth: true
                                        text: [eventRow.modelData.time, eventRow.modelData.place].filter(s => !!s).join("  ·  ")
                                        color: win.muted
                                        font.pixelSize: 12
                                        elide: Text.ElideRight
                                    }
                                }
                            }
                            Label {
                                anchors.centerIn: parent
                                visible: events.count === 0
                                text: win.showArchive ? qsTr("No tracking events.")
                                      : win.selected && win.selected.untracked && win.selected.source === "amazon" ? qsTr("No tracking number yet. When the carrier sends one, press T to add it.")
                                      : win.selected && win.selected.untracked ? qsTr("Shipped, but no tracking number yet. It comes in a later email from the shop, or press T to add it.")
                                      : qsTr("No tracking events yet. Press U to update, or R to have Claude look.")
                                color: win.muted
                            }
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
                            AccentButton {
                                text: win.selected && !win.selected.link && win.isOrder(win.selected) ? qsTr("Open order") : qsTr("Open tracking page")
                                onClicked: win.openSelected()
                            }
                            Button {
                                objectName: "trackingNumberButton"
                                visible: win.isOrder(win.selected) && !win.showArchive
                                text: qsTr("Add tracking number")
                                flat: true
                                focusPolicy: Qt.NoFocus
                                Material.roundedScale: theme.radius
                                onClicked: win.addTrackingNumber()
                            }
                            Button {
                                visible: !win.isOrder(win.selected)
                                text: qsTr("Copy number")
                                flat: true
                                focusPolicy: Qt.NoFocus
                                Material.roundedScale: theme.radius
                                onClicked: backend.copy(win.selected.number)
                            }
                            Item { Layout.fillWidth: true }
                            Button {
                                objectName: "archiveButton"
                                text: win.showArchive ? qsTr("Restore") : qsTr("Move to archive")
                                flat: true
                                focusPolicy: Qt.NoFocus
                                Material.roundedScale: theme.radius
                                onClicked: win.toggleArchive()
                            }
                            Button {
                                text: qsTr("Remove")
                                flat: true
                                focusPolicy: Qt.NoFocus
                                Material.roundedScale: theme.radius
                                Material.foreground: win.statusColor("problem")
                                onClicked: removeDialog.open()
                            }
                        }
                    }
                }
            }
        }
    }

    Dialog {
        id: addDialog
        objectName: "addDialog"
        anchors.centerIn: Overlay.overlay
        modal: true
        title: order ? qsTr("Tracking number for %1").arg(orderName) : qsTr("Add a parcel")
        // The order the number is for, when there is one: the number takes
        // its place instead of being listed beside it.
        property string order: ""
        property string orderName: ""
        function openFor(parcel) {
            order = parcel ? parcel.order : ""
            orderName = parcel ? (parcel.name || parcel.order) : ""
            open()
        }
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection || theme.accent
            radius: theme.radius
        }
        standardButtons: Dialog.Ok | Dialog.Cancel
        onOpened: {
            numberField.text = ""
            nameField.text = addDialog.orderName && addDialog.orderName !== addDialog.order ? addDialog.orderName : ""
            numberField.forceActiveFocus()
        }
        onAccepted: {
            const number = numberField.text.trim()
            if (backend.add(number, nameField.text.trim(), addDialog.order)) {
                win.showArchive = false
                win.selectedNumber = number.replace(/\s/g, "").toUpperCase()
                win.select(win.indexOfSelected())
            }
        }

        ColumnLayout {
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true
            spacing: 4
            TextField {
                id: numberField
                objectName: "numberField"
                implicitWidth: 360
                placeholderText: qsTr("Tracking number")
                font.family: "monospace"
                onAccepted: nameField.forceActiveFocus()
            }
            TextField {
                id: nameField
                objectName: "nameField"
                implicitWidth: 360
                placeholderText: qsTr("Name (optional)")
                onAccepted: addDialog.accept()
            }
        }
    }

    Dialog {
        id: removeDialog
        objectName: "removeDialog"
        anchors.centerIn: Overlay.overlay
        modal: true
        title: qsTr("Remove this parcel?")
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection || theme.accent
            radius: theme.radius
        }
        standardButtons: Dialog.Ok | Dialog.Cancel
        onAccepted: if (win.selected) {
            const at = win.indexOfSelected()
            backend.remove(win.selected.number)
            win.select(at)
        }
        // A Label's implicitWidth is its text's; give the dialog a width
        // through an Item, so the text wraps inside it.
        Item {
            implicitWidth: 360
            implicitHeight: removeText.implicitHeight
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true
            Label {
                id: removeText
                anchors.left: parent.left
                anchors.right: parent.right
                wrapMode: Text.Wrap
                text: win.selected ? qsTr("%1 will no longer be tracked, and a refresh won't add it again. To track it again, add its number with A.").arg(win.selected.name || win.selected.number) : ""
            }
        }
    }

    Popup {
        id: help
        objectName: "help"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        padding: 24
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection || theme.accent
            radius: theme.radius
        }

        ColumnLayout {
            spacing: 8
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Repeater {
                model: [
                    { keys: "A", action: qsTr("Add a tracking number") },
                    { keys: "T", action: qsTr("Add the tracking number of the selected order") },
                    { keys: "U", action: qsTr("Update: shop emails, then tracking from Cainiao and iHerb") },
                    { keys: "G", action: qsTr("Connect Gmail, to read the shops' order emails") },
                    { keys: "R", action: qsTr("Find new orders with Claude in Chrome, if all else fails") },
                    { keys: "Esc", action: qsTr("Stop the refresh") },
                    { keys: "↑ ↓", action: qsTr("Pick a parcel") },
                    { keys: "O", action: qsTr("Open the tracking page, or the order") },
                    { keys: "C", action: qsTr("Copy the tracking number") },
                    { keys: "E", action: qsTr("Archive or restore the parcel") },
                    { keys: "Tab", action: qsTr("Switch between parcels and the archive") },
                    { keys: "Del", action: qsTr("Remove the parcel") },
                    { keys: "L", action: qsTr("Open the last refresh's log") },
                    { keys: "?", action: qsTr("Show or hide the shortcuts") },
                    { keys: "Q", action: qsTr("Quit") }
                ]
                delegate: RowLayout {
                    required property var modelData
                    spacing: 24

                    Label {
                        Layout.preferredWidth: 64
                        text: modelData.keys
                        color: theme.accent
                        font.bold: true
                    }
                    Label { text: modelData.action }
                }
            }
        }
    }
}
