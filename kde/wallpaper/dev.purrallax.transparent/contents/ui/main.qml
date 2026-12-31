// SPDX-License-Identifier: MIT
import QtQuick
import org.kde.plasma.plasmoid
import dev.purrallax.bridge 1.0

WallpaperItem {
    id: root

    readonly property string posterSource: root.configuration.Poster || ""
    readonly property string fillKey: (root.configuration.FillMode || "fill").toLowerCase()

    Rectangle {
        anchors.fill: parent
        color: "#000000"
    }

    Image {
        id: poster
        anchors.fill: parent
        source: root.posterSource
        fillMode: root.fillKey === "fit"
            ? Image.PreserveAspectFit
            : (root.fillKey === "center" ? Image.Pad : Image.PreserveAspectCrop)
        asynchronous: true
        cache: true
        visible: status === Image.Ready && !bridge.hasFrame
    }

    PurrallaxVideoItem {
        id: bridge
        anchors.fill: parent
        fillMode: root.fillKey
        visible: hasFrame
    }
}
