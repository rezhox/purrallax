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

import Meta from 'gi://Meta';
import GLib from 'gi://GLib';
import Gio from 'gi://Gio';
import { Extension } from 'resource:///org/gnome/shell/extensions/extension.js';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import * as WorkspaceAnimation from 'resource:///org/gnome/shell/ui/workspaceAnimation.js';

const WORKER_APP_IDS = new Set(['purrallax-render', 'purrallax-video']);
const WORKER_TITLES = new Set([
    'Purrallax Wallpaper Engine',
    'Purrallax Static',
    'Purrallax',
]);

export default class PurrallaxAnchorExtension extends Extension {
    enable() {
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
            this._tick();
        });

        const safeShellConnect = (obj, sig, cb) => {
            try {
                return obj.connect(sig, cb);
            } catch (_e) {
                return 0;
            }
        };
        this._overviewShowingId = safeShellConnect(Main.overview, 'showing', () => this._tick());
        this._overviewHiddenId = safeShellConnect(Main.overview, 'hidden', () => this._tick());
        this._overviewHidingId = safeShellConnect(Main.overview, 'hiding', () => this._tick());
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
