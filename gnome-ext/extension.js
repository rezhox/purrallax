// GNOME Shell 48-51 background anchor for Purrallax (Ubuntu GNOME Wayland).
// Strictly matches ONLY Purrallax wallpaper worker windows (never the Studio UI).
//
// The window stays in the normal window group (already below Shell chrome such
// as the top bar), is converted into a sticky, hidden DESKTOP-type window and
// lowered underneath desktop icons. Mutter clamps regular Wayland windows below
// the top bar work area, so the actor is translated to cover the full monitor
// (including behind the top bar) without reparenting it into the background
// group (reparenting breaks Clutter stage-view allocation on GNOME 48+).
//
// Like Lively Wallpaper, the live surface is hidden during overview and
// workspace-switch animations (so the static wallpaper fallback shows there
// instead of a floating/cube window), and fullscreen/lock state is sent to
// purrallaxd so video playback pauses and the static frame is shown.

import Clutter from 'gi://Clutter';
import Meta from 'gi://Meta';
import GLib from 'gi://GLib';
import Gio from 'gi://Gio';
import Shell from 'gi://Shell';
import St from 'gi://St';
import { Extension } from 'resource:///org/gnome/shell/extensions/extension.js';
import * as Background from 'resource:///org/gnome/shell/ui/background.js';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import * as WorkspaceAnimation from 'resource:///org/gnome/shell/ui/workspaceAnimation.js';
import { PurrallaxKawaseBlur } from './kawase_blur.js';

const BLUR_EFFECT_NAME = 'purrallax-bar-blur';
const PANEL_TRANSPARENT_STYLE =
    'background-color: transparent; border-color: transparent; box-shadow: none; transition-duration: 0ms;';
const PANEL_BOX_TRANS_STYLE = 'background-color: transparent; transition-duration: 0ms;';
const PANEL_BACKDROP_TRANS_STYLE =
    'background-color: rgba(16, 16, 22, 0.30); border-bottom: 1px solid rgba(255, 255, 255, 0.06);';
const PANEL_BACKDROP_BLUR_STYLE =
    'background-color: rgba(18, 18, 26, 0.22); border-bottom: 1px solid rgba(255, 255, 255, 0.10);';
const DOCK_BG_TRANSPARENT_STYLE =
    'background-color: transparent; border: 1px solid rgba(255, 255, 255, 0.14); box-shadow: none; transition-duration: 0ms;';
const DOCK_BG_TRANS_ONLY_STYLE =
    'background-color: transparent; border: 1px solid rgba(255, 255, 255, 0.08); box-shadow: none; transition-duration: 0ms;';
const POPUP_TRANS_STYLE =
    'background-color: rgba(18, 18, 24, 0.56); border: 1px solid rgba(255, 255, 255, 0.10); box-shadow: none; transition-duration: 0ms;';
const POPUP_BLUR_OVERLAY_STYLE =
    'background-color: transparent; border: 1px solid rgba(255, 255, 255, 0.12); box-shadow: none; transition-duration: 0ms;';
const POPUP_TARGET_CLASSES = new Set([
    'popup-menu-content',
    'quick-settings',
    'quick-toggle-menu',
    'notification-banner',
    'candidate-popup-content',
    'modal-dialog',
    'run-dialog',
    'osd-window',
    'switcher-list',
    'workspace-switcher',
]);
const OVERVIEW_VEIL_TRANS_STYLE = 'background-color: rgba(12, 12, 16, 0.34);';
const OVERVIEW_VEIL_BLUR_STYLE = 'background-color: rgba(12, 12, 18, 0.22);';
const FOLDER_TRANS_STYLE =
    'background-color: rgba(20, 20, 26, 0.44); border: 1px solid rgba(255, 255, 255, 0.10); box-shadow: none;';
const FOLDER_BLUR_STYLE =
    'background-color: rgba(22, 22, 30, 0.34); border: 1px solid rgba(255, 255, 255, 0.14); box-shadow: none;';

const WORKER_APP_IDS = new Set(['purrallax-render', 'purrallax-video']);
const WIDGET_APP_IDS = new Set(['purrallax-widgets']);
const WORKER_TITLES = new Set([
    'Purrallax Wallpaper Engine',
    'Purrallax Static',
]);
const WIDGET_TITLES = new Set(['Purrallax Widgets']);

export default class PurrallaxAnchorExtension extends Extension {
    enable() {
        const safeShellConnect = (obj, sig, cb) => {
            try {
                return obj.connect(sig, cb);
            } catch (_e) {
                return 0;
            }
        };

        this._entries = new Map(); // Meta.Window -> { signals, timers, scheduled, hidden }
        // Exclude wallpaper workers and widget layer from workspace-switch clones
        // so they stay strictly on the desktop.
        this._origShouldShow = WorkspaceAnimation.WorkspaceBackground?.prototype?._shouldShowWindow ?? null;
        if (this._origShouldShow) {
            const ext = this;
            WorkspaceAnimation.WorkspaceBackground.prototype._shouldShowWindow = function (win) {
                if (ext._isWorker(win) || ext._isWidget(win))
                    return false;
                return ext._origShouldShow.call(this, win);
            };
        }
        // Disable Mutter's default window open/close zoom-from-bottom-center animations
        // for wallpaper workers and widget overlays (including with 3rd-party window effects).
        this._origShouldAnimate = Main.wm?._shouldAnimateActor ?? null;
        if (this._origShouldAnimate) {
            const ext = this;
            Main.wm._shouldAnimateActor = function (actor, types) {
                const win = actor?.get_meta_window?.() ?? actor?.meta_window;
                if (win && (ext._isWorker(win) || ext._isWidget(win)))
                    return false;
                return ext._origShouldAnimate.call(this, actor, types);
            };
        }
        this._lastFullscreen = null;
        this._lastOccluded = null;
        this._lastLock = null;
        this._socketPresent = false;

        this._createdId = global.display.connect('window-created', (_d, win) => {
            this._maybeAnchor(win);
        });
        this._mapBeforeId = global.window_manager.connect('map', (_wm, actor) => {
            const win = actor?.get_meta_window?.() ?? actor?.meta_window;
            if (win && (this._isWorker(win) || this._isWidget(win))) {
                try {
                    Main.wm.skipNextEffect(actor);
                } catch (_e) {}
                try {
                    if (win.get_window_type() !== Meta.WindowType.DESKTOP)
                        win.set_type(Meta.WindowType.DESKTOP);
                    win.hide_from_window_list();
                    win.stick();
                } catch (_e) {}
                try {
                    actor.remove_all_transitions();
                    actor.set_scale(1.0, 1.0);
                    actor.rotation_angle_z = 0;
                    actor.opacity = 0;
                    if (!this._isWidget(win) || !this._widgetsEditMode())
                        actor.set_reactive(false);
                } catch (_e) {}
                this._maybeAnchor(win);
            }
        });
        this._destroyBeforeId = global.window_manager.connect('destroy', (_wm, actor) => {
            const win = actor?.get_meta_window?.() ?? actor?.meta_window;
            if (win && (this._isWorker(win) || this._isWidget(win))) {
                try {
                    Main.wm.skipNextEffect(actor);
                    actor.remove_all_transitions();
                } catch (_e) {}
            }
        });
        this._mapId = global.window_manager.connect_after('map', (_wm, actor) => {
            const win = actor?.get_meta_window?.() ?? actor?.meta_window;
            if (win && (this._isWorker(win) || this._isWidget(win))) {
                try {
                    Main.wm.skipNextEffect(actor);
                } catch (_e) {}
                this._maybeAnchor(win);
            }
        });
        this._monitorsId = Main.layoutManager.connect('monitors-changed', () => {
            this._reconcileMonitors();
            for (const win of this._entries.keys())
                this._apply(win);
            this._applyBarAppearance();
            this._tick();
        });

        this._origStyles = new Map(); // Clutter.Actor -> string | null
        this._origStyleDestroyIds = new Map(); // Clutter.Actor -> signal id
        this._blurredActors = new Set();
        this._blurredDestroyIds = new Map(); // Clutter.Actor -> signal id
        this._panelBackdrops = new Map(); // panelBox -> { bd, panelBox, panel }
        this._panelStyleSigs = new Map(); // panel -> signal id
        this._dockBackdrops = new Map(); // dash_bg -> { bd, content, parent, bg, sigs, savedRedirect }
        this._popupContainers = new Map(); // container -> signal id
        this._popupActors = new Map(); // popup actor -> { origStyle, destroyId }
        this._popupQueue = new Set();
        this._popupQueueId = 0;
        this._popupPulseTimer = 0;
        this._stageUpdateId = 0;
        this._applyingBarStyles = false;
        this._extStateId = safeShellConnect(Main.extensionManager, 'extension-state-changed', (_m, ext) => {
            const uuid = ext?.uuid || '';
            if (uuid === 'purrallax-shell-blur@purrallax.local' || uuid === 'blur-my-shell@aunetx') {
                GLib.idle_add(GLib.PRIORITY_DEFAULT, () => {
                    if (this._entries)
                        this._applyBarAppearance();
                    return GLib.SOURCE_REMOVE;
                });
            }
        });
        this._overviewBackdrop = null;
        this._overviewBgManagers = [];
        this._overviewChildSigs = [];
        this._overviewChildAddedId = 0;
        this._translucentBars = false;
        this._dynamicBlur = false;
        this._barsMonitor = null;
        this._barsMonitorId = 0;
        this._uiChildAddedId = safeShellConnect(Main.uiGroup, 'child-added', (_g, actor) => {
            const name = actor?.get_name?.() || '';
            if (name === 'dashtodockContainer' || name === 'panelBox') {
                GLib.idle_add(GLib.PRIORITY_DEFAULT, () => {
                    if (this._entries)
                        this._applyBarAppearance();
                    return GLib.SOURCE_REMOVE;
                });
            }
        });
        this._setupBarsMonitor();
        this._readBarsConf();
        this._setupPopupTracking();
        this._applyBarAppearance();

        this._overviewShowingId = safeShellConnect(Main.overview, 'showing', () => {
            this._applyBarAppearance();
            this._tick();
        });
        this._overviewHidingId = safeShellConnect(Main.overview, 'hiding', () => {
            this._keepPanelsTransparent();
            this._tick();
        });
        this._overviewHiddenId = safeShellConnect(Main.overview, 'hidden', () => {
            this._keepPanelsTransparent();
            this._tick();
        });
        this._switchId = safeShellConnect(global.window_manager, 'switch-workspace', () => this._tick());
        this._shieldId = safeShellConnect(Main.screenShield, 'locked-changed', () => this._tick());

        for (const actor of global.get_window_actors()) {
            const win = actor?.meta_window ?? actor?.get_meta_window?.();
            if (win)
                this._maybeAnchor(win);
        }

        this._tickId = GLib.timeout_add(GLib.PRIORITY_DEFAULT, 150, () => {
            this._tick();
            return GLib.SOURCE_CONTINUE;
        });
        this._tick();
    }

    _debug(msg) {
        if (GLib.getenv('PURRALL_ANCHOR_DEBUG') === '1')
            console.log(`PURR_EXT ${msg}`);
    }

    _widgetsEditMode() {
        try {
            const xdg = GLib.getenv('XDG_CONFIG_HOME');
            const base = (xdg && xdg.length > 0) ? xdg : GLib.build_filenamev([GLib.get_home_dir(), '.config']);
            const path = GLib.build_filenamev([base, 'purrallax', 'widgets.conf']);
            if (!GLib.file_test(path, GLib.FileTest.EXISTS))
                return false;
            const [ok, raw] = GLib.file_get_contents(path);
            if (!ok || !raw)
                return false;
            const text = new TextDecoder().decode(raw);
            for (const line of text.split('\n')) {
                const t = line.trim();
                if (t.startsWith('@edit '))
                    return t.slice(6).trim() === '1';
            }
        } catch (_e) {}
        return false;
    }

    _widgetsHitRects() {
        const rt = GLib.getenv('XDG_RUNTIME_DIR');
        if (!rt) return [];
        const path = GLib.build_filenamev([rt, 'purrallax-widgets.hits']);
        if (!GLib.file_test(path, GLib.FileTest.EXISTS)) return [];
        try {
            const [ok, raw] = GLib.file_get_contents(path);
            if (!ok || !raw) return [];
            const rects = [];
            for (const line of new TextDecoder().decode(raw).split('\n')) {
                const parts = line.trim().split(/\s+/);
                if (parts.length === 4) {
                    const x = parseInt(parts[0], 10);
                    const y = parseInt(parts[1], 10);
                    const w = parseInt(parts[2], 10);
                    const h = parseInt(parts[3], 10);
                    if (w > 0 && h > 0) rects.push([x, y, w, h]);
                }
            }
            return rects;
        } catch (_e) {}
        return [];
    }

    _widgetsInteractive() {
        // Edit Mode: whole widget overlay is reactive & above ding so dragging/resizing works everywhere.
        if (this._widgetsEditMode())
            return true;
        // Outside Edit Mode: keep widgets NON-REACTIVE and BELOW ding everywhere EXCEPT when the
        // pointer is actually hovering a clickable widget button! This guarantees desktop icons
        // and the rubberband selection rectangle work 100% across the entire desktop.
        if (this._lastWidgetPaused === true)
            return false;
        const rects = this._widgetsHitRects();
        if (rects.length === 0)
            return false;
        try {
            const [px, py] = global.get_pointer();
            const mon = Main.layoutManager?.primaryMonitor;
            const ox = mon ? mon.x : 0;
            const oy = mon ? mon.y : 0;
            const lx = px - ox;
            const ly = py - oy;
            for (const [x, y, w, h] of rects) {
                if (lx >= x && lx <= x + w && ly >= y && ly <= y + h)
                    return true;
            }
        } catch (_e) {}
        return false;
    }

    _restackDesktopLayers() {
        // Exact bottom -> top stack below normal app windows:
        //   wallpaper workers (lowest) -> widgets -> desktop icons/selection rect (ding)
        // In Edit Mode or when interactive widgets opt out of click-through, widgets sit above ding
        // (still strictly below all normal apps); empty Wayland input region keeps the rest clickable.
        if (!this._entries)
            return;
        const editMode = this._widgetsInteractive();
        const workers = [];
        const widgets = [];
        for (const [w] of this._entries) {
            const a = w.get_compositor_private?.();
            if (!a || !a.mapped)
                continue;
            if (this._isWidget(w))
                widgets.push(w);
            else if (this._isWorker(w))
                workers.push(w);
        }
        // Lower top-to-bottom so the last lowered ends up at the very bottom:
        // If normal mode: lower widgets first, then lower workers -> [workers, widgets, ding, apps]
        // If edit mode: keep widgets above ding by lowering workers only, and raise widgets above ding (never above apps).
        try {
            if (!editMode) {
                for (const w of widgets) {
                    try { w.lower(); } catch (_e) {}
                }
            }
            for (const w of workers) {
                try { w.lower(); } catch (_e) {}
            }
            if (editMode) {
                // Keep widgets right above any DESKTOP icon window (ding) and workers,
                // while staying strictly below all normal app windows.
                for (const w of widgets) {
                    try { w.lower(); } catch (_e) {}
                }
                const actors = global.get_window_actors?.() || [];
                for (const act of actors) {
                    const mw = act?.meta_window ?? act?.get_meta_window?.();
                    if (!mw || this._isWorker(mw) || this._isWidget(mw))
                        continue;
                    if (mw.get_window_type?.() === Meta.WindowType.DESKTOP) {
                        try { mw.lower(); } catch (_e2) {}
                    }
                }
                for (const wk of workers) {
                    try { wk.lower(); } catch (_e2) {}
                }
            }
        } catch (_e) {}
    }

    _isWidget(win) {
        if (!win)
            return false;
        const wmClass = (win.get_wm_class() || '').toLowerCase();
        const title = win.get_title() || '';
        return WIDGET_APP_IDS.has(wmClass) || WIDGET_TITLES.has(title);
    }

    _isWorker(win) {
        if (!win)
            return false;
        const wmClass = (win.get_wm_class() || '').toLowerCase();
        if (wmClass.includes('studio') || wmClass === 'purrallax-ui')
            return false;
        const title = win.get_title() || '';
        if (WORKER_APP_IDS.has(wmClass) || WORKER_TITLES.has(title))
            return true;
        return title.startsWith('Purrallax Wallpaper Engine') || title.startsWith('Purrallax Static');
    }

    _sanitizeConnector(conn) {
        return String(conn || '').replace(/[^A-Za-z0-9._-]/g, '_');
    }

    _workerPinnedConnector(win) {
        const title = win?.get_title?.() || '';
        const match = title.match(/\[mon:([^\]]+)\]/);
        return match ? match[1].trim() : null;
    }

    _isMonitorKeyConnected(key) {
        const monitors = Main.layoutManager?.monitors || [];
        if (monitors.length === 0)
            return false;
        if (/^\d+$/.test(key)) {
            const want = parseInt(key, 10);
            return want >= 0 && want < monitors.length;
        }
        return this._monitorIndexForConnector(key) >= 0;
    }

    _reconcileMonitors() {
        const monitors = Main.layoutManager?.monitors || [];
        if (monitors.length === 0)
            return;
        // Hide any worker pinned to a disconnected monitor immediately so it never
        // migrates onto or overlaps Display 1.
        for (const [win, entry] of this._entries) {
            if (!this._isWorker(win))
                continue;
            const key = this._workerPinnedConnector(win);
            if (!key)
                continue;
            const connected = this._isMonitorKeyConnected(key);
            if (!connected) {
                entry.orphaned = true;
                entry.fading = false;
                try {
                    const actor = win.get_compositor_private();
                    if (actor) {
                        actor.remove_all_transitions();
                        actor.hide();
                        actor.opacity = 0;
                    }
                } catch (_e) {}
            } else if (entry.orphaned) {
                entry.orphaned = false;
            }
        }

        // Schedule cleanup (quit) of orphaned per-monitor daemons after a brief 500ms
        // grace window so transient DPMS modesets don't kill a live wallpaper.
        if (!this._orphanQuitTimers)
            this._orphanQuitTimers = new Map();
        const rt = GLib.getenv('XDG_RUNTIME_DIR');
        if (!rt)
            return;
        const connectedSafe = new Set(monitors.map(m => this._sanitizeConnector(m?.connector)));
        const seenMissing = new Set();
        try {
            const dir = Gio.File.new_for_path(rt);
            const en = dir.enumerate_children('standard::name', Gio.FileQueryInfoFlags.NONE, null);
            let info;
            while ((info = en.next_file(null)) !== null) {
                const fn = info.get_name();
                if (!fn.startsWith('purrallax-m-') || !fn.endsWith('.sock'))
                    continue;
                const conn = fn.slice('purrallax-m-'.length, -'.sock'.length);
                if (connectedSafe.has(conn)) {
                    const tid = this._orphanQuitTimers.get(fn);
                    if (tid) {
                        GLib.source_remove(tid);
                        this._orphanQuitTimers.delete(fn);
                    }
                    continue;
                }
                seenMissing.add(fn);
                if (!this._orphanQuitTimers.has(fn)) {
                    const tid = GLib.timeout_add(GLib.PRIORITY_DEFAULT, 500, () => {
                        this._orphanQuitTimers?.delete(fn);
                        const curMons = Main.layoutManager?.monitors || [];
                        if (curMons.length === 0)
                            return GLib.SOURCE_REMOVE;
                        const curSafe = new Set(curMons.map(m => this._sanitizeConnector(m?.connector)));
                        if (!curSafe.has(conn)) {
                            this._sendIpcTo(fn, 'quit');
                            this._debug(`quit orphaned daemon ${fn}`);
                        }
                        return GLib.SOURCE_REMOVE;
                    });
                    this._orphanQuitTimers.set(fn, tid);
                }
            }
            en.close(null);
        } catch (_e) {}
        for (const [fn, tid] of Array.from(this._orphanQuitTimers.entries())) {
            if (!seenMissing.has(fn)) {
                GLib.source_remove(tid);
                this._orphanQuitTimers.delete(fn);
            }
        }
    }

    _monitorIndexForConnector(conn) {
        const monitors = Main.layoutManager.monitors || [];
        const safeConn = this._sanitizeConnector(conn);
        // Prefer Main.layoutManager.monitors[].connector so the returned index
        // strictly matches the exact monitors[idx] geometry array.
        for (let i = 0; i < monitors.length; i++) {
            const mc = monitors[i]?.connector;
            if (mc === conn || (safeConn && this._sanitizeConnector(mc) === safeConn))
                return i;
        }
        try {
            const mm = global.backend?.get_monitor_manager?.();
            if (mm && typeof mm.get_monitor_for_connector === 'function') {
                const idx = mm.get_monitor_for_connector(conn);
                if (idx >= 0 && idx < monitors.length)
                    return idx;
            }
        } catch (_e) {}
        return -1;
    }

    _rectFor(win) {
        const monitors = Main.layoutManager.monitors;
        const title = win?.get_title?.() || '';
        if (monitors && monitors.length > 0) {
            // [span] covers the union bounding box across all monitors.
            if (title.includes('[span]')) {
                let minX = monitors[0].x;
                let minY = monitors[0].y;
                let maxX = monitors[0].x + monitors[0].width;
                let maxY = monitors[0].y + monitors[0].height;
                for (let i = 1; i < monitors.length; i++) {
                    const m = monitors[i];
                    if (m.x < minX) minX = m.x;
                    if (m.y < minY) minY = m.y;
                    if (m.x + m.width > maxX) maxX = m.x + m.width;
                    if (m.y + m.height > maxY) maxY = m.y + m.height;
                }
                return { x: minX, y: minY, width: maxX - minX, height: maxY - minY };
            }
            // [mon:CONNECTOR] (e.g. [mon:eDP-1], [mon:HDMI-1]) pins deterministically regardless of registry order.
            const match = title.match(/\[mon:([^\]]+)\]/);
            if (match) {
                const key = match[1].trim();
                if (/^\d+$/.test(key)) {
                    const want = parseInt(key, 10);
                    if (want >= 0 && want < monitors.length)
                        return monitors[want];
                    return null;
                }
                const cidx = this._monitorIndexForConnector(key);
                if (cidx >= 0 && cidx < monitors.length)
                    return monitors[cidx];
                // Disconnected monitor: NEVER fall back to Display 1 / primary monitor!
                return null;
            }
            let idx = -1;
            try {
                idx = win.get_monitor();
            } catch (_e) {}
            if (idx >= 0 && idx < monitors.length)
                return monitors[idx];
            const pidx = Main.layoutManager.primaryIndex;
            if (pidx >= 0 && pidx < monitors.length)
                return monitors[pidx];
            return monitors[0];
        }
        const mon = global.display.get_primary_monitor();
        const rect = global.display.get_monitor_geometry(mon);
        return { x: rect.x, y: rect.y, width: rect.width, height: rect.height };
    }

    _apply(win) {
        const entry = this._entries.get(win);
        if (!entry)
            return;
        const rect = this._rectFor(win);
        if (!rect) {
            entry.orphaned = true;
            entry.fading = false;
            try {
                const actor = win.get_compositor_private();
                if (actor) {
                    actor.remove_all_transitions();
                    actor.hide();
                    actor.opacity = 0;
                }
            } catch (_e) {}
            return;
        }
        entry.orphaned = false;

        let type = -1;
        try {
            if (win.get_window_type() !== Meta.WindowType.DESKTOP)
                win.set_type(Meta.WindowType.DESKTOP);
            type = win.get_window_type();
        } catch (_e) {}

        try {
            win.hide_from_window_list();
        } catch (_e) {}

        try {
            win.stick();
        } catch (_e) {}

        try {
            const f = win.get_frame_rect();
            if (f.x !== rect.x || f.width !== rect.width || f.height !== rect.height ||
                f.y < rect.y) {
                win.move_resize_frame(true, rect.x, rect.y, rect.width, rect.height);
                win.move_frame(true, rect.x, rect.y);
            }
        } catch (_e) {}

        const isWidget = this._isWidget(win);
        const widgetEdit = isWidget ? this._widgetsInteractive() : false;
        const actor = win.get_compositor_private();
        try {
            if (actor && actor.mapped)
                this._restackDesktopLayers();
        } catch (_e) {}

        if (actor) {
            try {
                // Normal mode: completely non-reactive + empty Wayland input region so desktop
                // icons & rubberband selection rectangles pass straight through untouched.
                // Edit Mode: reactive so widgets can be dragged cleanly on the desktop.
                actor.set_reactive(isWidget && widgetEdit);
                const f = win.get_frame_rect();
                const tx = rect.x - f.x;
                const ty = rect.y - f.y;
                if (actor.translation_x !== tx)
                    actor.translation_x = tx;
                if (actor.translation_y !== ty)
                    actor.translation_y = ty;
                const sized = (
                    type === Meta.WindowType.DESKTOP &&
                    f.width >= rect.width - 2 &&
                    f.height >= rect.height - 2
                );
                if (sized)
                    entry.ready = true;
                if (entry.hidden || !entry.ready) {
                    if (entry.fading) {
                        entry.fading = false;
                        actor.remove_all_transitions();
                    }
                    actor.hide();
                    actor.opacity = 0;
                } else {
                    actor.set_scale(1.0, 1.0);
                    actor.rotation_angle_z = 0;
                    this._fadeActorIn(actor, entry, 280);
                }
            } catch (_e) {}
        }

        try {
            const f = win.get_frame_rect();
            let apos = [];
            let asz = [];
            try {
                apos = actor?.get_transformed_position?.() ?? [];
                asz = actor?.get_transformed_size?.() ?? [];
            } catch (_e) {}
            const skip = (() => {
                try {
                    return win.is_skip_taskbar?.() ?? win.skip_taskbar;
                } catch (_e) {
                    return '?';
                }
            })();
            this._debug(`apply class=${win.get_wm_class?.()} title=${win.get_title?.()} type=${type} skip=${skip} hidden=${entry.hidden} frame=${f.x},${f.y},${f.width}x${f.height} target=${rect.x},${rect.y},${rect.width}x${rect.height} actorPos=${apos.map(Math.round)} actorSize=${asz.map(Math.round)} panelVis=${Main.layoutManager.panelBox?.visible}`);
        } catch (_e) {}
    }

    _scheduleApply(win) {
        const entry = this._entries.get(win);
        if (!entry || entry.scheduled)
            return;
        entry.scheduled = true;
        this._apply(win);

        // Re-apply after map/configure settles.
        const delays = [100, 400];
        for (const delay of delays) {
            const id = GLib.timeout_add(GLib.PRIORITY_DEFAULT, delay, () => {
                entry.timers.delete(id);
                if (this._entries.has(win))
                    this._apply(win);
                return GLib.SOURCE_REMOVE;
            });
            entry.timers.add(id);
        }
        GLib.timeout_add(GLib.PRIORITY_DEFAULT, 420, () => {
            entry.scheduled = false;
            return GLib.SOURCE_REMOVE;
        });
    }

    _fadeActorIn(actor, entry, durationMs = 280) {
        if (!actor || !entry)
            return;
        try {
            actor.set_scale(1.0, 1.0);
            actor.rotation_angle_z = 0;
            if (actor.visible && actor.opacity >= 254 && !entry.fading)
                return;
            if (entry.fading) {
                if (!actor.visible)
                    actor.show();
                return;
            }
            entry.fading = true;
            if (!actor.visible) {
                actor.opacity = 0;
                actor.show();
            }
            actor.ease({
                opacity: 255,
                duration: durationMs,
                mode: Clutter.AnimationMode.EASE_OUT_CUBIC,
                onStopped: () => {
                    if (entry)
                        entry.fading = false;
                },
            });
        } catch (_e) {
            entry.fading = false;
            try {
                actor.opacity = 255;
                actor.show();
            } catch (_e2) {}
        }
    }

    _maybeAnchor(win) {
        if (!this._isWorker(win) && !this._isWidget(win))
            return;

        if (!this._entries.has(win)) {
            let alreadyShown = false;
            try {
                const a = win.get_compositor_private();
                if (a && a.visible && a.opacity >= 250)
                    alreadyShown = true;
            } catch (_e) {}
            const entry = {
                signals: [],
                timers: new Set(),
                scheduled: false,
                hidden: false,
                ready: alreadyShown,
                fading: false,
            };
            this._entries.set(win, entry);
            // Safety reveal so a cold-spawned worker never stays permanently hidden
            // if Mutter reports a slightly smaller frame rect.
            const revealId = GLib.timeout_add(GLib.PRIORITY_DEFAULT, 350, () => {
                entry.timers.delete(revealId);
                if (this._entries?.has(win) && !entry.ready) {
                    entry.ready = true;
                    this._apply(win);
                }
                return GLib.SOURCE_REMOVE;
            });
            entry.timers.add(revealId);
            const safeConnect = (obj, sig, cb) => {
                try {
                    const id = obj.connect(sig, cb);
                    entry.signals.push([obj, id]);
                } catch (_e) {}
            };
            safeConnect(win, 'unmanaged', () => this._remove(win));
            safeConnect(win, 'position-changed', () => this._apply(win));
            safeConnect(win, 'size-changed', () => this._apply(win));
            safeConnect(win, 'notify::minimized', () => {
                try {
                    if (win.minimized)
                        win.unminimize();
                } catch (_e) {}
                this._apply(win);
            });
            const lowerIfMapped = () => {
                try {
                    const a = win.get_compositor_private();
                    if (a && a.mapped)
                        this._restackDesktopLayers();
                } catch (_e) {}
            };
            safeConnect(win, 'notify::appears-focused', lowerIfMapped);
            safeConnect(win, 'raised', lowerIfMapped);
        }
        this._scheduleApply(win);
        this._tick();
    }

    _inOverviewOrSwitch() {
        try {
            if (Main.overview?.visible || Main.overview?.animationInProgress)
                return true;
            const wa = Main.wm?._workspaceAnimation;
            if (wa && wa._switchData != null)
                return true;
            if (Main.screenShield?.locked)
                return true;
        } catch (_e) {}
        return false;
    }

    _detectCoverState() {
        let fullscreen = false;
        const monFs = new Set();
        const coveredMons = new Set();
        const monitors = Main.layoutManager?.monitors || [];
        try {
            const activeWs = global.workspace_manager.get_active_workspace();
            for (const actor of global.get_window_actors()) {
                const win = actor?.meta_window ?? actor?.get_meta_window?.();
                if (!win || this._isWorker(win) || this._isWidget(win))
                    continue;
                const wmCls = (win.get_wm_class?.() || '').toLowerCase();
                if (wmCls.includes('frame-tools') || wmCls.includes('frame-wallpaper'))
                    continue;
                const wtype = win.get_window_type();
                if (wtype === Meta.WindowType.DESKTOP || wtype === Meta.WindowType.DOCK)
                    continue;
                try {
                    if (win.is_skip_taskbar?.())
                        continue;
                } catch (_e) {}
                if (win.minimized || !win.showing_on_its_workspace())
                    continue;
                if (activeWs && !win.is_on_all_workspaces?.() &&
                    !win.located_on_workspace?.(activeWs))
                    continue;
                let isFs = false;
                try { isFs = Boolean(win.is_fullscreen()); } catch (_e) {}
                const monIdx = (() => {
                    if (isFs) {
                        try {
                            const mi = win.get_monitor();
                            if (mi >= 0 && mi < monitors.length)
                                return mi;
                        } catch (_e) {}
                    }
                    try {
                        if (typeof global.display.get_monitor_index_for_rect === 'function') {
                            const f = win.get_frame_rect();
                            if (f && f.width > 0 && f.height > 0) {
                                const ri = global.display.get_monitor_index_for_rect(f);
                                if (ri >= 0 && ri < monitors.length)
                                    return ri;
                            }
                        }
                    } catch (_e) {}
                    try { return win.get_monitor(); } catch (_e) { return 0; }
                })();
                const mon = (monIdx >= 0 && monIdx < monitors.length) ? monitors[monIdx] : null;
                let covers = false;
                let isMax = false;
                try {
                    isMax = Boolean(win.is_maximized?.() || win.get_maximized?.() === Meta.MaximizeFlags.BOTH);
                } catch (_e) {}
                if (!isFs && mon) {
                    try {
                        const f = win.get_frame_rect();
                        if (f.x <= mon.x + 2 && f.y <= mon.y + 2 &&
                            f.x + f.width >= mon.x + mon.width - 2 &&
                            f.y + f.height >= mon.y + mon.height - 2) {
                            isFs = true;
                            covers = true;
                        }
                    } catch (_e) {}
                }
                if (isFs) {
                    fullscreen = true;
                    covers = true;
                    if (monIdx >= 0)
                        monFs.add(monIdx);
                } else if (isMax) {
                    covers = true;
                }
                if (covers && monIdx >= 0)
                    coveredMons.add(monIdx);
            }
        } catch (_e) {}
        const occluded = monitors.length > 0
            ? (coveredMons.size >= monitors.length)
            : fullscreen;
        return { fullscreen, occluded, monFs, monOcc: coveredMons };
    }

    _sendIpcTo(sockName, cmd) {
        const rt = GLib.getenv('XDG_RUNTIME_DIR');
        if (!rt)
            return false;
        const path = GLib.build_filenamev([rt, sockName]);
        if (!GLib.file_test(path, GLib.FileTest.EXISTS))
            return false;
        try {
            const addr = Gio.UnixSocketAddress.new(path);
            const client = new Gio.SocketClient();
            const stream = client.connect(addr, null);
            const out = stream.get_output_stream();
            const bytes = new TextEncoder().encode(`${cmd}\n`);
            out.write_all(bytes, null);
            out.flush(null);
            out.close(null);
            stream.close(null);
            return true;
        } catch (_e) {
            return false;
        }
    }

    _sendIpc(cmd) {
        return this._sendIpcTo('purrallax.sock', cmd);
    }

    _syncWidgetsPause(paused) {
        const rt = GLib.getenv('XDG_RUNTIME_DIR');
        const sock = rt ? GLib.build_filenamev([rt, 'purrallax-widgets.sock']) : null;
        if (!sock || !GLib.file_test(sock, GLib.FileTest.EXISTS)) {
            this._lastWidgetPaused = null;
            this._lastWidgetSockIno = null;
            return;
        }
        let ino = null;
        try {
            const st = Gio.File.new_for_path(sock)
                .query_info('id::file', Gio.FileQueryInfoFlags.NONE, null);
            ino = st?.get_attribute_string?.('id::file') ?? null;
        } catch (_e) {}
        if (ino && this._lastWidgetSockIno && ino !== this._lastWidgetSockIno)
            this._lastWidgetPaused = null;
        this._lastWidgetSockIno = ino;
        if (this._lastWidgetPaused === paused)
            return;
        if (this._sendIpcTo('purrallax-widgets.sock', paused ? 'pause on' : 'pause off'))
            this._lastWidgetPaused = paused;
        else
            this._lastWidgetPaused = null;
    }

    _widgetMonitorIndices() {
        const monitors = Main.layoutManager?.monitors || [];
        const mons = new Set();
        if (this._entries) {
            for (const w of this._entries.keys()) {
                if (!this._isWidget(w))
                    continue;
                const title = w.get_title?.() || '';
                if (title.includes('[span]')) {
                    for (let i = 0; i < monitors.length; i++)
                        mons.add(i);
                    continue;
                }
                let mi = -1;
                const m = title.match(/\[mon:([^\]]+)\]/);
                if (m) {
                    const key = m[1].trim();
                    if (/^\d+$/.test(key)) {
                        const want = parseInt(key, 10);
                        if (want >= 0 && want < monitors.length)
                            mi = want;
                    } else {
                        mi = this._monitorIndexForConnector(key);
                    }
                }
                if (mi < 0) {
                    try {
                        const rect = this._rectFor(w);
                        if (typeof global.display.get_monitor_index_for_rect === 'function' &&
                            rect && rect.width > 0 && rect.height > 0) {
                            mi = global.display.get_monitor_index_for_rect(rect);
                        }
                    } catch (_e) {}
                }
                if (mi < 0) {
                    try { mi = w.get_monitor(); } catch (_e) {}
                }
                if (mi >= 0 && (monitors.length === 0 || mi < monitors.length))
                    mons.add(mi);
            }
        }
        if (mons.size === 0) {
            const pidx = Main.layoutManager?.primaryIndex ?? 0;
            mons.add(pidx >= 0 ? pidx : 0);
        }
        return mons;
    }

    _syncDaemonState() {
        const { fullscreen: fs, occluded: occ, monFs, monOcc } = this._detectCoverState();
        const locked = Boolean(Main.screenShield?.locked);
        /* Only pause widgets on lock or when every monitor showing widgets is fullscreen
         * (never hide/pause widgets on monitor 1 when another monitor is fullscreen). */
        const widgetMons = this._widgetMonitorIndices();
        let widgetsFs = widgetMons.size > 0;
        for (const mi of widgetMons) {
            if (!monFs.has(mi)) {
                widgetsFs = false;
                break;
            }
        }
        this._syncWidgetsPause(!this._widgetsEditMode() && Boolean(locked || widgetsFs));

        const rt = GLib.getenv('XDG_RUNTIME_DIR');
        if (!rt)
            return;

        // Shared "All Displays" daemon socket
        const sock = GLib.build_filenamev([rt, 'purrallax.sock']);
        const present = GLib.file_test(sock, GLib.FileTest.EXISTS);
        if (!present) {
            this._socketPresent = false;
            this._lastFullscreen = null;
            this._lastOccluded = null;
            this._lastLock = null;
        } else {
            const reconnect = !this._socketPresent;
            this._socketPresent = true;
            if (reconnect || this._lastFullscreen !== fs) {
                if (this._sendIpc(`fullscreen ${fs ? 'on' : 'off'}`))
                    this._lastFullscreen = fs;
                else
                    this._lastFullscreen = null;
            }
            if (reconnect || this._lastOccluded !== occ) {
                if (this._sendIpc(`occluded ${occ ? 'on' : 'off'}`))
                    this._lastOccluded = occ;
                else
                    this._lastOccluded = null;
            }
            if (reconnect || this._lastLock !== locked) {
                if (this._sendIpc(`lock ${locked ? 'on' : 'off'}`))
                    this._lastLock = locked;
                else
                    this._lastLock = null;
            }
        }

        // Independent per-monitor daemon sockets (purrallax-m-<connector>.sock or legacy purrallax-m<N>.sock)
        // Each monitor pauses/resumes strictly on its OWN fullscreen/covered state!
        if (!this._monSockState)
            this._monSockState = new Map();
        const monitors = Main.layoutManager?.monitors || [];
        const activeKeys = new Set();
        try {
            const dir = Gio.File.new_for_path(rt);
            const en = dir.enumerate_children('standard::name', Gio.FileQueryInfoFlags.NONE, null);
            let info;
            while ((info = en.next_file(null)) !== null) {
                const fn = info.get_name();
                if (!fn.startsWith('purrallax-m') || !fn.endsWith('.sock'))
                    continue;
                let midx = -1;
                if (fn.startsWith('purrallax-m-')) {
                    const conn = fn.slice('purrallax-m-'.length, -'.sock'.length);
                    midx = this._monitorIndexForConnector(conn);
                } else {
                    const mnum = fn.match(/^purrallax-m(\d+)\.sock$/);
                    if (mnum)
                        midx = parseInt(mnum[1], 10);
                }
                if (midx < 0 || midx >= monitors.length)
                    continue;
                activeKeys.add(fn);
                let ino = null;
                try {
                    const st = Gio.File.new_for_path(GLib.build_filenamev([rt, fn]))
                        .query_info('id::file', Gio.FileQueryInfoFlags.NONE, null);
                    ino = st?.get_attribute_string?.('id::file') ?? null;
                } catch (_e) {}
                let prev = this._monSockState.get(fn);
                if (!prev || (ino && prev.ino && prev.ino !== ino)) {
                    prev = { fs: null, occ: null, lock: null, ino };
                } else if (ino) {
                    prev.ino = ino;
                }
                const mfs = monFs.has(midx);
                const mocc = monOcc.has(midx);
                if (prev.fs !== mfs) {
                    if (this._sendIpcTo(fn, `fullscreen ${mfs ? 'on' : 'off'}`))
                        prev.fs = mfs;
                    else
                        prev.fs = null;
                }
                if (prev.occ !== mocc) {
                    if (this._sendIpcTo(fn, `occluded ${mocc ? 'on' : 'off'}`))
                        prev.occ = mocc;
                    else
                        prev.occ = null;
                }
                if (prev.lock !== locked) {
                    if (this._sendIpcTo(fn, `lock ${locked ? 'on' : 'off'}`))
                        prev.lock = locked;
                    else
                        prev.lock = null;
                }
                this._monSockState.set(fn, prev);
            }
            en.close(null);
        } catch (_e) {}
        for (const k of Array.from(this._monSockState.keys())) {
            if (!activeKeys.has(k))
                this._monSockState.delete(k);
        }
    }

    _tick() {
        if (!this._entries)
            return;

        this._syncDaemonState();

        let editChanged = false;
        if (this._entries.size > 0) {
            const hasWidget = Array.from(this._entries.keys()).some(w => this._isWidget(w));
            if (hasWidget) {
                const em = this._widgetsInteractive();
                if (this._lastWidgetEdit !== em) {
                    this._lastWidgetEdit = em;
                    editChanged = true;
                }
            }
        }
        if (editChanged) {
            for (const w of this._entries.keys()) {
                if (this._isWidget(w))
                    this._apply(w);
            }
        }

        const hide = this._inOverviewOrSwitch();
        if (this._panelBackdrops) {
            for (const { bd, panelBox, panel } of this._panelBackdrops.values()) {
                try {
                    const wantVis = Boolean(panelBox?.visible && panel?.visible);
                    if (bd.visible !== wantVis)
                        bd.visible = wantVis;
                    const parent = panelBox?.get_parent?.();
                    if (parent && bd.get_parent?.() === parent && bd.get_next_sibling?.() !== panelBox)
                        parent.set_child_below_sibling(bd, panelBox);
                } catch (_e) {}
            }
        }
        this._queueBackdropSync();
        for (const [win, entry] of this._entries) {
            const actor = win.get_compositor_private();
            if (!actor)
                continue;
            if (hide || entry.orphaned) {
                if (!entry.hidden || actor.visible) {
                    entry.hidden = true;
                    entry.fading = false;
                    try {
                        actor.remove_all_transitions();
                        actor.hide();
                        actor.opacity = 0;
                    } catch (_e) {}
                    this._debug('hide actor');
                }
            } else if (entry.hidden || (entry.ready && (!actor.visible || (actor.opacity < 254 && !entry.fading)))) {
                entry.hidden = false;
                if (entry.ready)
                    this._fadeActorIn(actor, entry, 260);
                this._apply(win);
                this._debug('show actor');
            } else {
                // Keep covering the top bar if Mutter/animations reset translation.
                try {
                    const rect = this._rectFor(win);
                    if (rect) {
                        const f = win.get_frame_rect();
                        const tx = rect.x - f.x;
                        const ty = rect.y - f.y;
                        if (actor.translation_x !== tx)
                            actor.translation_x = tx;
                        if (actor.translation_y !== ty)
                            actor.translation_y = ty;
                    }
                } catch (_e) {}
            }
        }
    }

    _barsConfPath() {
        const xdg = GLib.getenv('XDG_CONFIG_HOME');
        const base = (xdg && xdg.length > 0) ? xdg : GLib.build_filenamev([GLib.get_home_dir(), '.config']);
        return GLib.build_filenamev([base, 'purrallax', 'bars.conf']);
    }

    _setupBarsMonitor() {
        try {
            const file = Gio.File.new_for_path(this._barsConfPath());
            this._barsMonitor = file.monitor_file(Gio.FileMonitorFlags.WATCH_MOVES, null);
            this._barsMonitorId = this._barsMonitor.connect('changed', (_m, _f, _o, eventType) => {
                if (
                    eventType === Gio.FileMonitorEvent.CHANGED ||
                    eventType === Gio.FileMonitorEvent.CREATED ||
                    eventType === Gio.FileMonitorEvent.DELETED ||
                    eventType === Gio.FileMonitorEvent.CHANGES_DONE_HINT ||
                    eventType === Gio.FileMonitorEvent.MOVED_IN ||
                    eventType === Gio.FileMonitorEvent.RENAMED
                ) {
                    this._readBarsConf();
                    this._applyBarAppearance();
                }
            });
        } catch (e) {
            this._debug(`bars monitor error: ${e}`);
        }
    }

    _readBarsConf() {
        let trans = false;
        let blur = false;
        const path = this._barsConfPath();
        try {
            if (GLib.file_test(path, GLib.FileTest.EXISTS)) {
                const [ok, raw] = GLib.file_get_contents(path);
                if (ok && raw) {
                    const text = new TextDecoder().decode(raw);
                    for (const rawLine of text.split('\n')) {
                        const line = rawLine.trim();
                        if (line.startsWith('translucent_bars=')) {
                            const v = line.slice(17).trim();
                            trans = (v === '1' || v === 'true' || v === 'on');
                        } else if (line.startsWith('dynamic_blur=')) {
                            const v = line.slice(13).trim();
                            blur = (v === '1' || v === 'true' || v === 'on');
                        }
                    }
                }
            }
        } catch (e) {
            this._debug(`bars read error: ${e}`);
        }
        this._translucentBars = trans;
        this._dynamicBlur = blur;
        this._debug(`bars conf: translucent=${trans} blur=${blur}`);
    }

    _findBarTargets() {
        const panels = [];
        const panelBoxes = [];
        const dockTargets = [];
        const seen = new Set();

        const pushUnique = (arr, actor) => {
            if (actor && !seen.has(actor)) {
                seen.add(actor);
                arr.push(actor);
            }
        };

        if (Main.panel)
            pushUnique(panels, Main.panel);
        if (Main.layoutManager?.panelBox)
            pushUnique(panelBoxes, Main.layoutManager.panelBox);

        const findDashBg = (actor, depth) => {
            if (!actor || depth > 6)
                return null;
            try {
                if (actor._background)
                    return actor._background;
                const cls = actor.get_style_class_name?.() || '';
                if (cls.includes('dash-background'))
                    return actor;
                for (const ch of actor.get_children?.() || []) {
                    const found = findDashBg(ch, depth + 1);
                    if (found)
                        return found;
                }
            } catch (_e) {}
            return null;
        };

        const pushDockTarget = (anchorChild, layerParent, bg, containerForRedirect = null) => {
            if (!anchorChild || !layerParent || !bg || seen.has(bg))
                return;
            seen.add(bg);
            dockTargets.push({ anchorChild, layerParent, bg, containerForRedirect });
        };

        try {
            for (const child of Main.uiGroup.get_children()) {
                const name = child.get_name?.() || '';
                if (name === 'panelBox') {
                    pushUnique(panelBoxes, child);
                    if (child.get_n_children?.() === 1)
                        pushUnique(panels, child.get_child_at_index(0));
                } else if (name === 'dashtodockContainer') {
                    const slider = child._slider;
                    const cp = slider?.get_child?.();
                    const dash = cp?.get_children?.()?.find(c => c.get_name?.() === 'dash');
                    const bg = dash?._background ?? findDashBg(child, 0);
                    // Anchor directly inside Main.uiGroup below dashtodockContainer so
                    // St.BoxLayout never pushes the blur pill sideways from the icons.
                    if (bg)
                        pushDockTarget(child, Main.uiGroup, bg, cp ?? null);
                }
            }
        } catch (_e) {}

        try {
            const ovDash = Main.overview?.dash;
            if (ovDash?._background && ovDash.get_parent?.())
                pushDockTarget(ovDash, ovDash.get_parent(), ovDash._background, null);
        } catch (_e) {}

        return { panels, panelBoxes, dockTargets };
    }

    _destroyDockBackdrops() {
        if (!this._dockBackdrops)
            return;
        for (const rec of this._dockBackdrops.values()) {
            for (const [obj, id] of rec.sigs) {
                try {
                    obj.disconnect(id);
                } catch (_e) {}
            }
            try {
                if (rec.savedRedirect !== null && rec.redirectTarget)
                    rec.redirectTarget.offscreen_redirect = rec.savedRedirect;
            } catch (_e) {}
            try {
                rec.bd.remove_effect_by_name(BLUR_EFFECT_NAME);
                const p = rec.bd.get_parent?.();
                if (p)
                    p.remove_child(rec.bd);
                rec.bd.destroy();
            } catch (_e) {}
        }
        this._dockBackdrops.clear();
    }

    _updateDockBackdropGeometry(rec) {
        if (!rec?.bd || !rec?.bg || !rec?.parent)
            return;
        try {
            const [bx, by] = rec.bg.get_transformed_position();
            const [bw, bh] = rec.bg.get_transformed_size();
            const [px, py] = rec.parent.get_transformed_position();
            const scale = St.ThemeContext.get_for_stage(global.stage).scale_factor || 1;
            const visible = Boolean(rec.bg.mapped && rec.anchor.visible && bw > 2 && bh > 2);
            if (!visible) {
                if (rec.bd.visible)
                    rec.bd.visible = false;
                return;
            }
            const lx = (bx - px) / scale;
            const ly = (by - py) / scale;
            const lw = bw / scale;
            const lh = bh / scale;
            const node = rec.bg.get_theme_node?.();
            let rad = 16;
            if (node) {
                const rPx = Math.max(
                    node.get_border_radius(St.Corner.TOPLEFT),
                    node.get_border_radius(St.Corner.TOPRIGHT),
                    node.get_border_radius(St.Corner.BOTTOMLEFT),
                    node.get_border_radius(St.Corner.BOTTOMRIGHT),
                );
                if (rPx > 0)
                    rad = Math.round(rPx / scale);
            }
            const blur = Boolean(this._dynamicBlur);
            const tint = blur ? 'rgba(18, 18, 26, 0.22)' : 'rgba(16, 16, 22, 0.30)';
            const wantStyle = blur ? 'background-color: transparent;' : `background-color: ${tint}; border-radius: ${rad}px;`;
            const key = `${Math.round(lx)},${Math.round(ly)},${Math.round(lw)},${Math.round(lh)},${rad},${blur}`;
            if (rec._lastKey === key) {
                if (!rec.bd.visible)
                    rec.bd.visible = true;
                return;
            }
            rec._lastKey = key;
            rec.bd.set_position(Math.round(lx), Math.round(ly));
            rec.bd.set_size(Math.round(lw), Math.round(lh));
            if (rec.bd.get_parent?.() === rec.parent && rec.bd.get_next_sibling?.() !== rec.anchor)
                rec.parent.set_child_below_sibling(rec.bd, rec.anchor);
            if (rec.bd.get_style?.() !== wantStyle)
                rec.bd.set_style(wantStyle);
            const fx = rec.bd.get_effect?.(BLUR_EFFECT_NAME);
            if (fx && typeof fx.setCornerRadius === 'function')
                fx.setCornerRadius(rad);
            if (!rec.bd.visible)
                rec.bd.visible = true;
        } catch (_e) {}
    }

    _queueBackdropSync() {
        if (this._stageUpdateId || !this._entries)
            return;
        if (
            (!this._dockBackdrops || this._dockBackdrops.size === 0) &&
            (!this._popupActors || this._popupActors.size === 0)
        )
            return;
        try {
            this._stageUpdateId = global.stage.connect('before-update', () => {
                const id = this._stageUpdateId;
                this._stageUpdateId = 0;
                if (id) {
                    try { global.stage.disconnect(id); } catch (_e) {}
                }
                if (!this._entries)
                    return;
                this._updateAllDockBackdropGeometry();
                this._updateAllPopupBackdropGeometry();
            });
            global.stage.schedule_update();
        } catch (_e) {
            this._stageUpdateId = 0;
        }
    }

    _updateAllDockBackdropGeometry() {
        if (!this._dockBackdrops)
            return;
        for (const rec of this._dockBackdrops.values())
            this._updateDockBackdropGeometry(rec);
    }

    _syncDockBackdrop(target, blur) {
        const { anchorChild, layerParent, bg, containerForRedirect } = target;
        if (!anchorChild || !layerParent || !bg || !this._dockBackdrops)
            return;
        let rec = this._dockBackdrops.get(bg);
        if (!rec || rec.bd.get_parent?.() !== layerParent) {
            if (rec) {
                for (const [obj, id] of rec.sigs) {
                    try { obj.disconnect(id); } catch (_e) {}
                }
                try { rec.bd.destroy(); } catch (_e) {}
            }
            let savedRedirect = null;
            if (containerForRedirect) {
                try {
                    if (containerForRedirect.offscreen_redirect === Clutter.OffscreenRedirect.ALWAYS) {
                        savedRedirect = Clutter.OffscreenRedirect.ALWAYS;
                        containerForRedirect.offscreen_redirect = Clutter.OffscreenRedirect.AUTOMATIC_FOR_OPACITY;
                    }
                } catch (_e) {}
            }
            const bd = new St.Widget({
                name: 'purrallax-dock-blur',
                reactive: false,
            });
            try {
                layerParent.insert_child_below(bd, anchorChild);
            } catch (_e) {
                layerParent.insert_child_at_index(bd, 0);
            }
            rec = {
                bd,
                anchor: anchorChild,
                parent: layerParent,
                redirectTarget: containerForRedirect,
                bg,
                sigs: [],
                savedRedirect,
            };
            const keepDockTransparent = () => {
                if (!this._translucentBars && !this._dynamicBlur)
                    return;
                if (this._applyingBarStyles)
                    return;
                this._applyingBarStyles = true;
                try {
                    const want = this._dynamicBlur ? DOCK_BG_TRANSPARENT_STYLE : DOCK_BG_TRANS_ONLY_STYLE;
                    if (bg.get_style?.() !== want)
                        bg.set_style(want);
                } catch (_e) {
                } finally {
                    this._applyingBarStyles = false;
                }
                this._queueBackdropSync();
            };
            const connectSafe = (obj, sig, fn) => {
                try {
                    const id = obj.connect(sig, fn);
                    rec.sigs.push([obj, id]);
                } catch (_e) {}
            };
            connectSafe(bg, 'style-changed', keepDockTransparent);
            connectSafe(bg, 'notify::allocation', () => this._queueBackdropSync());
            connectSafe(anchorChild, 'notify::allocation', () => this._queueBackdropSync());
            connectSafe(anchorChild, 'notify::visible', () => this._queueBackdropSync());
            connectSafe(anchorChild, 'destroy', () => {
                this._dockBackdrops?.delete(bg);
                for (const [o, id] of rec.sigs) {
                    try { o.disconnect(id); } catch (_e) {}
                }
                try { rec.bd.destroy(); } catch (_e) {}
            });
            this._dockBackdrops.set(bg, rec);
        }
        this._setActorBlur(rec.bd, blur, 38, 0.78, Shell.BlurMode.BACKGROUND, 16);
        const wantBg = blur ? DOCK_BG_TRANSPARENT_STYLE : DOCK_BG_TRANS_ONLY_STYLE;
        this._setActorStyle(bg, wantBg);
        this._queueBackdropSync();
    }

    _hasPopupTargetClass(actor) {
        if (!(actor instanceof St.Widget))
            return false;
        const cls = actor.get_style_class_name?.() || '';
        if (!cls)
            return false;
        for (const token of cls.split(/\s+/)) {
            if (POPUP_TARGET_CLASSES.has(token))
                return true;
        }
        return false;
    }

    _findPopupUiAnchor(actor) {
        let cur = actor;
        while (cur) {
            const p = cur.get_parent?.();
            if (!p)
                return null;
            if (p === Main.uiGroup)
                return { anchor: cur, parent: Main.uiGroup };
            cur = p;
        }
        return null;
    }

    _effectiveOpacity(actor, anchor) {
        let op = 1.0;
        let cur = actor;
        for (let i = 0; i < 10 && cur; i++) {
            const v = cur.opacity;
            if (typeof v === 'number')
                op *= Math.max(0, Math.min(255, v)) / 255;
            if (cur === anchor)
                break;
            cur = cur.get_parent?.();
        }
        return op;
    }

    _updatePopupBackdropGeometry(rec) {
        if (!rec?.bd || !rec?.actor || !rec?.anchor || !rec?.parent)
            return;
        try {
            const blur = Boolean(this._dynamicBlur);
            if (!blur) {
                if (rec.bd.visible)
                    rec.bd.visible = false;
                return;
            }
            if (!rec.actor.mapped || !rec.anchor.visible) {
                if (rec.bd.visible)
                    rec.bd.visible = false;
                return;
            }
            const [ax, ay] = rec.actor.get_transformed_position();
            const [aw, ah] = rec.actor.get_transformed_size();
            const [px, py] = rec.parent.get_transformed_position();
            const effOp = this._effectiveOpacity(rec.actor, rec.anchor);
            if (aw <= 4 || ah <= 4 || effOp <= 0.02) {
                if (rec.bd.visible)
                    rec.bd.visible = false;
                return;
            }
            const scale = St.ThemeContext.get_for_stage(global.stage).scale_factor || 1;
            const lx = Math.round((ax - px) / scale);
            const ly = Math.round((ay - py) / scale);
            const lw = Math.round(aw / scale);
            const lh = Math.round(ah / scale);
            const opByte = Math.round(effOp * 255);
            const node = rec.actor.get_theme_node?.();
            let rad = 18;
            if (node) {
                const rPx = Math.max(
                    node.get_border_radius(St.Corner.TOPLEFT),
                    node.get_border_radius(St.Corner.TOPRIGHT),
                    node.get_border_radius(St.Corner.BOTTOMLEFT),
                    node.get_border_radius(St.Corner.BOTTOMRIGHT),
                );
                if (rPx > 0)
                    rad = Math.round(rPx / scale);
            }
            const key = `${lx},${ly},${lw},${lh},${rad},${opByte}`;
            if (rec._lastKey === key && rec.bd.visible)
                return;
            rec._lastKey = key;
            rec.bd.set_position(lx, ly);
            rec.bd.set_size(lw, lh);
            rec.bd.opacity = opByte;
            if (rec.bd.get_parent?.() === rec.parent && rec.bd.get_next_sibling?.() !== rec.anchor)
                rec.parent.set_child_below_sibling(rec.bd, rec.anchor);
            const fx = rec.bd.get_effect?.(BLUR_EFFECT_NAME);
            if (fx && typeof fx.setCornerRadius === 'function')
                fx.setCornerRadius(rad);
            else {
                const wantStyle = `background-color: rgba(20, 20, 28, 0.42); border-radius: ${rad}px;`;
                if (rec.bd.get_style?.() !== wantStyle)
                    rec.bd.set_style(wantStyle);
            }
            if (!rec.bd.visible)
                rec.bd.visible = true;
        } catch (_e) {}
    }

    _updateAllPopupBackdropGeometry() {
        if (!this._popupActors)
            return;
        for (const rec of this._popupActors.values())
            this._updatePopupBackdropGeometry(rec);
    }

    _pulsePopupSync(durationMs = 260) {
        if (this._popupPulseTimer) {
            try { GLib.source_remove(this._popupPulseTimer); } catch (_e) {}
            this._popupPulseTimer = 0;
        }
        const deadline = GLib.get_monotonic_time() + durationMs * 1000;
        this._popupPulseTimer = GLib.timeout_add(GLib.PRIORITY_DEFAULT, 16, () => {
            if (!this._popupActors || (!this._dynamicBlur && !this._translucentBars)) {
                this._popupPulseTimer = 0;
                return GLib.SOURCE_REMOVE;
            }
            this._queueBackdropSync();
            if (GLib.get_monotonic_time() >= deadline) {
                this._popupPulseTimer = 0;
                return GLib.SOURCE_REMOVE;
            }
            return GLib.SOURCE_CONTINUE;
        });
    }

    _destroyPopupBackdrop(rec) {
        if (!rec)
            return;
        for (const [obj, id] of rec.sigs || []) {
            try { obj.disconnect(id); } catch (_e) {}
        }
        rec.sigs = [];
        if (rec.bd) {
            try {
                rec.bd.remove_effect_by_name(BLUR_EFFECT_NAME);
                const p = rec.bd.get_parent?.();
                if (p)
                    p.remove_child(rec.bd);
                rec.bd.destroy();
            } catch (_e) {}
            rec.bd = null;
        }
    }

    _stylePopupActor(actor) {
        if (!actor || !this._popupActors)
            return;
        const name = actor.get_name?.() || '';
        if (name.startsWith('purrallax-'))
            return;
        const trans = Boolean(this._translucentBars);
        const blur = Boolean(this._dynamicBlur);
        if (!trans && !blur)
            return;

        // Avoid double-blurring nested popup children (e.g. notification inside calendar).
        let p = actor.get_parent?.();
        for (let i = 0; i < 6 && p; i++) {
            if (this._popupActors.has(p))
                return;
            p = p.get_parent?.();
        }

        let rec = this._popupActors.get(actor);
        if (!rec) {
            let origStyle = null;
            try { origStyle = actor.get_style?.() ?? null; } catch (_e) {}
            let destroyId = 0;
            try {
                destroyId = actor.connect('destroy', () => {
                    const r = this._popupActors?.get(actor);
                    if (r)
                        this._destroyPopupBackdrop(r);
                    this._popupActors?.delete(actor);
                    this._blurredActors?.delete(actor);
                });
            } catch (_e) {}
            rec = { actor, origStyle, destroyId, bd: null, anchor: null, parent: null, sigs: [] };
            this._popupActors.set(actor, rec);
        }

        // Never leave direct Shell.BlurEffect on the popup content container itself —
        // GNOME 51 skips/breaks BACKGROUND blur on animated containers with children.
        try {
            actor.remove_effect_by_name(BLUR_EFFECT_NAME);
            this._blurredActors?.delete(actor);
        } catch (_e) {}

        const wantStyle = blur ? POPUP_BLUR_OVERLAY_STYLE : POPUP_TRANS_STYLE;
        try {
            if (actor.get_style?.() !== wantStyle)
                actor.set_style(wantStyle);
        } catch (_e) {}

        if (blur) {
            const found = this._findPopupUiAnchor(actor);
            if (found && (!rec.bd || rec.bd.get_parent?.() !== found.parent)) {
                this._destroyPopupBackdrop(rec);
                const bd = new St.Widget({
                    name: 'purrallax-popup-blur',
                    reactive: false,
                    visible: false,
                });
                try {
                    found.parent.insert_child_below(bd, found.anchor);
                } catch (_e) {
                    found.parent.insert_child_at_index(bd, 0);
                }
                rec.bd = bd;
                rec.anchor = found.anchor;
                rec.parent = found.parent;
                this._setActorBlur(bd, true, 44, 0.72, Shell.BlurMode.BACKGROUND, 18);
                const bind = (obj, sig, fn) => {
                    try {
                        const id = obj.connect(sig, fn);
                        rec.sigs.push([obj, id]);
                    } catch (_e) {}
                };
                const onGeom = () => this._queueBackdropSync();
                const onAnim = () => {
                    this._queueBackdropSync();
                    this._pulsePopupSync(260);
                };
                bind(actor, 'notify::allocation', onGeom);
                bind(actor, 'notify::opacity', onGeom);
                bind(actor, 'notify::visible', onAnim);
                bind(actor, 'notify::mapped', onAnim);
                bind(found.anchor, 'notify::allocation', onGeom);
                bind(found.anchor, 'notify::opacity', onGeom);
                bind(found.anchor, 'notify::visible', onAnim);
                bind(found.anchor, 'notify::translation-x', onGeom);
                bind(found.anchor, 'notify::translation-y', onGeom);
            } else if (rec.bd) {
                this._setActorBlur(rec.bd, true, 44, 0.72, Shell.BlurMode.BACKGROUND, 18);
            }
            this._queueBackdropSync();
        } else {
            this._destroyPopupBackdrop(rec);
        }
    }

    _scanPopupTree(root, depth = 0) {
        if (!root || depth > 7)
            return;
        const name = root.get_name?.() || '';
        if (name.startsWith('purrallax-'))
            return;
        try {
            if (root._delegate?._overlay)
                this._trackPopupContainer(root._delegate._overlay);
        } catch (_e) {}
        if (this._hasPopupTargetClass(root)) {
            this._stylePopupActor(root);
            return;
        }
        try {
            const children = root.get_children?.() || [];
            for (const ch of children)
                this._scanPopupTree(ch, depth + 1);
        } catch (_e) {}
    }

    _queuePopupScan(actor) {
        if (!actor || !this._popupQueue)
            return;
        this._popupQueue.add(actor);
        if (this._popupQueueId)
            return;
        this._popupQueueId = GLib.idle_add(GLib.PRIORITY_DEFAULT, () => {
            this._popupQueueId = 0;
            if (!this._popupQueue || (!this._translucentBars && !this._dynamicBlur)) {
                this._popupQueue?.clear();
                return GLib.SOURCE_REMOVE;
            }
            const batch = Array.from(this._popupQueue);
            this._popupQueue.clear();
            for (const a of batch)
                this._scanPopupTree(a, 0);
            return GLib.SOURCE_REMOVE;
        });
    }

    _trackPopupContainer(container) {
        if (!container || !this._popupContainers || this._popupContainers.has(container))
            return;
        try {
            const sid = container.connect('child-added', (_c, child) => {
                if (this._translucentBars || this._dynamicBlur)
                    this._queuePopupScan(child);
            });
            this._popupContainers.set(container, sid);
            if (this._translucentBars || this._dynamicBlur) {
                for (const ch of container.get_children?.() || [])
                    this._scanPopupTree(ch, 0);
            }
        } catch (_e) {}
    }

    _setupPopupTracking() {
        this._trackPopupContainer(Main.uiGroup);
        this._trackPopupContainer(Main.layoutManager?.modalDialogGroup);
        this._trackPopupContainer(Main.layoutManager?.screenShieldGroup);
        this._trackPopupContainer(Main.messageTray?._bannerBin);
        this._trackPopupContainer(Main.panel?.statusArea?.quickSettings?.menu?._overlay);
        this._trackPopupContainer(global.window_group);
    }

    _restorePopupActors() {
        if (this._popupPulseTimer) {
            try { GLib.source_remove(this._popupPulseTimer); } catch (_e) {}
            this._popupPulseTimer = 0;
        }
        if (this._popupQueueId) {
            try { GLib.source_remove(this._popupQueueId); } catch (_e) {}
            this._popupQueueId = 0;
        }
        this._popupQueue?.clear();
        if (!this._popupActors)
            return;
        for (const [actor, rec] of this._popupActors) {
            this._destroyPopupBackdrop(rec);
            try {
                if (rec.destroyId)
                    actor.disconnect(rec.destroyId);
            } catch (_e) {}
            try {
                actor.remove_effect_by_name(BLUR_EFFECT_NAME);
                actor.set_style(rec.origStyle);
            } catch (_e) {}
            this._blurredActors?.delete(actor);
        }
        this._popupActors.clear();
    }

    _teardownPopupTracking() {
        this._restorePopupActors();
        if (!this._popupContainers)
            return;
        for (const [container, sid] of this._popupContainers) {
            try { container.disconnect(sid); } catch (_e) {}
        }
        this._popupContainers.clear();
    }

    _setActorStyle(actor, style) {
        if (!actor || !this._origStyles)
            return;
        try {
            if (!this._origStyles.has(actor)) {
                this._origStyles.set(actor, actor.get_style?.() ?? null);
                if (this._origStyleDestroyIds && !this._origStyleDestroyIds.has(actor)) {
                    try {
                        const did = actor.connect('destroy', () => {
                            this._origStyles?.delete(actor);
                            this._origStyleDestroyIds?.delete(actor);
                            this._blurredActors?.delete(actor);
                        });
                        this._origStyleDestroyIds.set(actor, did);
                    } catch (_e) {}
                }
            }
            actor.set_style(style);
        } catch (_e) {}
    }

    _destroyPanelBackdrops() {
        if (this._panelStyleSigs) {
            for (const [panel, id] of this._panelStyleSigs) {
                try {
                    panel.disconnect(id);
                } catch (_e) {}
            }
            this._panelStyleSigs.clear();
        }
        if (this._panelBackdrops) {
            for (const { bd } of this._panelBackdrops.values()) {
                try {
                    bd.remove_effect_by_name(BLUR_EFFECT_NAME);
                    const p = bd.get_parent?.();
                    if (p)
                        p.remove_child(bd);
                    bd.destroy();
                } catch (_e) {}
            }
            this._panelBackdrops.clear();
        }
    }

    _keepPanelsTransparent() {
        if (!this._translucentBars && !this._dynamicBlur)
            return;
        if (this._applyingBarStyles || !this._panelStyleSigs)
            return;
        this._applyingBarStyles = true;
        try {
            for (const panel of this._panelStyleSigs.keys()) {
                try {
                    if (panel.get_style?.() !== PANEL_TRANSPARENT_STYLE)
                        panel.set_style(PANEL_TRANSPARENT_STYLE);
                } catch (_e) {}
            }
        } finally {
            this._applyingBarStyles = false;
        }
    }

    _syncPanelBackdrop(panelBox, panel, blur) {
        if (!panelBox || !panel || !this._panelBackdrops)
            return;
        const parent = panelBox.get_parent?.() ?? Main.uiGroup;
        if (!parent)
            return;
        let rec = this._panelBackdrops.get(panelBox);
        let bd = rec?.bd ?? null;
        if (!bd || bd.get_parent?.() !== parent) {
            if (bd) {
                try {
                    bd.get_parent?.()?.remove_child(bd);
                    bd.destroy();
                } catch (_e) {}
            }
            bd = new St.Widget({
                name: 'purrallax-panel-blur',
                reactive: false,
            });
            bd.add_constraint(new Clutter.BindConstraint({
                source: panelBox,
                coordinate: Clutter.BindCoordinate.SIZE,
            }));
            bd.add_constraint(new Clutter.BindConstraint({
                source: panelBox,
                coordinate: Clutter.BindCoordinate.POSITION,
            }));
            parent.insert_child_below(bd, panelBox);
            this._panelBackdrops.set(panelBox, { bd, panelBox, panel });
        } else {
            rec.panel = panel;
            if (bd.get_next_sibling?.() !== panelBox)
                parent.set_child_below_sibling(bd, panelBox);
        }
        bd.visible = Boolean(panelBox.visible && panel.visible);
        const style = blur ? 'background-color: transparent; border-bottom: 1px solid rgba(255, 255, 255, 0.08);' : PANEL_BACKDROP_TRANS_STYLE;
        if (bd.get_style?.() !== style)
            bd.set_style(style);
        this._setActorBlur(bd, blur, 42, 0.78, Shell.BlurMode.BACKGROUND, 0);

        // Lock panel transparent so overview/app-drawer exit never leaves it solid black.
        if (this._panelStyleSigs && !this._panelStyleSigs.has(panel)) {
            try {
                const sid = panel.connect('style-changed', () => {
                    this._keepPanelsTransparent();
                });
                this._panelStyleSigs.set(panel, sid);
            } catch (_e) {}
        }
        this._setActorStyle(panelBox, PANEL_BOX_TRANS_STYLE);
        this._setActorStyle(panel, PANEL_TRANSPARENT_STYLE);
    }

    _setActorBlur(actor, enabled, radius = 38, brightness = 0.76, mode = Shell.BlurMode.BACKGROUND, cornerRadius = 0) {
        if (!actor)
            return;
        try {
            const existing = actor.get_effect?.(BLUR_EFFECT_NAME);
            if (enabled) {
                if (!existing) {
                    let fx = null;
                    if (mode === Shell.BlurMode.BACKGROUND) {
                        try {
                            fx = new PurrallaxKawaseBlur({
                                brightness,
                                tintR: 0.075,
                                tintG: 0.075,
                                tintB: 0.11,
                                tintA: cornerRadius >= 18 ? 0.36 : 0.24,
                                cornerRadius,
                            });
                        } catch (ke) {
                            this._debug(`kawase fallback to Shell.BlurEffect: ${ke}`);
                        }
                    }
                    if (!fx) {
                        fx = new Shell.BlurEffect({
                            mode,
                            radius,
                            brightness,
                        });
                    }
                    actor.add_effect_with_name(BLUR_EFFECT_NAME, fx);
                    this._blurredActors?.add(actor);
                    if (this._blurredDestroyIds && !this._blurredDestroyIds.has(actor)) {
                        try {
                            const bdid = actor.connect('destroy', () => {
                                this._blurredActors?.delete(actor);
                                this._blurredDestroyIds?.delete(actor);
                            });
                            this._blurredDestroyIds.set(actor, bdid);
                        } catch (_e) {}
                    }
                } else if (typeof existing.setAppearance === 'function') {
                    existing.setAppearance({ brightness });
                    existing.setCornerRadius(cornerRadius);
                } else {
                    existing.mode = mode;
                    existing.radius = radius;
                    existing.brightness = brightness;
                }
            } else if (existing) {
                actor.remove_effect_by_name(BLUR_EFFECT_NAME);
                this._blurredActors?.delete(actor);
            }
        } catch (e) {
            this._debug(`blur effect error: ${e}`);
        }
    }

    _destroyOverviewBackdrop() {
        if (this._overviewChildAddedId) {
            try {
                Main.layoutManager.overviewGroup?.disconnect(this._overviewChildAddedId);
            } catch (_e) {}
            this._overviewChildAddedId = 0;
        }
        if (this._overviewChildSigs) {
            for (const [obj, id] of this._overviewChildSigs) {
                try {
                    obj.disconnect(id);
                } catch (_e) {}
            }
            this._overviewChildSigs = [];
        }
        if (this._overviewBgManagers) {
            for (const mgr of this._overviewBgManagers) {
                try {
                    mgr.destroy();
                } catch (_e) {}
            }
            this._overviewBgManagers = [];
        }
        if (this._overviewBackdrop) {
            try {
                const parent = this._overviewBackdrop.get_parent?.();
                if (parent)
                    parent.remove_child(this._overviewBackdrop);
                this._overviewBackdrop.destroy();
            } catch (_e) {}
            this._overviewBackdrop = null;
        }
    }

    _syncOverviewBackdrop(trans, blur) {
        const overviewGroup = Main.layoutManager?.overviewGroup;
        if (!overviewGroup)
            return;
        if (!trans && !blur) {
            this._destroyOverviewBackdrop();
            return;
        }
        // Rebuild cleanly if monitor count or blur mode changed.
        const monitors = Main.layoutManager.monitors || [];
        if (
            this._overviewBackdrop &&
            this._overviewBackdrop._purrBlur === blur &&
            this._overviewBackdrop._purrMonCount === monitors.length
        ) {
            try {
                overviewGroup.set_child_at_index(this._overviewBackdrop, 0);
            } catch (_e) {}
            return;
        }
        this._destroyOverviewBackdrop();
        try {
            this._overviewBackdrop = new Clutter.Actor({
                name: 'purrallax-overview-backdrop',
                layout_manager: new Clutter.FixedLayout(),
                reactive: false,
            });
            this._overviewBackdrop._purrBlur = blur;
            this._overviewBackdrop._purrMonCount = monitors.length;
            overviewGroup.insert_child_at_index(this._overviewBackdrop, 0);
            this._overviewChildAddedId = overviewGroup.connect('child-added', (_g, child) => {
                try {
                    if (this._overviewBackdrop && child !== this._overviewBackdrop)
                        overviewGroup.set_child_at_index(this._overviewBackdrop, 0);
                } catch (_e) {}
            });

            const veilStyle = blur ? OVERVIEW_VEIL_BLUR_STYLE : OVERVIEW_VEIL_TRANS_STYLE;
            for (let i = 0; i < monitors.length; i++) {
                const m = monitors[i];
                // Render the real desktop wallpaper directly inside overviewGroup so
                // Activities Overview and Show Apps blur the actual wallpaper instead
                // of GNOME's solid #222226 overview stage color (same approach as BMS).
                const bgGroup = new Meta.BackgroundGroup({
                    name: `purrallax-overview-bg-${i}`,
                    x: m.x,
                    y: m.y,
                    width: m.width,
                    height: m.height,
                    reactive: false,
                });
                const mgr = new Background.BackgroundManager({
                    container: bgGroup,
                    monitorIndex: i,
                    controlPosition: false,
                });
                const sid = bgGroup.connect('child-added', (container, child) => {
                    try {
                        if (child instanceof Meta.BackgroundActor)
                            container.set_child_below_sibling(child, null);
                    } catch (_e) {}
                });
                this._overviewChildSigs.push([bgGroup, sid]);
                this._overviewBgManagers.push(mgr);
                if (blur) {
                    try {
                        const fx = new Shell.BlurEffect({
                            mode: Shell.BlurMode.ACTOR,
                            radius: 42,
                            brightness: 0.68,
                        });
                        bgGroup.add_effect_with_name(BLUR_EFFECT_NAME, fx);
                        // Cache the static blurred overview wallpaper in VRAM so hovering
                        // apps, scrolling, and workspace switching cost ~0% GPU!
                        bgGroup.offscreen_redirect = Clutter.OffscreenRedirect.ALWAYS;
                    } catch (e) {
                        this._debug(`overview actor blur error: ${e}`);
                    }
                }
                const veil = new St.Widget({
                    name: `purrallax-overview-veil-${i}`,
                    x: m.x,
                    y: m.y,
                    width: m.width,
                    height: m.height,
                    style: veilStyle,
                    reactive: false,
                });
                this._overviewBackdrop.add_child(bgGroup);
                this._overviewBackdrop.add_child(veil);
            }
        } catch (e) {
            this._debug(`overview backdrop error: ${e}`);
        }
    }

    _findOverviewTargets() {
        const transparentTargets = [];
        const folderBoxes = [];
        try {
            const ov = Main.overview?._overview;
            if (ov)
                transparentTargets.push(ov);
            const controls = ov?.controls ?? Main.overview?._overview?.controls;
            if (controls?._appDisplay)
                transparentTargets.push(controls._appDisplay);
            if (controls?._workspacesDisplay)
                transparentTargets.push(controls._workspacesDisplay);
            const icons = controls?._appDisplay?._folderIcons || [];
            for (const icon of icons) {
                const vb = icon?._dialog?._viewBox;
                if (vb)
                    folderBoxes.push(vb);
            }
        } catch (_e) {}
        return { transparentTargets, folderBoxes };
    }

    _restoreAllBarChrome() {
        try {
            Main.uiGroup?.remove_style_class_name?.('purrallax-glass');
        } catch (_e) {}
        this._destroyOverviewBackdrop();
        this._destroyPanelBackdrops();
        this._destroyDockBackdrops();
        this._restorePopupActors();
        if (this._blurredActors) {
            for (const actor of Array.from(this._blurredActors)) {
                const bdid = this._blurredDestroyIds?.get(actor);
                if (bdid) {
                    try { actor.disconnect(bdid); } catch (_e) {}
                }
                try {
                    actor.remove_effect_by_name(BLUR_EFFECT_NAME);
                } catch (_e) {}
            }
            this._blurredActors.clear();
            this._blurredDestroyIds?.clear();
        }
        if (this._origStyles) {
            this._applyingBarStyles = true;
            try {
                for (const [actor, orig] of this._origStyles) {
                    const did = this._origStyleDestroyIds?.get(actor);
                    if (did) {
                        try { actor.disconnect(did); } catch (_e) {}
                    }
                    try {
                        actor.set_style(orig);
                    } catch (_e) {}
                }
            } finally {
                this._applyingBarStyles = false;
            }
            this._origStyles.clear();
            this._origStyleDestroyIds?.clear();
        }
    }

    _externalBlurActive() {
        try {
            for (const uuid of ['purrallax-shell-blur@purrallax.local', 'blur-my-shell@aunetx']) {
                const ext = Main.extensionManager?.lookup?.(uuid);
                if (ext && ext.state === 1)
                    return true;
            }
        } catch (_e) {}
        return false;
    }

    _applyBarAppearance() {
        if (this._applyingBarStyles)
            return;
        const trans = Boolean(this._translucentBars);
        const blur = Boolean(this._dynamicBlur);
        if ((!trans && !blur) || this._externalBlurActive()) {
            this._restoreAllBarChrome();
            return;
        }
        this._applyingBarStyles = true;
        try {
            Main.uiGroup?.add_style_class_name?.('purrallax-glass');

            this._syncOverviewBackdrop(trans, blur);

            const { panels, panelBoxes, dockTargets } = this._findBarTargets();
            const { transparentTargets, folderBoxes } = this._findOverviewTargets();
            const dockBgs = dockTargets.map(t => t.bg);
            const activeSet = new Set([...panels, ...panelBoxes, ...dockBgs, ...transparentTargets, ...folderBoxes]);

            // Restore any stale actors that disappeared or changed
            if (this._origStyles) {
                for (const [actor, orig] of Array.from(this._origStyles.entries())) {
                    if (!activeSet.has(actor)) {
                        try {
                            actor.remove_effect_by_name(BLUR_EFFECT_NAME);
                            actor.set_style(orig);
                        } catch (_e) {}
                        this._origStyles.delete(actor);
                        this._blurredActors?.delete(actor);
                    }
                }
            }

            // Pair each panelBox with its child panel for a dedicated backdrop blur widget.
            for (const box of panelBoxes) {
                const panel = (box === Main.layoutManager?.panelBox && Main.panel)
                    ? Main.panel
                    : (box.get_n_children?.() >= 1 ? box.get_child_at_index(box.get_n_children() - 1) : null);
                if (panel && panel.get_name?.() !== 'purrallax-panel-blur')
                    this._syncPanelBackdrop(box, panel, blur);
            }

            for (const dt of dockTargets)
                this._syncDockBackdrop(dt, blur);

            const fStyle = blur ? FOLDER_BLUR_STYLE : FOLDER_TRANS_STYLE;
            for (const tgt of transparentTargets)
                this._setActorStyle(tgt, PANEL_BOX_TRANS_STYLE);
            for (const vb of folderBoxes) {
                this._setActorStyle(vb, fStyle);
                this._setActorBlur(vb, blur, 32, 0.76);
            }

            // Refresh all open popups (calendar, quick settings, notifications, menus).
            if (this._popupContainers) {
                for (const container of this._popupContainers.keys()) {
                    for (const ch of container.get_children?.() || [])
                        this._scanPopupTree(ch, 0);
                }
            }
        } catch (e) {
            this._debug(`applyBarAppearance error: ${e}`);
        } finally {
            this._applyingBarStyles = false;
        }
    }

    _remove(win) {
        const entry = this._entries.get(win);
        if (!entry)
            return;
        this._entries.delete(win);
        for (const [obj, id] of entry.signals) {
            try {
                obj.disconnect(id);
            } catch (_e) {}
        }
        entry.signals = [];
        for (const id of entry.timers) {
            try {
                GLib.source_remove(id);
            } catch (_e) {}
        }
        entry.timers.clear();
    }

    disable() {
        if (this._origShouldShow) {
            WorkspaceAnimation.WorkspaceBackground.prototype._shouldShowWindow = this._origShouldShow;
            this._origShouldShow = null;
        }
        if (this._origShouldAnimate && Main.wm) {
            Main.wm._shouldAnimateActor = this._origShouldAnimate;
            this._origShouldAnimate = null;
        }
        if (this._orphanQuitTimers) {
            for (const tid of this._orphanQuitTimers.values()) {
                try { GLib.source_remove(tid); } catch (_e) {}
            }
            this._orphanQuitTimers.clear();
            this._orphanQuitTimers = null;
        }
        if (this._tickId) {
            GLib.source_remove(this._tickId);
            this._tickId = 0;
        }
        for (const [obj, id] of [
            [global.display, this._createdId],
            [global.window_manager, this._mapBeforeId],
            [global.window_manager, this._destroyBeforeId],
            [global.window_manager, this._mapId],
            [Main.layoutManager, this._monitorsId],
            [Main.overview, this._overviewShowingId],
            [Main.overview, this._overviewHiddenId],
            [Main.overview, this._overviewHidingId],
            [global.window_manager, this._switchId],
            [Main.screenShield, this._shieldId],
        ]) {
            if (id) {
                try {
                    obj.disconnect(id);
                } catch (_e) {}
            }
        }
        this._createdId = null;
        this._mapBeforeId = null;
        this._destroyBeforeId = null;
        this._mapId = null;
        this._monitorsId = null;
        this._overviewShowingId = null;
        this._overviewHiddenId = null;
        this._overviewHidingId = null;
        this._switchId = null;
        this._shieldId = null;

        if (this._stageUpdateId) {
            try {
                global.stage.disconnect(this._stageUpdateId);
            } catch (_e) {}
            this._stageUpdateId = 0;
        }
        if (this._extStateId) {
            try {
                Main.extensionManager?.disconnect(this._extStateId);
            } catch (_e) {}
            this._extStateId = 0;
        }
        if (this._uiChildAddedId) {
            try {
                Main.uiGroup.disconnect(this._uiChildAddedId);
            } catch (_e) {}
            this._uiChildAddedId = 0;
        }
        if (this._barsMonitor) {
            try {
                if (this._barsMonitorId)
                    this._barsMonitor.disconnect(this._barsMonitorId);
                this._barsMonitor.cancel();
            } catch (_e) {}
            this._barsMonitor = null;
            this._barsMonitorId = 0;
        }
        this._teardownPopupTracking();
        this._restoreAllBarChrome();
        this._dockBackdrops = null;
        this._popupContainers = null;
        this._popupActors = null;
        this._popupQueue = null;
        this._panelBackdrops = null;
        this._panelStyleSigs = null;
        this._overviewBgManagers = null;
        this._overviewChildSigs = null;
        this._origStyles = null;
        this._origStyleDestroyIds = null;
        this._blurredActors = null;

        for (const win of Array.from(this._entries.keys())) {
            this._remove(win);
            try {
                const actor = win.get_compositor_private();
                if (actor) {
                    actor.translation_x = 0;
                    actor.translation_y = 0;
                    actor.opacity = 255;
                    actor.show();
                }
            } catch (_e) {}
            try {
                win.show_in_window_list();
            } catch (_e) {}
            try {
                if (win.get_window_type() === Meta.WindowType.DESKTOP)
                    win.set_type(Meta.WindowType.NORMAL);
            } catch (_e) {}
            try {
                win.unstick();
            } catch (_e) {}
        }

        try {
            this._sendIpc('fullscreen off');
            this._sendIpc('occluded off');
        } catch (_e) {}
        this._entries = null;
    }
}
