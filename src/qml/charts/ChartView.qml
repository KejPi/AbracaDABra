import QtQuick
import abracaComponents

Item {
    id: root
    property alias chart: chart
    property string xAxisTitle: ""
    property string yAxisTitle: ""
    property double xMin: chart.xMin
    property double xMax: chart.xMax
    property double yMin: chart.yMin
    property double yMax: chart.yMax
    property double majorTickStepX: 0
    property int minorSectionsX: 5
    property double majorTickStepY: 0
    property int minorSectionsY: 5
    property int historyCapacity: 4096
    property color backgroundColor: "#101014"
    property color gridMajorColor: "#808080"
    property color gridMinorColor: "#404040"
    property color axisLineColor: "#c0c0c8"
    property color axisTickColor: "#a0a0a8"
    property color labelTextColor: "#e0e0e8"
    property color axisSelectionColor: "#80baff"
    property int axisLineWidth: 3
    property string zoomAxis: "none"
    property int axisHitThickness: 24
    property bool xAutoScroll: true
    property int yTickLabelWidth: 48
    property int xTickLabelHeight: 16
    property alias followTail: chart.followTail
    property string dataMode: "append"
    property int xTickCount: 0
    property int yTickCount: 0
    property bool showButton: false
    property bool decimationEnabled: chart.decimationEnabled
    property alias topMargin: chart.plotTopMargin
    property alias rightMargin: chart.plotRightMargin
    property alias bottomMargin: chart.plotBottomMargin
    property alias leftMargin: chart.plotLeftMargin

    // Marker line labels (MarkerLine.label) drawn as flags above the plot
    property bool showMarkerLabels: false
    property int markerLabelRows: 3  // number of label rows above the plot
    property int markerLabelHeight: 16  // height of one label row
    // label that is drawn on top of the other labels (e.g. selected in some other view)
    property string highlightedMarkerLabel: ""
    signal markerLabelClicked(string label)
    // when a label is hovered (or highlighted) the X value of its marker line is shown in a flag
    // at the other end of the line (below the plot)
    property bool showMarkerValue: false
    property int markerValueDecimals: 1  // 0 = integer number

    width: 400
    height: 300

    // OPTIMIZATION: Tick labels rendered outside plot band
    Item {
        id: xTickLayer
        anchors.fill: parent
        z: 50
        visible: true
        Repeater {
            model: chart.xLabelPx
            delegate: Text {
                color: chart.labelTextColor
                font.pixelSize: 12
                text: chart.labeledXTickLabels[index]
                x: modelData - width / 2
                y: chart.height - chart.plotBottomMargin + 2
            }
        }
    }

    Item {
        id: yTickLayer
        anchors.fill: parent
        z: 50
        visible: true
        Repeater {
            model: chart.yLabelPx
            delegate: Text {
                color: chart.labelTextColor
                font.pixelSize: 12
                text: chart.labeledYTickLabels[index]
                x: chart.plotLeftMargin - 4 - width
                y: modelData - height / 2
            }
        }
    }

    // Labels of vertical marker lines (MarkerLine.label) drawn as flags: the marker line is the pole and the label
    // is a flag attached to the pole and extending to the right (to the left when there is no room on the right).
    // Flags are placed in rows above the plot (row 0 is the closest to the plot). Rows are assigned from right to
    // left so that a pole does not run through a flag of another marker: a flag is moved to a higher row when its box
    // would overlap other flag or when the pole of some already placed flag would run through it.
    // When a flag does not fit into any row it stays in the row where it is covered the least by flags on its
    // right. Overlapping flags are stacked: the more right flag is drawn above the flag on its left, unless the
    // left flag is hovered (or set in highlightedMarkerLabel), then it is drawn on top of all others.
    Item {
        id: markerLabelLayer
        anchors.fill: parent
        z: 50
        visible: root.showMarkerLabels

        readonly property int gap: 3
        readonly property real boxH: root.markerLabelHeight - 2
        property var labels: []  // [{text, color, lineX, x, w, row}] ordered from left to right
        // text of the label under the mouse
        property string hoveredText: ""

        TextMetrics {
            id: markerLabelMetrics
            font.pixelSize: 11
        }

        function boxY(row) {
            return chart.plotTopMargin - (row + 1) * root.markerLabelHeight;
        }

        function formatValue(v) {
            const t = v.toFixed(Math.max(0, root.markerValueDecimals));
            // avoid "-0" and "-0.0" after rounding
            return /^-0(\.0*)?$/.test(t) ? t.substring(1) : t;
        }

        function relayout() {
            const rows = root.markerLabelRows;
            const plotW = chart.width - chart.plotLeftMargin - chart.plotRightMargin;
            const span = chart.xMax - chart.xMin;
            if (!root.showMarkerLabels || rows <= 0 || plotW <= 1 || span <= 0) {
                labels = [];
                return;
            }

            const maxX = chart.plotLeftMargin + plotW;
            let items = [];
            const lines = chart.markerLines;
            for (let i = 0; i < lines.length; ++i) {
                const m = lines[i];
                if (!m.visible || !m.isVertical || m.label === "" || m.position < chart.xMin || m.position > chart.xMax) {
                    continue;
                }
                markerLabelMetrics.text = m.label;
                const w = markerLabelMetrics.width + 8;
                const lineX = chart.plotLeftMargin + (m.position - chart.xMin) / span * plotW;
                items.push({
                    text: m.label,
                    value: m.position,
                    color: m.color,
                    lineX: lineX,
                    w: w,
                    // flag extends to the right of the pole, to the left if it would stick out of the plot area
                    x: (lineX + w <= maxX) ? lineX : lineX - w
                });
            }
            // rows are assigned from right to left
            items.sort((a, b) => b.lineX - a.lineX);

            let placed = [];
            for (let it of items) {
                const right = it.x + it.w;
                let row = -1;
                for (let r = 0; r < rows && row < 0; ++r) {
                    let ok = true;
                    for (const p of placed) {
                        if (p.row === r) {
                            // boxes in the same row must not overlap
                            if (!(right + gap <= p.x || p.x + p.w + gap <= it.x)) { ok = false; break; }
                        } else if (p.row > r) {
                            // pole of a placed flag higher up runs through this row (a pole along the box border is fine)
                            if (p.lineX > it.x + 1 && p.lineX < right - 1) { ok = false; break; }
                        } else {
                            // our pole runs through a placed flag in a lower row
                            if (it.lineX > p.x + 1 && it.lineX < p.x + p.w - 1) { ok = false; break; }
                        }
                    }
                    if (ok) {
                        row = r;
                    }
                }
                if (row < 0) {
                    // no free row: use the row where the flag is covered the least by flags on its right
                    let best = Infinity;
                    for (let r = 0; r < rows; ++r) {
                        let covered = 0;
                        for (const p of placed) {
                            if (p.row === r) {
                                covered += Math.max(0, Math.min(right, p.x + p.w) - Math.max(it.x, p.x));
                            }
                        }
                        if (covered < best) {
                            best = covered;
                            row = r;
                        }
                    }
                }
                it.row = row;
                placed.push(it);
            }
            // drawing order (z) is from left to right
            placed.reverse();
            labels = placed;
        }

        // markers are typically recreated in bulk, Qt.callLater() coalesces multiple triggers into one layout
        function scheduleRelayout() {
            Qt.callLater(relayout);
        }

        Connections {
            target: chart
            function onRangeChanged() { markerLabelLayer.scheduleRelayout() }
            function onMarkerLinesChanged() { markerLabelLayer.scheduleRelayout() }
            function onAppearanceChanged() { markerLabelLayer.scheduleRelayout() }
            function onWidthChanged() { markerLabelLayer.scheduleRelayout() }
        }
        Connections {
            target: root
            function onShowMarkerLabelsChanged() { markerLabelLayer.scheduleRelayout() }
            function onMarkerLabelRowsChanged() { markerLabelLayer.scheduleRelayout() }
        }
        Component.onCompleted: scheduleRelayout()

        // poles: from the top of the flag down to the plot
        Repeater {
            model: markerLabelLayer.labels
            delegate: Rectangle {
                required property var modelData
                x: modelData.lineX - width / 2
                y: markerLabelLayer.boxY(modelData.row) + 2
                width: 1
                height: chart.plotTopMargin - y
                color: modelData.color
            }
        }
        // flags, z grows from left to right, highlighted flag is on top
        Repeater {
            model: markerLabelLayer.labels
            delegate: Rectangle {
                id: box
                required property var modelData
                required property int index
                readonly property bool highlighted: markerLabelLayer.hoveredText === modelData.text
                                                    || root.highlightedMarkerLabel === modelData.text
                x: modelData.x - (highlighted ? 1 : 0.5)
                y: markerLabelLayer.boxY(modelData.row)
                z: highlighted ? markerLabelLayer.labels.length : index
                width: modelData.w + (highlighted ? 1 : 0)
                height: markerLabelLayer.boxH
                radius: 2
                color: highlighted ? modelData.color : "#202020"
                border.color: modelData.color
                border.width: 1
                Text {
                    anchors.centerIn: parent
                    text: box.modelData.text
                    font.pixelSize: 11
                    color: box.highlighted ? "black" : box.modelData.color
                }
                TapHandler {
                    onTapped: root.markerLabelClicked(box.modelData.text)
                }
                HoverHandler {
                    cursorShape: Qt.PointingHandCursor
                    onHoveredChanged: {
                        if (hovered) {
                            markerLabelLayer.hoveredText = box.modelData.text;
                        } else if (markerLabelLayer.hoveredText === box.modelData.text) {
                            markerLabelLayer.hoveredText = "";
                        }
                    }
                }
            }
        }
        // pole of the highlighted label drawn thicker, above all flags
        Repeater {
            model: markerLabelLayer.labels
            delegate: Rectangle {
                required property var modelData
                visible: markerLabelLayer.hoveredText === modelData.text || root.highlightedMarkerLabel === modelData.text
                x: modelData.lineX - width / 2
                y: markerLabelLayer.boxY(modelData.row) + markerLabelLayer.boxH - 2
                width: 2
                height: chart.plotTopMargin - y
                color: modelData.color
            }
        }
        // X value of the highlighted marker line: flag at the bottom end of the line (below the plot), the pole
        // goes up from the flag to the plot
        Repeater {
            model: markerLabelLayer.labels
            delegate: Item {
                id: valueFlag
                required property var modelData
                readonly property real plotBottom: chart.height - chart.plotBottomMargin
                readonly property real maxX: chart.width - chart.plotRightMargin
                visible: root.showMarkerValue
                         && (markerLabelLayer.hoveredText === modelData.text || root.highlightedMarkerLabel === modelData.text)

                Rectangle {
                    id: valuePole
                    x: valueFlag.modelData.lineX - width / 2
                    y: valueFlag.plotBottom - 2
                    width: 2
                    height: valueBox.y + valueBox.height - 2 - y
                    color: valueFlag.modelData.color
                }
                Rectangle {
                    id: valueBox
                    // same direction as the label flag: to the right of the pole, to the left near the plot edge
                    readonly property bool toRight: valueFlag.modelData.lineX + width <= valueFlag.maxX
                    x: (toRight ? valueFlag.modelData.lineX : valueFlag.modelData.lineX - width) - 1
                    y: valueFlag.plotBottom + 3
                    width: valueText.implicitWidth + 8 + 1
                    height: markerLabelLayer.boxH
                    radius: 2
                    color: valueFlag.modelData.color
                    border.color: valueFlag.modelData.color
                    border.width: 1
                    Text {
                        id: valueText
                        anchors.centerIn: parent
                        text: markerLabelLayer.formatValue(valueFlag.modelData.value)
                        font.pixelSize: 11
                        color: "black"
                    }
                }
            }
        }
    }

    // OPTIMIZATION: Update resetActive via signal instead of binding
    Connections {
        target: chart
        function onRangeChanged() {
        }
        function onResetActiveChanged() {
        }
    }

    LineChartItem {
        id: chart
        anchors.fill: parent
        clip: true
        historyCapacity: root.historyCapacity
        backgroundColor: root.backgroundColor
        gridMajorColor: root.gridMajorColor
        gridMinorColor: root.gridMinorColor
        axisLineColor: root.axisLineColor
        axisTickColor: root.axisTickColor
        labelTextColor: root.labelTextColor
        axisSelectionColor: root.axisSelectionColor
        xMin: root.xMin
        xMax: root.xMax
        yMin: root.yMin
        yMax: root.yMax
        plotTopMargin: root.showMarkerLabels ? root.markerLabelRows * root.markerLabelHeight + 4 : 24
        plotRightMargin: 24
        majorTickStepX: root.majorTickStepX
        majorTickStepY: root.majorTickStepY
        xAxisTitle: root.xAxisTitle
        yAxisTitle: root.yAxisTitle

        // Expose follow/data mode to C++ via dynamic properties
        property bool followTailProp: root.followTail
        property string dataModeProp: root.dataMode
        readonly property int baseLeftMargin: 10
        readonly property int baseBottomMargin: 10
        readonly property int axisLineWidth: root.axisLineWidth

        plotLeftMargin: chart.baseLeftMargin + root.yTickLabelWidth + 8
        plotBottomMargin: chart.baseBottomMargin + root.xTickLabelHeight + (showButton ? 22 : 12)

        // Y-axis selection zones
        MouseArea {
            x: leftAxisLine.x - (root.yTickLabelWidth + 8)
            y: leftAxisLine.y
            width: (root.yTickLabelWidth) + root.axisHitThickness
            height: leftAxisLine.height
            cursorShape: Qt.PointingHandCursor
            acceptedButtons: Qt.LeftButton
            onClicked: root.zoomAxis = (root.zoomAxis === "y" ? "none" : "y")
        }

        Rectangle {
            id: leftAxisLine
            x: chart.plotLeftMargin - chart.axisLineWidth / 2
            y: chart.plotTopMargin - chart.axisLineWidth / 2
            width: chart.axisLineWidth
            height: chart.height - chart.plotTopMargin - chart.plotBottomMargin + chart.axisLineWidth
            color: root.zoomAxis === "y" ? chart.axisSelectionColor : chart.axisLineColor
            z: root.zoomAxis === "y" ? 200 : 20
        }

        MouseArea {
            x: rightAxisLine.x - root.axisHitThickness / 2
            y: rightAxisLine.y
            width: root.axisHitThickness
            height: rightAxisLine.height
            cursorShape: Qt.PointingHandCursor
            acceptedButtons: Qt.LeftButton
            onClicked: root.zoomAxis = (root.zoomAxis === "y" ? "none" : "y")
        }

        Rectangle {
            id: rightAxisLine
            x: chart.width - chart.plotRightMargin - chart.axisLineWidth / 2
            y: leftAxisLine.y
            width: chart.axisLineWidth
            height: leftAxisLine.height
            color: root.zoomAxis === "y" ? chart.axisSelectionColor : chart.axisLineColor
            z: root.zoomAxis === "y" ? 200 : 20
        }

        // X-axis selection zones
        MouseArea {
            x: bottomAxisLine.x
            y: bottomAxisLine.y - root.axisHitThickness / 2
            width: bottomAxisLine.width
            height: root.axisHitThickness + root.xTickLabelHeight + 6
            acceptedButtons: Qt.LeftButton
            cursorShape: Qt.PointingHandCursor
            onClicked: root.zoomAxis = (root.zoomAxis === "x" ? "none" : "x")
            //onDoubleClicked: root.followTail = true
            onDoubleClicked: chart.enableFollowTail()
        }

        Rectangle {
            id: bottomAxisLine
            x: leftAxisLine.x
            y: leftAxisLine.y + leftAxisLine.height - chart.axisLineWidth // chart.plotBottomMargin
            width: rightAxisLine.x - leftAxisLine.x + chart.axisLineWidth // chart.width - chart.plotLeftMargin - chart.plotRightMargin + chart.axisLineWidth
            height: chart.axisLineWidth
            color: root.zoomAxis === "x" ? chart.axisSelectionColor : chart.axisLineColor
            z: root.zoomAxis === "x" ? 200 : 20
        }

        MouseArea {
            x: topAxisLine.x
            y: topAxisLine.y - root.axisHitThickness / 2
            width: topAxisLine.width
            height: root.axisHitThickness
            acceptedButtons: Qt.LeftButton
            cursorShape: Qt.PointingHandCursor
            onClicked: root.zoomAxis = (root.zoomAxis === "x" ? "none" : "x")
        }

        Rectangle {
            id: topAxisLine
            x: leftAxisLine.x
            y: leftAxisLine.y
            width: bottomAxisLine.width
            height: chart.axisLineWidth
            color: root.zoomAxis === "x" ? chart.axisSelectionColor : chart.axisLineColor
            z: root.zoomAxis === "x" ? 200 : 20
        }

        Item {
            id: chartArea
            anchors.left: leftAxisLine.left
            anchors.right: rightAxisLine.right
            anchors.top: topAxisLine.top
            anchors.bottom: bottomAxisLine.bottom

            WheelHandler {
                // target: chartArea
                // acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                acceptedDevices: Qt.platform.pluginName === "cocoa" || Qt.platform.pluginName === "wayland"  || Qt.platform.pluginName === "xcb"
                                 ? PointerDevice.Mouse | PointerDevice.TouchPad
                                 : PointerDevice.Mouse
                onWheel: event => {
                    chart.applyWheel(event.angleDelta.y, event.x, event.y, root.zoomAxis);
                    event.accepted = true;
                }
            }
            PinchHandler {
                id: pinchHandler
                target: null
                // target: chart
                // grabPermissions: PointerHandler.CanTakeOverFromAnything
                onScaleChanged: (delta) => {
                    //console.log("Pinch scale:", delta, pinchHandler.centroid.position.x, pinchHandler.centroid.position.y, chartArea.x, chartArea.y);
                    chart.applyPinch(delta,
                                     pinchHandler.centroid.position.x,
                                     pinchHandler.centroid.position.y,
                                     root.zoomAxis);
                }
            }
            DragHandler {
                id: dragHandler
                target: null
                // grabPermissions left at default (CanTakeOverFromAnything) so drag still works
                // when the chart is embedded inside an ancestor Flickable (e.g. ServiceView)
                property real startXMin: 0
                property real startXMax: 0
                property real startYMin: 0
                property real startYMax: 0

                onActiveChanged: {
                    if (active) {
                        startXMin = chart.xMin;
                        startXMax = chart.xMax;
                        startYMin = chart.yMin;
                        startYMax = chart.yMax;
                    }
                }

                onTranslationChanged: {
                    // OPTIMIZATION: Use stored start values and call C++ once
                    const xSpan = startXMax - startXMin;
                    const ySpan = startYMax - startYMin;
                    const dx = translation.x / chart.width * xSpan;
                    const dy = translation.y / chart.height * ySpan;

                    chart.xMin = startXMin - dx;
                    chart.xMax = chart.xMin + xSpan;
                    chart.yMin = startYMin + dy;
                    chart.yMax = chart.yMin + ySpan;

                    root.followTail = false;
                }
            }
        }

        // Axis titles
        Text {
            id: xTitle
            text: chart.xAxisTitle
            color: chart.labelTextColor
            font.pixelSize: 14
            y: bottomAxisLine.y + chart.axisLineWidth + root.xTickLabelHeight
            x: chart.plotLeftMargin + (chart.width - chart.plotLeftMargin - chart.plotRightMargin) / 2 - width / 2
            z: 10
        }

        // Control buttons
        Rectangle {
            id: resetView
            width: 64
            height: 22
            radius: 4
            color: chart.resetActive ? "#2e7d32" : "#555"
            border.color: chart.resetActive ? "#4caf50" : "#888"
            border.width: 1
            z: 100
            x: chart.plotLeftMargin + (chart.width - chart.plotLeftMargin - chart.plotRightMargin) - width
            y: chart.height - height - 6
            visible: showButton && root.dataMode === "replace"

            Text {
                anchors.centerIn: parent
                text: qsTr("Reset")
                color: "#fff"
                font.pixelSize: 12
            }

            MouseArea {
                anchors.fill: parent
                acceptedButtons: Qt.LeftButton
                onClicked: if (chart.resetActive)
                    chart.resetZoom()
            }
        }

        Rectangle {
            id: liveToggle
            width: 56
            height: 22
            radius: 4
            color: root.followTail ? "#2e7d32" : "#555"
            border.color: root.followTail ? "#4caf50" : "#888"
            border.width: 1
            z: 100
            x: chart.plotLeftMargin + (chart.width - chart.plotLeftMargin - chart.plotRightMargin) - width
            y: chart.height - height - 6
            visible: showButton && root.dataMode === "append"

            Text {
                anchors.centerIn: parent
                text: chart.followTail ? qsTr("Live") : qsTr("Paused")
                color: "#fff"
                font.pixelSize: 12
            }

            MouseArea {
                anchors.fill: parent
                onClicked: chart.followTail = !chart.followTail
            }
        }

        Text {
            id: yTitle
            text: chart.yAxisTitle
            color: chart.labelTextColor
            font.pixelSize: 14
            x: -yTitle.implicitWidth / 2 + chart.baseLeftMargin + 16
            y: chart.plotTopMargin + (chart.height - chart.plotBottomMargin - chart.plotTopMargin) / 2 - height / 2
            rotation: -90
            transformOrigin: Item.Center
            z: 10
        }
    }
}
