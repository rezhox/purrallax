// SPDX-License-Identifier: MIT
// Event-driven KWin 6 script: reports fullscreen / maximized coverage to
// dev.purrallax.KdeWatch over D-Bus so Purrallax pauses live wallpapers cleanly.

let lastFs = null;
let lastOcc = null;
const connected = new Set();

function isIgnored(w) {
    if (!w) return true;
    try {
        if (w.desktopWindow || w.dock || w.specialWindow || w.skipTaskbar || w.minimized)
            return true;
        if (!w.onCurrentDesktop && !w.onAllDesktops)
            return true;
        if (w.resourceClass === "purrallax-video" || w.resourceClass === "purrallax-render")
            return true;
    } catch (_e) {
        return true;
    }
    return false;
}

function isMaximizedBoth(w) {
    try {
        if (typeof w.maximizeMode === "number")
            return w.maximizeMode === 3;
        const g = w.frameGeometry;
        const area = workspace.clientArea(2, w.output || workspace.activeScreen, workspace.currentDesktop);
        if (g && area) {
            return (
                g.x <= area.x + 2 && g.y <= area.y + 2 &&
                g.x + g.width >= area.x + area.width - 2 &&
                g.y + g.height >= area.y + area.height - 2
            );
        }
    } catch (_e) {}
    return false;
}

function checkCoverage() {
    let fs = false;
    const covered = new Set();
    const screens = workspace.screens || [];
    const totalScreens = screens.length || 1;
    const wins = workspace.windowList ? workspace.windowList() : [];

    for (let i = 0; i < wins.length; i++) {
        const w = wins[i];
        if (isIgnored(w))
            continue;
        let isFs = false;
        try { isFs = Boolean(w.fullScreen); } catch (_e) {}
        const outKey = w.output ? (w.output.name || i) : 0;
        if (isFs) {
            fs = true;
            covered.add(outKey);
        } else if (isMaximizedBoth(w)) {
            covered.add(outKey);
        }
    }

    const occ = covered.size >= totalScreens;
    if (fs === lastFs && occ === lastOcc)
        return;
    lastFs = fs;
    lastOcc = occ;
    try {
        callDBus("dev.purrallax.KdeWatch", "/Control", "dev.purrallax.KdeWatch", "SetCover", fs, occ);
    } catch (_e) {}
}

function hookWindow(w) {
    if (!w || connected.has(w))
        return;
    connected.add(w);
    const sigs = ["fullScreenChanged", "maximizedChanged", "minimizedChanged", "desktopChanged", "outputChanged", "frameGeometryChanged"];
    for (let i = 0; i < sigs.length; i++) {
        try {
            if (w[sigs[i]] && typeof w[sigs[i]].connect === "function")
                w[sigs[i]].connect(checkCoverage);
        } catch (_e) {}
    }
}

const existing = workspace.windowList ? workspace.windowList() : [];
for (let i = 0; i < existing.length; i++)
    hookWindow(existing[i]);

if (workspace.windowAdded)
    workspace.windowAdded.connect(function (w) { hookWindow(w); checkCoverage(); });
if (workspace.windowRemoved)
    workspace.windowRemoved.connect(function (w) { connected.delete(w); checkCoverage(); });
if (workspace.currentDesktopChanged)
    workspace.currentDesktopChanged.connect(checkCoverage);
if (workspace.windowActivated)
    workspace.windowActivated.connect(checkCoverage);

checkCoverage();
