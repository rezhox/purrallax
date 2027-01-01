/* SPDX-License-Identifier: MIT */
#define _GNU_SOURCE
#include "purr_config.h"

#include <ctype.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <gdk/gdk.h>
#include <gio/gio.h>
#include <json-glib/json-glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define DEFAULT_COMMUNITY_URL "https://raw.githubusercontent.com/rezhox/purrallax-wallpapers/main/index.json"

static void str_copy(char *dst, size_t sz, const char *src) {
    if (!dst || sz == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    g_strlcpy(dst, src, sz);
}

void purr_cfg_get_paths(char *config_dir, size_t csz, char *daemon_cwd, size_t dsz, char *bin_dir, size_t bsz) {
    const char *home = g_get_home_dir();
    const char *xdg_cfg = g_getenv("XDG_CONFIG_HOME");
    if (config_dir && csz > 0) {
        if (xdg_cfg && xdg_cfg[0])
            snprintf(config_dir, csz, "%s/purrallax", xdg_cfg);
        else
            snprintf(config_dir, csz, "%s/.config/purrallax", home);
    }

    char self_dir[512] = "";
    char exe[512];
    ssize_t rl = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (rl > 0) {
        exe[rl] = '\0';
        char *slash = strrchr(exe, '/');
        if (slash) {
            *slash = '\0';
            str_copy(self_dir, sizeof(self_dir), exe);
        }
    }

    /* Installed system mode vs repo dev mode */
    char probe[640];
    snprintf(probe, sizeof(probe), "/usr/lib/purrallax/purrallaxd");
    char local_probe[640];
    snprintf(local_probe, sizeof(local_probe), "%s/purrallaxd", self_dir);
    bool use_sys = (access(probe, X_OK) == 0) && !(self_dir[0] && access(local_probe, X_OK) == 0 && strstr(self_dir, "/bin") != NULL);

    if (use_sys) {
        if (bin_dir && bsz > 0) str_copy(bin_dir, bsz, "/usr/lib/purrallax");
        if (daemon_cwd && dsz > 0) {
            const char *xdg_data = g_getenv("XDG_DATA_HOME");
            if (xdg_data && xdg_data[0])
                snprintf(daemon_cwd, dsz, "%s/purrallax", xdg_data);
            else
                snprintf(daemon_cwd, dsz, "%s/.local/share/purrallax", home);
        }
    } else {
        char repo[512] = ".";
        if (self_dir[0]) {
            str_copy(repo, sizeof(repo), self_dir);
            char *p = strrchr(repo, '/');
            if (p && strcmp(p + 1, "bin") == 0) *p = '\0';
        }
        if (bin_dir && bsz > 0) snprintf(bin_dir, bsz, "%s/bin", repo);
        if (daemon_cwd && dsz > 0) str_copy(daemon_cwd, dsz, repo);
    }
}

static void cfg_json_path(char *out, size_t sz) {
    char cdir[512];
    purr_cfg_get_paths(cdir, sizeof(cdir), NULL, 0, NULL, 0);
    snprintf(out, sz, "%s/config.json", cdir);
}

void purr_cfg_init_defaults(PurrConfig *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    snprintf(cfg->wallpaper_dir, sizeof(cfg->wallpaper_dir), "%s/Pictures/Purrallax", g_get_home_dir());
    const char *user = g_get_user_name();
    str_copy(cfg->author, sizeof(cfg->author), (user && user[0]) ? user : "local");
    str_copy(cfg->fit, sizeof(cfg->fit), "Fill");
    str_copy(cfg->arrangement, sizeof(cfg->arrangement), "Per display");
    cfg->display_idx = -1;
    str_copy(cfg->fps_cap, sizeof(cfg->fps_cap), "Auto");
    cfg->pause_fullscreen = true;
    cfg->pause_covered = true;
    cfg->pause_battery = true;
    cfg->pause_locked = true;
    cfg->static_fallback = true;
    cfg->downscale_1080p = false;
    cfg->translucent_bars = false;
    cfg->dynamic_blur = false;
    cfg->autostart = false;
    cfg->depth = 45;
    cfg->speed = 30;
    str_copy(cfg->community_url, sizeof(cfg->community_url), DEFAULT_COMMUNITY_URL);
    cfg->display_assignments = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    cfg->orig_background = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    cfg->upvoted_ids = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
}

void purr_cfg_free(PurrConfig *cfg) {
    if (cfg->display_assignments) {
        g_hash_table_destroy(cfg->display_assignments);
        cfg->display_assignments = NULL;
    }
    if (cfg->orig_background) {
        g_hash_table_destroy(cfg->orig_background);
        cfg->orig_background = NULL;
    }
    if (cfg->upvoted_ids) {
        g_hash_table_destroy(cfg->upvoted_ids);
        cfg->upvoted_ids = NULL;
    }
}

static const char *jstr(JsonObject *o, const char *k) {
    if (!json_object_has_member(o, k)) return NULL;
    JsonNode *n = json_object_get_member(o, k);
    return (n && JSON_NODE_HOLDS_VALUE(n) && json_node_get_value_type(n) == G_TYPE_STRING)
        ? json_node_get_string(n) : NULL;
}

static bool jbool(JsonObject *o, const char *k, bool fb) {
    if (!json_object_has_member(o, k)) return fb;
    JsonNode *n = json_object_get_member(o, k);
    return (n && JSON_NODE_HOLDS_VALUE(n) && json_node_get_value_type(n) == G_TYPE_BOOLEAN)
        ? json_node_get_boolean(n) : fb;
}

static gint64 jint(JsonObject *o, const char *k, gint64 fb) {
    if (!json_object_has_member(o, k)) return fb;
    JsonNode *n = json_object_get_member(o, k);
    if (!n || !JSON_NODE_HOLDS_VALUE(n)) return fb;
    GType t = json_node_get_value_type(n);
    if (t == G_TYPE_INT64) return json_node_get_int(n);
    if (t == G_TYPE_DOUBLE) return (gint64)json_node_get_double(n);
    return fb;
}

void purr_cfg_load(PurrConfig *cfg) {
    char path[640];
    cfg_json_path(path, sizeof(path));
    if (!g_file_test(path, G_FILE_TEST_IS_REGULAR)) return;

    JsonParser *parser = json_parser_new();
    if (!json_parser_load_from_file(parser, path, NULL)) {
        g_object_unref(parser);
        return;
    }
    JsonNode *root = json_parser_get_root(parser);
    if (!root || !JSON_NODE_HOLDS_OBJECT(root)) {
        g_object_unref(parser);
        return;
    }
    JsonObject *o = json_node_get_object(root);
    const char *s;
    if ((s = jstr(o, "wallpaper_dir"))) str_copy(cfg->wallpaper_dir, sizeof(cfg->wallpaper_dir), s);
    if ((s = jstr(o, "author"))) str_copy(cfg->author, sizeof(cfg->author), s);
    if ((s = jstr(o, "fit"))) str_copy(cfg->fit, sizeof(cfg->fit), s);
    if ((s = jstr(o, "arrangement"))) str_copy(cfg->arrangement, sizeof(cfg->arrangement), s);
    cfg->display_idx = (int)jint(o, "display_idx", cfg->display_idx);
    if ((s = jstr(o, "display_connector"))) str_copy(cfg->display_connector, sizeof(cfg->display_connector), s);
    if ((s = jstr(o, "fps_cap"))) str_copy(cfg->fps_cap, sizeof(cfg->fps_cap), s);
    cfg->pause_fullscreen = jbool(o, "pause_fullscreen", cfg->pause_fullscreen);
    cfg->pause_covered = jbool(o, "pause_covered", cfg->pause_covered);
    cfg->pause_battery = jbool(o, "pause_battery", cfg->pause_battery);
    cfg->pause_locked = jbool(o, "pause_locked", cfg->pause_locked);
    cfg->static_fallback = jbool(o, "static_fallback", cfg->static_fallback);
    cfg->downscale_1080p = jbool(o, "downscale_1080p", cfg->downscale_1080p);
    cfg->translucent_bars = jbool(o, "translucent_bars", cfg->translucent_bars);
    cfg->dynamic_blur = jbool(o, "dynamic_blur", cfg->dynamic_blur);
    cfg->autostart = jbool(o, "autostart", cfg->autostart);
    if ((s = jstr(o, "last_media"))) str_copy(cfg->last_media, sizeof(cfg->last_media), s);
    if ((s = jstr(o, "last_depth"))) str_copy(cfg->last_depth, sizeof(cfg->last_depth), s);
    if ((s = jstr(o, "last_kind"))) str_copy(cfg->last_kind, sizeof(cfg->last_kind), s);
    cfg->depth = (int)jint(o, "depth", cfg->depth);
    cfg->speed = (int)jint(o, "speed", cfg->speed);
    if ((s = jstr(o, "community_url"))) str_copy(cfg->community_url, sizeof(cfg->community_url), s);
    if ((s = jstr(o, "orig_kde_theme"))) str_copy(cfg->orig_kde_theme, sizeof(cfg->orig_kde_theme), s);
    cfg->kde_user_paused = jbool(o, "kde_user_paused", cfg->kde_user_paused);

    g_hash_table_remove_all(cfg->display_assignments);
    if (json_object_has_member(o, "display_assignments")) {
        JsonObject *da = json_object_get_object_member(o, "display_assignments");
        if (da) {
            GList *keys = json_object_get_members(da);
            for (GList *l = keys; l; l = l->next) {
                const char *k = (const char *)l->data;
                JsonNode *en = json_object_get_member(da, k);
                if (!en || !JSON_NODE_HOLDS_OBJECT(en)) continue;
                JsonObject *eo = json_node_get_object(en);
                PurrDisplayAssign *a = g_new0(PurrDisplayAssign, 1);
                if ((s = jstr(eo, "media"))) str_copy(a->media, sizeof(a->media), s);
                if ((s = jstr(eo, "depth"))) str_copy(a->depth, sizeof(a->depth), s);
                if ((s = jstr(eo, "kind"))) str_copy(a->kind, sizeof(a->kind), s);
                if ((s = jstr(eo, "bg"))) str_copy(a->bg, sizeof(a->bg), s);
                g_hash_table_insert(cfg->display_assignments, g_strdup(k), a);
            }
            g_list_free(keys);
        }
    }

    g_hash_table_remove_all(cfg->orig_background);
    if (json_object_has_member(o, "orig_background")) {
        JsonObject *ob = json_object_get_object_member(o, "orig_background");
        if (ob) {
            GList *keys = json_object_get_members(ob);
            for (GList *l = keys; l; l = l->next) {
                const char *k = (const char *)l->data;
                const char *v = jstr(ob, k);
                if (v) g_hash_table_insert(cfg->orig_background, g_strdup(k), g_strdup(v));
            }
            g_list_free(keys);
        }
    }

    g_hash_table_remove_all(cfg->upvoted_ids);
    if (json_object_has_member(o, "upvoted_ids")) {
        JsonArray *arr = json_object_get_array_member(o, "upvoted_ids");
        if (arr) {
            guint n = json_array_get_length(arr);
            for (guint i = 0; i < n; i++) {
                const char *id = json_array_get_string_element(arr, i);
                if (id && id[0]) g_hash_table_insert(cfg->upvoted_ids, g_strdup(id), GINT_TO_POINTER(1));
            }
        }
    }
    g_object_unref(parser);
}

bool purr_cfg_save(const PurrConfig *cfg) {
    char cdir[512], path[640], tmp[680];
    purr_cfg_get_paths(cdir, sizeof(cdir), NULL, 0, NULL, 0);
    g_mkdir_with_parents(cdir, 0755);
    snprintf(path, sizeof(path), "%s/config.json", cdir);
    snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long)getpid());

    JsonBuilder *b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "wallpaper_dir"); json_builder_add_string_value(b, cfg->wallpaper_dir);
    json_builder_set_member_name(b, "author"); json_builder_add_string_value(b, cfg->author);
    json_builder_set_member_name(b, "fit"); json_builder_add_string_value(b, cfg->fit);
    json_builder_set_member_name(b, "arrangement"); json_builder_add_string_value(b, cfg->arrangement);
    json_builder_set_member_name(b, "display_idx"); json_builder_add_int_value(b, cfg->display_idx);
    json_builder_set_member_name(b, "display_connector"); json_builder_add_string_value(b, cfg->display_connector);
    json_builder_set_member_name(b, "fps_cap"); json_builder_add_string_value(b, cfg->fps_cap);
    json_builder_set_member_name(b, "pause_fullscreen"); json_builder_add_boolean_value(b, cfg->pause_fullscreen);
    json_builder_set_member_name(b, "pause_covered"); json_builder_add_boolean_value(b, cfg->pause_covered);
    json_builder_set_member_name(b, "pause_battery"); json_builder_add_boolean_value(b, cfg->pause_battery);
    json_builder_set_member_name(b, "pause_locked"); json_builder_add_boolean_value(b, cfg->pause_locked);
    json_builder_set_member_name(b, "static_fallback"); json_builder_add_boolean_value(b, cfg->static_fallback);
    json_builder_set_member_name(b, "downscale_1080p"); json_builder_add_boolean_value(b, cfg->downscale_1080p);
    json_builder_set_member_name(b, "translucent_bars"); json_builder_add_boolean_value(b, cfg->translucent_bars);
    json_builder_set_member_name(b, "dynamic_blur"); json_builder_add_boolean_value(b, cfg->dynamic_blur);
    json_builder_set_member_name(b, "autostart"); json_builder_add_boolean_value(b, cfg->autostart);

    json_builder_set_member_name(b, "display_assignments");
    json_builder_begin_object(b);
    GHashTableIter it;
    gpointer k, v;
    g_hash_table_iter_init(&it, cfg->display_assignments);
    while (g_hash_table_iter_next(&it, &k, &v)) {
        const PurrDisplayAssign *a = (const PurrDisplayAssign *)v;
        json_builder_set_member_name(b, (const char *)k);
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "media"); json_builder_add_string_value(b, a->media);
        json_builder_set_member_name(b, "depth"); json_builder_add_string_value(b, a->depth);
        json_builder_set_member_name(b, "kind"); json_builder_add_string_value(b, a->kind);
        json_builder_set_member_name(b, "bg"); json_builder_add_string_value(b, a->bg);
        json_builder_end_object(b);
    }
    json_builder_end_object(b);

    json_builder_set_member_name(b, "last_media"); json_builder_add_string_value(b, cfg->last_media);
    json_builder_set_member_name(b, "last_depth"); json_builder_add_string_value(b, cfg->last_depth);
    json_builder_set_member_name(b, "last_kind"); json_builder_add_string_value(b, cfg->last_kind);
    json_builder_set_member_name(b, "depth"); json_builder_add_int_value(b, cfg->depth);
    json_builder_set_member_name(b, "speed"); json_builder_add_int_value(b, cfg->speed);

    json_builder_set_member_name(b, "upvoted_ids");
    json_builder_begin_array(b);
    g_hash_table_iter_init(&it, cfg->upvoted_ids);
    while (g_hash_table_iter_next(&it, &k, &v)) {
        json_builder_add_string_value(b, (const char *)k);
    }
    json_builder_end_array(b);

    json_builder_set_member_name(b, "community_url"); json_builder_add_string_value(b, cfg->community_url);
    if (g_hash_table_size(cfg->orig_background) > 0) {
        json_builder_set_member_name(b, "orig_background");
        json_builder_begin_object(b);
        g_hash_table_iter_init(&it, cfg->orig_background);
        while (g_hash_table_iter_next(&it, &k, &v)) {
            json_builder_set_member_name(b, (const char *)k);
            json_builder_add_string_value(b, (const char *)v);
        }
        json_builder_end_object(b);
    }
    if (cfg->orig_kde_theme[0]) {
        json_builder_set_member_name(b, "orig_kde_theme");
        json_builder_add_string_value(b, cfg->orig_kde_theme);
    }
    json_builder_set_member_name(b, "kde_user_paused"); json_builder_add_boolean_value(b, cfg->kde_user_paused);
    json_builder_end_object(b);

    JsonGenerator *gen = json_generator_new();
    json_generator_set_pretty(gen, TRUE);
    json_generator_set_indent(gen, 2);
    JsonNode *root = json_builder_get_root(b);
    json_generator_set_root(gen, root);
    bool ok = json_generator_to_file(gen, tmp, NULL) && (rename(tmp, path) == 0);
    if (!ok) unlink(tmp);
    json_node_unref(root);
    g_object_unref(gen);
    g_object_unref(b);
    return ok;
}

void purr_cfg_write_display_conf(const PurrConfig *cfg) {
    char cdir[512], path[640], tmp[680];
    purr_cfg_get_paths(cdir, sizeof(cdir), NULL, 0, NULL, 0);
    g_mkdir_with_parents(cdir, 0755);
    snprintf(path, sizeof(path), "%s/display.conf", cdir);
    snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long)getpid());
    const char *arr = "per";
    if (g_ascii_strcasecmp(cfg->arrangement, "span") == 0) arr = "span";
    else if (g_ascii_strcasecmp(cfg->arrangement, "duplicate") == 0) arr = "duplicate";
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "arrange=%s\nmonitor=%d\n", arr, cfg->display_idx);
    fclose(f);
    rename(tmp, path);
}

void purr_cfg_write_bars_conf(const PurrConfig *cfg) {
    char cdir[512], path[640], tmp[680];
    purr_cfg_get_paths(cdir, sizeof(cdir), NULL, 0, NULL, 0);
    g_mkdir_with_parents(cdir, 0755);
    snprintf(path, sizeof(path), "%s/bars.conf", cdir);
    snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long)getpid());
    int trans = cfg->translucent_bars ? 1 : 0;
    int blur = (trans && cfg->dynamic_blur) ? 1 : 0;
    const char *mode = blur ? "blur" : (trans ? "translucent" : "disabled");
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "translucent_bars=%d\ndynamic_blur=%d\nmode=%s\n", trans, blur, mode);
    fclose(f);
    rename(tmp, path);
}

void purr_cfg_sync_autostart(bool enabled) {
    char path[512];
    const char *xdg_cfg = g_getenv("XDG_CONFIG_HOME");
    if (xdg_cfg && xdg_cfg[0])
        snprintf(path, sizeof(path), "%s/autostart/purrallax.desktop", xdg_cfg);
    else
        snprintf(path, sizeof(path), "%s/.config/autostart/purrallax.desktop", g_get_home_dir());
    if (!enabled) {
        unlink(path);
        return;
    }
    char *dir = g_path_get_dirname(path);
    g_mkdir_with_parents(dir, 0755);
    g_free(dir);
    char bdir[512];
    purr_cfg_get_paths(NULL, 0, NULL, 0, bdir, sizeof(bdir));
    char exec_cmd[640];
    if (access("/usr/bin/purrallax", X_OK) == 0 && strcmp(bdir, "/usr/lib/purrallax") == 0)
        str_copy(exec_cmd, sizeof(exec_cmd), "/usr/bin/purrallax --restore");
    else
        snprintf(exec_cmd, sizeof(exec_cmd), "%s/purrallax-ui --restore", bdir);
    FILE *f = fopen(path, "w");
    if (!f) return;
    fprintf(f,
            "[Desktop Entry]\n"
            "Type=Application\n"
            "Name=Purrallax Wallpaper\n"
            "Exec=%s\n"
            "X-GNOME-Autostart-enabled=true\n"
            "NoDisplay=true\n",
            exec_cmd);
    fclose(f);
}

static int cmp_display(const void *a, const void *b) {
    const PurrDisplay *da = (const PurrDisplay *)a;
    const PurrDisplay *db = (const PurrDisplay *)b;
    if (da->primary != db->primary) return da->primary ? -1 : 1;
    if (da->x != db->x) return da->x - db->x;
    if (da->y != db->y) return da->y - db->y;
    return strcmp(da->connector, db->connector);
}

int purr_displays_list(PurrDisplay *out, int max_out) {
    int count = 0;
    GError *err = NULL;
    GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &err);
    if (bus) {
        GVariant *res = g_dbus_connection_call_sync(
            bus, "org.gnome.Mutter.DisplayConfig", "/org/gnome/Mutter/DisplayConfig",
            "org.gnome.Mutter.DisplayConfig", "GetCurrentState",
            NULL, NULL, G_DBUS_CALL_FLAGS_NONE, 1500, NULL, NULL);
        if (res) {
            guint32 serial = 0;
            GVariantIter *mons = NULL, *logical = NULL;
            GVariant *props = NULL;
            g_variant_get(res, "(ua((ssss)a(siiddada{sv})a{sv})a(iiduba(ssss)a{sv})@a{sv})",
                          &serial, &mons, &logical, &props);

            GHashTable *sizes = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
            if (mons) {
                char *conn = NULL, *vendor = NULL, *prod = NULL, *ser = NULL;
                GVariantIter *modes = NULL, *mprops = NULL;
                while (g_variant_iter_loop(mons, "((ssss)a(siiddada{sv})a{sv})",
                                           &conn, &vendor, &prod, &ser, &modes, &mprops)) {
                    char *mid = NULL;
                    gint32 w = 0, h = 0;
                    gdouble refresh = 0, pref_sc = 1.0;
                    GVariant *scales = NULL, *md_props = NULL;
                    while (g_variant_iter_loop(modes, "(siiddad@a{sv})",
                                               &mid, &w, &h, &refresh, &pref_sc, &scales, &md_props)) {
                        gboolean is_cur = FALSE;
                        if (md_props && g_variant_lookup(md_props, "is-current", "b", &is_cur) && is_cur) {
                            int *sz = g_new(int, 2);
                            sz[0] = (int)w;
                            sz[1] = (int)h;
                            g_hash_table_insert(sizes, g_strdup(conn), sz);
                        }
                    }
                }
                g_variant_iter_free(mons);
            }
            if (logical) {
                gint32 x = 0, y = 0;
                gdouble scale = 1.0;
                guint32 transform = 0;
                gboolean primary = FALSE;
                GVariantIter *mlist = NULL, *lprops = NULL;
                while (g_variant_iter_loop(logical, "(iiduba(ssss)a{sv})",
                                           &x, &y, &scale, &transform, &primary, &mlist, &lprops)) {
                    if (count >= max_out) continue;
                    char *conn = NULL, *vendor = NULL, *prod = NULL, *ser = NULL;
                    if (mlist && g_variant_iter_next(mlist, "(ssss)", &conn, &vendor, &prod, &ser)) {
                        PurrDisplay *d = &out[count++];
                        memset(d, 0, sizeof(*d));
                        str_copy(d->connector, sizeof(d->connector), conn);
                        d->primary = primary ? true : false;
                        d->x = (int)x;
                        d->y = (int)y;
                        int *sz = (int *)g_hash_table_lookup(sizes, conn);
                        int pw = sz ? sz[0] : 1920;
                        int ph = sz ? sz[1] : 1080;
                        d->w = (scale > 0.1) ? (int)(pw / scale + 0.5) : pw;
                        d->h = (scale > 0.1) ? (int)(ph / scale + 0.5) : ph;
                        g_free(conn); g_free(vendor); g_free(prod); g_free(ser);
                    }
                }
                g_variant_iter_free(logical);
            }
            g_hash_table_destroy(sizes);
            if (props) g_variant_unref(props);
            g_variant_unref(res);
        }
        g_object_unref(bus);
    }
    if (err) g_error_free(err);

    if (count == 0) {
        GdkDisplay *dpy = gdk_display_get_default();
        if (dpy) {
            GListModel *ms = gdk_display_get_monitors(dpy);
            guint n = g_list_model_get_n_items(ms);
            for (guint i = 0; i < n && count < max_out; i++) {
                GdkMonitor *m = (GdkMonitor *)g_list_model_get_item(ms, i);
                GdkRectangle g;
                gdk_monitor_get_geometry(m, &g);
                const char *conn = gdk_monitor_get_connector(m);
                PurrDisplay *d = &out[count++];
                memset(d, 0, sizeof(*d));
                if (conn && conn[0]) str_copy(d->connector, sizeof(d->connector), conn);
                else snprintf(d->connector, sizeof(d->connector), "Display-%u", i + 1);
                d->primary = (g.x == 0 && g.y == 0);
                d->x = g.x; d->y = g.y; d->w = g.width; d->h = g.height;
                g_object_unref(m);
            }
        }
    }
    if (count > 1) qsort(out, (size_t)count, sizeof(PurrDisplay), cmp_display);
    return count;
}

int purr_max_monitor_height(void) {
    PurrDisplay ds[PURR_MAX_DISPLAYS];
    int n = purr_displays_list(ds, PURR_MAX_DISPLAYS);
    int best = 0;
    for (int i = 0; i < n; i++) {
        if (ds[i].h > best) best = ds[i].h;
    }
    return best;
}

bool purr_is_kde_session(void) {
    const char *d = g_getenv("XDG_CURRENT_DESKTOP");
    return d && strcasestr(d, "kde") != NULL;
}

bool purr_is_x11_session(void) {
    const char *t = g_getenv("XDG_SESSION_TYPE");
    return t && g_ascii_strcasecmp(t, "x11") == 0;
}

static char *gsettings_get_str(const char *schema, const char *key) {
    char *argv[] = { "gsettings", "get", (char *)schema, (char *)key, NULL };
    char *out = NULL;
    gint rc = 0;
    if (!g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL,
                      NULL, NULL, &out, NULL, &rc, NULL) || rc != 0) {
        g_free(out);
        return NULL;
    }
    if (out) g_strstrip(out);
    return out;
}

void purr_gsettings_set(const char *schema, const char *key, const char *val) {
    char *argv[] = { "gsettings", "set", (char *)schema, (char *)key, (char *)val, NULL };
    g_spawn_sync(NULL, argv, NULL,
                 G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                 NULL, NULL, NULL, NULL, NULL, NULL);
}

void purr_save_orig_gnome_bg(PurrConfig *cfg) {
    if (g_hash_table_size(cfg->orig_background) > 0) return;
    const char *pairs[3][2] = {
        { "org.gnome.desktop.background", "picture-uri" },
        { "org.gnome.desktop.background", "picture-uri-dark" },
        { "org.gnome.desktop.screensaver", "picture-uri" },
    };
    for (int i = 0; i < 3; i++) {
        char *val = gsettings_get_str(pairs[i][0], pairs[i][1]);
        if (val && val[0]) {
            char key[160];
            snprintf(key, sizeof(key), "%s|%s", pairs[i][0], pairs[i][1]);
            g_hash_table_insert(cfg->orig_background, g_strdup(key), val);
        } else {
            g_free(val);
        }
    }
    purr_cfg_save(cfg);
}

void purr_restore_orig_gnome_bg(const PurrConfig *cfg) {
    GHashTableIter it;
    gpointer k, v;
    g_hash_table_iter_init(&it, cfg->orig_background);
    while (g_hash_table_iter_next(&it, &k, &v)) {
        char *sep = strchr((char *)k, '|');
        if (!sep) continue;
        char schema[128], key[128];
        size_t sl = (size_t)(sep - (char *)k);
        if (sl >= sizeof(schema)) continue;
        memcpy(schema, k, sl);
        schema[sl] = '\0';
        str_copy(key, sizeof(key), sep + 1);
        char val[1024];
        str_copy(val, sizeof(val), (const char *)v);
        char *vp = val;
        if (*vp == '\'') vp++;
        size_t vl = strlen(vp);
        if (vl > 0 && vp[vl - 1] == '\'') vp[vl - 1] = '\0';
        if (vp[0]) purr_gsettings_set(schema, key, vp);
    }
    purr_gsettings_set("org.gnome.desktop.background", "picture-options", "zoom");
    purr_gsettings_set("org.gnome.desktop.screensaver", "picture-options", "zoom");
}

void purr_set_gnome_bg_image(PurrConfig *cfg, const char *img_path) {
    if (!cfg->static_fallback || purr_is_kde_session() || !img_path || !g_file_test(img_path, G_FILE_TEST_IS_REGULAR))
        return;
    purr_save_orig_gnome_bg(cfg);
    GFile *gf = g_file_new_for_path(img_path);
    char *uri = g_file_get_uri(gf);
    g_object_unref(gf);
    if (!uri) return;
    purr_gsettings_set("org.gnome.desktop.background", "picture-uri", uri);
    purr_gsettings_set("org.gnome.desktop.background", "picture-uri-dark", uri);
    purr_gsettings_set("org.gnome.desktop.screensaver", "picture-uri", uri);
    const char *opt = (g_ascii_strcasecmp(cfg->arrangement, "span") == 0 && cfg->display_idx < 0) ? "spanned" : "zoom";
    purr_gsettings_set("org.gnome.desktop.background", "picture-options", opt);
    purr_gsettings_set("org.gnome.desktop.screensaver", "picture-options", opt);
    g_free(uri);
}

static void fit_blit(GdkPixbuf *dst, const char *img_path, int x, int y, int w, int h) {
    GdkPixbuf *pb = gdk_pixbuf_new_from_file(img_path, NULL);
    if (!pb) return;
    int sw = gdk_pixbuf_get_width(pb), sh = gdk_pixbuf_get_height(pb);
    if (sw > 0 && sh > 0 && w > 0 && h > 0) {
        double scale = ((double)w / sw > (double)h / sh) ? ((double)w / sw) : ((double)h / sh);
        int nw = (int)(sw * scale + 0.5);
        int nh = (int)(sh * scale + 0.5);
        if (nw < 1) nw = 1;
        if (nh < 1) nh = 1;
        GdkPixbuf *sc = gdk_pixbuf_scale_simple(pb, nw, nh, GDK_INTERP_BILINEAR);
        if (sc) {
            int cx = (nw > w) ? (nw - w) / 2 : 0;
            int cy = (nh > h) ? (nh - h) / 2 : 0;
            int cw = (w < nw - cx) ? w : (nw - cx);
            int ch = (h < nh - cy) ? h : (nh - cy);
            gdk_pixbuf_copy_area(sc, cx, cy, cw, ch, dst, x + (w - cw) / 2, y + (h - ch) / 2);
            g_object_unref(sc);
        }
    }
    g_object_unref(pb);
}

void purr_apply_multi_static_bg(PurrConfig *cfg) {
    if (!cfg->static_fallback || purr_is_kde_session() || g_hash_table_size(cfg->display_assignments) == 0)
        return;
    PurrDisplay ds[PURR_MAX_DISPLAYS];
    int n = purr_displays_list(ds, PURR_MAX_DISPLAYS);
    if (n < 2) {
        GHashTableIter it;
        gpointer k, v;
        g_hash_table_iter_init(&it, cfg->display_assignments);
        while (g_hash_table_iter_next(&it, &k, &v)) {
            const PurrDisplayAssign *a = (const PurrDisplayAssign *)v;
            if (n == 1 && strcmp((const char *)k, ds[0].connector) != 0) continue;
            if (a->bg[0] && g_file_test(a->bg, G_FILE_TEST_IS_REGULAR)) {
                purr_set_gnome_bg_image(cfg, a->bg);
                return;
            }
        }
        return;
    }
    int minx = ds[0].x, miny = ds[0].y;
    int maxx = ds[0].x + ds[0].w, maxy = ds[0].y + ds[0].h;
    for (int i = 1; i < n; i++) {
        if (ds[i].x < minx) minx = ds[i].x;
        if (ds[i].y < miny) miny = ds[i].y;
        if (ds[i].x + ds[i].w > maxx) maxx = ds[i].x + ds[i].w;
        if (ds[i].y + ds[i].h > maxy) maxy = ds[i].y + ds[i].h;
    }
    int cw = (maxx - minx > 0) ? (maxx - minx) : 1920;
    int ch = (maxy - miny > 0) ? (maxy - miny) : 1080;
    GdkPixbuf *canvas = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, cw, ch);
    if (!canvas) return;
    gdk_pixbuf_fill(canvas, 0x000000ff);
    for (int i = 0; i < n; i++) {
        const PurrDisplayAssign *a = (const PurrDisplayAssign *)g_hash_table_lookup(cfg->display_assignments, ds[i].connector);
        if (a && a->bg[0] && g_file_test(a->bg, G_FILE_TEST_IS_REGULAR))
            fit_blit(canvas, a->bg, ds[i].x - minx, ds[i].y - miny, ds[i].w, ds[i].h);
    }
    char cwd[512], out[640];
    purr_cfg_get_paths(NULL, 0, cwd, sizeof(cwd), NULL, 0);
    snprintf(out, sizeof(out), "%s/active_pack/multi_static.png", cwd);
    char *dir = g_path_get_dirname(out);
    g_mkdir_with_parents(dir, 0755);
    g_free(dir);
    bool ok = gdk_pixbuf_save(canvas, out, "png", NULL, NULL);
    g_object_unref(canvas);
    if (!ok) return;
    purr_save_orig_gnome_bg(cfg);
    GFile *gf = g_file_new_for_path(out);
    char *uri = g_file_get_uri(gf);
    g_object_unref(gf);
    if (!uri) return;
    purr_gsettings_set("org.gnome.desktop.background", "picture-uri", uri);
    purr_gsettings_set("org.gnome.desktop.background", "picture-uri-dark", uri);
    purr_gsettings_set("org.gnome.desktop.screensaver", "picture-uri", uri);
    purr_gsettings_set("org.gnome.desktop.background", "picture-options", "spanned");
    purr_gsettings_set("org.gnome.desktop.screensaver", "picture-options", "spanned");
    g_free(uri);
}
