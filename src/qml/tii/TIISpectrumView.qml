/*
 * This file is part of the AbracaDABra project
 *
 * MIT License
 *
 * Copyright (c) 2019-2026 Petr Kopecký <xkejpi (at) gmail (dot) com>
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls.Basic

import abracaComponents

// TII spectrum plot with optional CIR plot attached below (vertical splitter)
SplitView {
    id: root

    property bool showSpectrum: true
    property bool showCir: false
    property bool showCirDistances: true
    property string highlightedTiiLabel: ""
    signal tiiLabelClicked(string label)
    property var splitterState: null


    property alias spectrumChart: spectrumChart
    property alias cirChart: cirChart

    function saveInnerState() {
        return root.saveState()
    }

    orientation: Qt.Vertical
    clip: true

    Component.onCompleted: {
        if (splitterState) {
            root.restoreState(splitterState)
        }
    }

    handle: Item {
        implicitWidth: root.width
        implicitHeight: 6

        Rectangle {
            width: parent.width
            height: 2
            anchors.verticalCenter: parent.verticalCenter
            color: SplitHandle.pressed ? spectrumChart.axisLineColor
                 : SplitHandle.hovered ? spectrumChart.axisTickColor
                 : spectrumChart.gridMajorColor
            Behavior on color { ColorAnimation { duration: 120 } }
        }

        HoverHandler {
            cursorShape: Qt.SizeVerCursor
        }
    }

    ChartView {
        id: cirChart
        SplitView.fillWidth: true
        SplitView.preferredHeight: 220
        SplitView.minimumHeight: 120
        visible: root.showCir
        historyCapacity: 2048
        dataMode: "replace"
        followTail: false
        majorTickStepX: 50
        minorSectionsX: 5
        majorTickStepY: 10
        minorSectionsY: 5
        showButton: true
        showMarkerLabels: showCirDistances && height > 150  // TII labels above the plot
        highlightedMarkerLabel: root.highlightedTiiLabel
        onMarkerLabelClicked: label => root.tiiLabelClicked(label)
        showMarkerValue: showMarkerLabels  // show distance of the hovered TII label at the bottom end of its line
    }
    ChartView {
        id: spectrumChart
        SplitView.fillWidth: true
        SplitView.fillHeight: true
        SplitView.minimumHeight: 120
        visible: root.showSpectrum
        historyCapacity: 192
        dataMode: "replace"
        followTail: false
        majorTickStepX: 8
        minorSectionsX: 4
        yTickLabelWidth: 28
        majorTickStepY: 0.2
        minorSectionsY: 4
        showButton: true
    }
}
