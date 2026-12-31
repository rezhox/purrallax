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

const BLUR_EFFECT_NAME = 'purrallax-bar-blur';
const PANEL_TRANSPARENT_STYLE =
    'background-color: transparent; border-color: transparent; box-shadow: none; transition-duration: 0ms;';
const PANEL_BOX_TRANS_STYLE = 'background-color: transparent; transition-duration: 0ms;';
const PANEL_BACKDROP_TRANS_STYLE =
    'background-color: rgba(16, 16, 22, 0.30); border-bottom: 1px solid rgba(255, 255, 255, 0.06);';
const PANEL_BACKDROP_BLUR_STYLE =
    'background-color: rgba(18, 18, 26, 0.22); border-bottom: 1px solid rgba(255, 255, 255, 0.10);';
const DOCK_TRANS_STYLE =
    'background-color: rgba(16, 16, 22, 0.30); border: 1px solid rgba(255, 255, 255, 0.08); box-shadow: none; transition-duration: 0ms;';
const DOCK_BLUR_STYLE =
    'background-color: rgba(18, 18, 26, 0.22); border: 1px solid rgba(255, 255, 255, 0.14); box-shadow: none; transition-duration: 0ms;';
const OVERVIEW_VEIL_TRANS_STYLE = 'background-color: rgba(12, 12, 16, 0.34);';
const OVERVIEW_VEIL_BLUR_STYLE = 'background-color: rgba(12, 12, 18, 0.22);';
const FOLDER_TRANS_STYLE =
    'background-color: rgba(20, 20, 26, 0.44); border: 1px solid rgba(255, 255, 255, 0.10); box-shadow: none;';
const FOLDER_BLUR_STYLE =
    'background-color: rgba(22, 22, 30, 0.34); border: 1px solid rgba(255, 255, 255, 0.14); box-shadow: none;';

const WORKER_APP_IDS = new Set(['purrallax-render', 'purrallax-video']);
const WORKER_TITLES = new Set([
    'Purrallax Wallpaper Engine',
    'Purrallax Static',
    'Purrallax',
]);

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
        // Exclude wallpaper workers from desktop-window clones (cube/slide
        // workspace switcher), so the static wallpaper shows there instead.
        this._origShouldShow = WorkspaceAnimation.WorkspaceBackground?.prototype?._shouldShowWindow ?? null;
        if (this._origShouldShow) {
            const ext = this;
            WorkspaceAnimation.WorkspaceBackground.prototype._shouldShowWindow = function (win) {
                if (ext._isWorker(win))
                    return false;
                return ext._origShouldShow.call(this, win);
            };
        }
        this._lastFullscreen = null;
        this._lastLock = null;
        this._socketPresent = false;

        this._createdId = global.display.connect('window-created', (_d, win) => {
            this._maybeAnchor(win);
        });
        this._mapId = global.window_manager.connect_after('map', (_wm, actor) => {
            const win = actor?.get_meta_window?.() ?? actor?.meta_window;
            if (win)
                this._maybeAnchor(win);
        });
        this._monitorsId = Main.layoutManager.connect('monitors-changed', () => {
            for (const win of this._entries.keys())
                this._apply(win);
            this._applyBarAppearance();
            this._tick();
        });

        this._origStyles = new Map(); // Clutter.Actor -> string | null
        this._blurredActors = new Set();
        this._panelBackdrops = new Map(); // panelBox -> St.Widget
        this._panelStyleSigs = new Map(); // panel -> signal id
        this._applyingBarStyles = false;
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

    _isWorker(win) {
        if (!win)
            return false;
        const wmClass = (win.get_wm_class() || '').toLowerCase();
        if (wmClass.includes('studio'))
            return false;
        const title = win.get_title() || '';
        if (WORKER_APP_IDS.has(wmClass) || WORKER_TITLES.has(title))
            return true;
        return title.startsWith('Purrallax Wallpaper Engine') || title.startsWith('Purrallax Static');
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
            // [mon:N] pins the worker window to monitor index N.
            const match = title.match(/\[mon:(\d+)\]/);
            if (match) {
                const want = parseInt(match[1], 10);
                if (want >= 0 && want < monitors.length)
                    return monitors[want];
                return monitors[0];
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

        const actor = win.get_compositor_private();
        try {
            if (actor && actor.mapped)
                win.lower();
        } catch (_e) {}

        if (actor) {
            try {
                actor.set_reactive(false);
                const f = win.get_frame_rect();
                const tx = rect.x - f.x;
                const ty = rect.y - f.y;
                if (actor.translation_x !== tx)
                    actor.translation_x = tx;
                if (actor.translation_y !== ty)
                    actor.translation_y = ty;
                if (entry.hidden) {
                    actor.hide();
                    actor.opacity = 0;
                } else {
                    actor.opacity = 255;
                    actor.show();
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

    _maybeAnchor(win) {
        if (!this._isWorker(win))
            return;

        if (!this._entries.has(win)) {
            const entry = { signals: [], timers: new Set(), scheduled: false, hidden: false };
            this._entries.set(win, entry);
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
                        win.lower();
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

    _detectFullscreen() {
        try {
            const activeWs = global.workspace_manager.get_active_workspace();
            for (const actor of global.get_window_actors()) {
                const win = actor?.meta_window ?? actor?.get_meta_window?.();
                if (!win || this._isWorker(win))
                    continue;
                if (win.get_window_type() === Meta.WindowType.DESKTOP)
                    continue;
                if (win.minimized || !win.showing_on_its_workspace())
                    continue;
                if (activeWs && !win.is_on_all_workspaces?.() &&
                    !win.located_on_workspace?.(activeWs))
                    continue;
                if (win.is_fullscreen())
                    return true;
            }
        } catch (_e) {}
        return false;
    }

    _sendIpc(cmd) {
        const rt = GLib.getenv('XDG_RUNTIME_DIR');
        if (!rt)
            return false;
        const path = GLib.build_filenamev([rt, 'purrallax.sock']);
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

    _syncDaemonState() {
        const fs = this._detectFullscreen();
        const locked = Boolean(Main.screenShield?.locked);

        const rt = GLib.getenv('XDG_RUNTIME_DIR');
        const sock = rt ? GLib.build_filenamev([rt, 'purrallax.sock']) : '';
        const present = !!sock && GLib.file_test(sock, GLib.FileTest.EXISTS);
        if (!present) {
            this._socketPresent = false;
            this._lastFullscreen = null;
            this._lastLock = null;
            return;
        }
        const reconnect = !this._socketPresent;
        this._socketPresent = true;

        if (reconnect || this._lastFullscreen !== fs) {
            if (this._sendIpc(`fullscreen ${fs ? 'on' : 'off'}`)) {
                this._lastFullscreen = fs;
                this._debug(`fullscreen=${fs}`);
            } else {
                this._lastFullscreen = null;
                this._debug('ipc fullscreen failed');
            }
        }
        if (reconnect || this._lastLock !== locked) {
            if (this._sendIpc(`lock ${locked ? 'on' : 'off'}`)) {
                this._lastLock = locked;
                this._debug(`lock=${locked}`);
            } else {
                this._lastLock = null;
                this._debug('ipc lock failed');
            }
        }
    }

    _tick() {
        if (!this._entries)
            return;

        this._syncDaemonState();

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
        for (const [win, entry] of this._entries) {
            const actor = win.get_compositor_private();
            if (!actor)
                continue;
            if (hide) {
                if (!entry.hidden || actor.visible) {
                    entry.hidden = true;
                    try {
                        actor.hide();
                        actor.opacity = 0;
                    } catch (_e) {}
                    this._debug('hide actor');
                }
            } else if (entry.hidden || !actor.visible || actor.opacity !== 255) {
                entry.hidden = false;
                try {
                    actor.opacity = 255;
                    actor.show();
                } catch (_e) {}
                this._apply(win);
                this._debug('show actor');
            } else {
                // Keep covering the top bar if Mutter/animations reset translation.
                try {
                    const rect = this._rectFor(win);
                    const f = win.get_frame_rect();
                    const tx = rect.x - f.x;
                    const ty = rect.y - f.y;
                    if (actor.translation_x !== tx)
                        actor.translation_x = tx;
                    if (actor.translation_y !== ty)
                        actor.translation_y = ty;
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
        const dockBgs = [];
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

        const walkDock = (actor, depth) => {
            if (!actor || depth > 6)
                return;
            try {
                const cls = actor.get_style_class_name?.() || '';
                if (cls.includes('dash-background')) {
                    pushUnique(dockBgs, actor);
                    return;
                }
                const children = actor.get_children?.() || [];
                for (const ch of children)
                    walkDock(ch, depth + 1);
            } catch (_e) {}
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
                    if (dash?._background)
                        pushUnique(dockBgs, dash._background);
                    else
                        walkDock(child, 0);
                }
            }
        } catch (_e) {}

        try {
            if (Main.overview?.dash?._background)
                pushUnique(dockBgs, Main.overview.dash._background);
        } catch (_e) {}

        return { panels, panelBoxes, dockBgs };
    }

    _setActorStyle(actor, style) {
        if (!actor || !this._origStyles)
            return;
        try {
            if (!this._origStyles.has(actor))
                this._origStyles.set(actor, actor.get_style?.() ?? null);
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
        const style = blur ? PANEL_BACKDROP_BLUR_STYLE : PANEL_BACKDROP_TRANS_STYLE;
        if (bd.get_style?.() !== style)
            bd.set_style(style);
        this._setActorBlur(bd, blur, 42, 0.78);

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

    _setActorBlur(actor, enabled, radius = 38, brightness = 0.76, mode = Shell.BlurMode.BACKGROUND) {
        if (!actor)
            return;
        try {
            const existing = actor.get_effect?.(BLUR_EFFECT_NAME);
            if (enabled) {
                if (!existing) {
                    const fx = new Shell.BlurEffect({
                        mode,
                        radius,
                        brightness,
                    });
                    actor.add_effect_with_name(BLUR_EFFECT_NAME, fx);
                    this._blurredActors?.add(actor);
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
        this._destroyOverviewBackdrop();
        this._destroyPanelBackdrops();
        if (this._blurredActors) {
            for (const actor of Array.from(this._blurredActors)) {
                try {
                    actor.remove_effect_by_name(BLUR_EFFECT_NAME);
                } catch (_e) {}
            }
            this._blurredActors.clear();
        }
        if (this._origStyles) {
            this._applyingBarStyles = true;
            try {
                for (const [actor, orig] of this._origStyles) {
                    try {
                        actor.set_style(orig);
                    } catch (_e) {}
                }
            } finally {
                this._applyingBarStyles = false;
            }
            this._origStyles.clear();
        }
    }

    _applyBarAppearance() {
        if (this._applyingBarStyles)
            return;
        const trans = Boolean(this._translucentBars);
        const blur = Boolean(this._dynamicBlur);
        if (!trans && !blur) {
            this._restoreAllBarChrome();
            return;
        }
        this._applyingBarStyles = true;
        try {
            const bms = Main.extensionManager?.lookup?.('blur-my-shell@aunetx');
            if (bms && bms.state === 1)
                this._debug('note: blur-my-shell is active; disable its panel/dash/overview blur to avoid double blur');

            this._syncOverviewBackdrop(trans, blur);

            const { panels, panelBoxes, dockBgs } = this._findBarTargets();
            const { transparentTargets, folderBoxes } = this._findOverviewTargets();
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

            const dStyle = blur ? DOCK_BLUR_STYLE : DOCK_TRANS_STYLE;
            const fStyle = blur ? FOLDER_BLUR_STYLE : FOLDER_TRANS_STYLE;

            for (const bg of dockBgs) {
                this._setActorStyle(bg, dStyle);
                this._setActorBlur(bg, blur, 36, 0.78);
            }
            for (const tgt of transparentTargets)
                this._setActorStyle(tgt, PANEL_BOX_TRANS_STYLE);
            for (const vb of folderBoxes) {
                this._setActorStyle(vb, fStyle);
                this._setActorBlur(vb, blur, 32, 0.76);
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
        if (this._tickId) {
            GLib.source_remove(this._tickId);
            this._tickId = 0;
        }
        for (const [obj, id] of [
            [global.display, this._createdId],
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
        this._mapId = null;
        this._monitorsId = null;
        this._overviewShowingId = null;
        this._overviewHiddenId = null;
        this._overviewHidingId = null;
        this._switchId = null;
        this._shieldId = null;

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
        this._restoreAllBarChrome();
        this._panelBackdrops = null;
        this._panelStyleSigs = null;
        this._overviewBgManagers = null;
        this._overviewChildSigs = null;
        this._origStyles = null;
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
        } catch (_e) {}
        this._entries = null;
    }
}
