/* SPDX-License-Identifier: MIT */
#define _GNU_SOURCE
#include "purr_sys.h"

#include <ctype.h>
#include <curl/curl.h>
#include <dirent.h>
#include <gio/gio.h>
#include <json-glib/json-glib.h>
#include <math.h>
#include <stdint.h>
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_BMP
#define STBI_ONLY_TGA
#define STBI_ONLY_GIF
#include "stb/stb_image.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb/stb_image_write.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#define DEFAULT_COMM_URL    "https://raw.githubusercontent.com/rezhox/purrallax-wallpapers/main/index.json"
#define DEFAULT_WIDGETS_URL "https://raw.githubusercontent.com/rezhox/purrallax-wallpapers/main/widgets/index.json"

static void scopy(char *dst, size_t sz, const char *src) {
    if (!dst || sz == 0) return;
    g_strlcpy(dst, src ? src : "", sz);
}

static void sanitize_str(const char *in, char *out, size_t sz) {
    size_t j = 0;
    for (size_t i = 0; in && in[i] && j + 1 < sz; i++) {
        unsigned char c = (unsigned char)in[i];
        out[j++] = (isalnum(c) || c == '.' || c == '_' || c == '-') ? (char)c : '_';
    }
    out[j] = '\0';
}

void purr_sys_get_paths(char *config_dir, size_t csz, char *daemon_cwd, size_t dsz, char *bin_dir, size_t bsz) {
    const char *home = g_get_home_dir();
    const char *xdg_cfg = g_getenv("XDG_CONFIG_HOME");
    if (config_dir && csz > 0) {
        if (xdg_cfg && xdg_cfg[0]) snprintf(config_dir, csz, "%s/purrallax", xdg_cfg);
        else snprintf(config_dir, csz, "%s/.config/purrallax", home);
    }

    char self_dir[512] = "", exe[512];
    ssize_t rl = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (rl > 0) {
        exe[rl] = '\0';
        char *sl = strrchr(exe, '/');
        if (sl) { *sl = '\0'; scopy(self_dir, sizeof(self_dir), exe); }
    }
    char local_probe[640];
    snprintf(local_probe, sizeof(local_probe), "%s/purrallaxd", self_dir);
    bool use_sys = (access("/usr/lib/purrallax/purrallaxd", X_OK) == 0) &&
                   !(self_dir[0] && access(local_probe, X_OK) == 0 && strstr(self_dir, "/bin") != NULL);

    if (use_sys) {
        if (bin_dir && bsz) scopy(bin_dir, bsz, "/usr/lib/purrallax");
        if (daemon_cwd && dsz) {
            const char *xdg_data = g_getenv("XDG_DATA_HOME");
            if (xdg_data && xdg_data[0]) snprintf(daemon_cwd, dsz, "%s/purrallax", xdg_data);
            else snprintf(daemon_cwd, dsz, "%s/.local/share/purrallax", home);
        }
    } else {
        char repo[512] = ".";
        if (self_dir[0]) {
            scopy(repo, sizeof(repo), self_dir);
            char *p = strrchr(repo, '/');
            if (p && strcmp(p + 1, "bin") == 0) *p = '\0';
        }
        if (bin_dir && bsz) snprintf(bin_dir, bsz, "%s/bin", repo);
        if (daemon_cwd && dsz) scopy(daemon_cwd, dsz, repo);
    }
}

void purr_cfg_init(PurrConfig *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    snprintf(cfg->wallpaper_dir, sizeof(cfg->wallpaper_dir), "%s/Pictures/Purrallax", g_get_home_dir());
    scopy(cfg->author, sizeof(cfg->author), g_get_user_name());
    scopy(cfg->fit, sizeof(cfg->fit), "Fill");
    scopy(cfg->arrangement, sizeof(cfg->arrangement), "Per display");
    cfg->display_idx = -1;
    scopy(cfg->fps_cap, sizeof(cfg->fps_cap), "Auto");
    cfg->pause_fullscreen = cfg->pause_covered = cfg->pause_battery = cfg->pause_locked = cfg->static_fallback = true;
    cfg->depth = 45;
    cfg->speed = 30;
    scopy(cfg->community_url, sizeof(cfg->community_url), DEFAULT_COMM_URL);
    cfg->display_assignments = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    cfg->orig_background = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
}

void purr_cfg_free(PurrConfig *cfg) {
    if (cfg->display_assignments) { g_hash_table_destroy(cfg->display_assignments); cfg->display_assignments = NULL; }
    if (cfg->orig_background) { g_hash_table_destroy(cfg->orig_background); cfg->orig_background = NULL; }
}

static const char *jstr(JsonObject *o, const char *k) {
    if (!json_object_has_member(o, k)) return NULL;
    JsonNode *n = json_object_get_member(o, k);
    return (n && JSON_NODE_HOLDS_VALUE(n) && json_node_get_value_type(n) == G_TYPE_STRING) ? json_node_get_string(n) : NULL;
}
static bool jbool(JsonObject *o, const char *k, bool fb) {
    if (!json_object_has_member(o, k)) return fb;
    JsonNode *n = json_object_get_member(o, k);
    return (n && JSON_NODE_HOLDS_VALUE(n) && json_node_get_value_type(n) == G_TYPE_BOOLEAN) ? json_node_get_boolean(n) : fb;
}
static gint64 jint(JsonObject *o, const char *k, gint64 fb) {
    if (!json_object_has_member(o, k)) return fb;
    JsonNode *n = json_object_get_member(o, k);
    if (!n || !JSON_NODE_HOLDS_VALUE(n)) return fb;
    GType t = json_node_get_value_type(n);
    return (t == G_TYPE_INT64) ? json_node_get_int(n) : (t == G_TYPE_DOUBLE ? (gint64)json_node_get_double(n) : fb);
}

void purr_cfg_load(PurrConfig *cfg) {
    char cdir[512], path[640];
    purr_sys_get_paths(cdir, sizeof(cdir), NULL, 0, NULL, 0);
    snprintf(path, sizeof(path), "%s/config.json", cdir);
    JsonParser *p = json_parser_new();
    if (!json_parser_load_from_file(p, path, NULL)) { g_object_unref(p); return; }
    JsonNode *root = json_parser_get_root(p);
    if (!root || !JSON_NODE_HOLDS_OBJECT(root)) { g_object_unref(p); return; }
    JsonObject *o = json_node_get_object(root);
    const char *s;
    if ((s = jstr(o, "wallpaper_dir"))) scopy(cfg->wallpaper_dir, sizeof(cfg->wallpaper_dir), s);
    if ((s = jstr(o, "author"))) scopy(cfg->author, sizeof(cfg->author), s);
    if ((s = jstr(o, "fit"))) scopy(cfg->fit, sizeof(cfg->fit), s);
    if ((s = jstr(o, "arrangement"))) scopy(cfg->arrangement, sizeof(cfg->arrangement), s);
    cfg->display_idx = (int)jint(o, "display_idx", cfg->display_idx);
    if ((s = jstr(o, "display_connector"))) scopy(cfg->display_connector, sizeof(cfg->display_connector), s);
    if ((s = jstr(o, "fps_cap"))) scopy(cfg->fps_cap, sizeof(cfg->fps_cap), s);
    cfg->pause_fullscreen = jbool(o, "pause_fullscreen", cfg->pause_fullscreen);
    cfg->pause_covered = jbool(o, "pause_covered", cfg->pause_covered);
    cfg->pause_battery = jbool(o, "pause_battery", cfg->pause_battery);
    cfg->pause_locked = jbool(o, "pause_locked", cfg->pause_locked);
    cfg->static_fallback = jbool(o, "static_fallback", cfg->static_fallback);
    cfg->downscale_1080p = jbool(o, "downscale_1080p", cfg->downscale_1080p);
    cfg->translucent_bars = jbool(o, "translucent_bars", cfg->translucent_bars);
    cfg->dynamic_blur = jbool(o, "dynamic_blur", cfg->dynamic_blur);
    cfg->autostart = jbool(o, "autostart", cfg->autostart);
    if ((s = jstr(o, "last_media")) && g_utf8_validate(s, -1, NULL)) scopy(cfg->last_media, sizeof(cfg->last_media), s);
    if ((s = jstr(o, "last_depth"))) scopy(cfg->last_depth, sizeof(cfg->last_depth), s);
    if ((s = jstr(o, "last_kind"))) scopy(cfg->last_kind, sizeof(cfg->last_kind), s);
    cfg->depth = (int)jint(o, "depth", cfg->depth);
    cfg->speed = (int)jint(o, "speed", cfg->speed);
    if ((s = jstr(o, "community_url"))) {
        /* Migrate stale localhost dev URL to live community index */
        if (g_str_has_prefix(s, "http://127.0.0.1:8787")) scopy(cfg->community_url, sizeof(cfg->community_url), DEFAULT_COMM_URL);
        else scopy(cfg->community_url, sizeof(cfg->community_url), s);
    }
    if ((s = jstr(o, "orig_kde_theme"))) scopy(cfg->orig_kde_theme, sizeof(cfg->orig_kde_theme), s);
    cfg->kde_user_paused = jbool(o, "kde_user_paused", cfg->kde_user_paused);

    g_hash_table_remove_all(cfg->display_assignments);
    if (json_object_has_member(o, "display_assignments")) {
        JsonObject *da = json_object_get_object_member(o, "display_assignments");
        if (da) {
            GList *ks = json_object_get_members(da);
            for (GList *l = ks; l; l = l->next) {
                JsonNode *en = json_object_get_member(da, (const char *)l->data);
                if (!en || !JSON_NODE_HOLDS_OBJECT(en)) continue;
                JsonObject *eo = json_node_get_object(en);
                PurrDisplayAssign *a = g_new0(PurrDisplayAssign, 1);
                if ((s = jstr(eo, "media"))) scopy(a->media, sizeof(a->media), s);
                if ((s = jstr(eo, "depth"))) scopy(a->depth, sizeof(a->depth), s);
                if ((s = jstr(eo, "kind"))) scopy(a->kind, sizeof(a->kind), s);
                if ((s = jstr(eo, "bg"))) scopy(a->bg, sizeof(a->bg), s);
                g_hash_table_insert(cfg->display_assignments, g_strdup((const char *)l->data), a);
            }
            g_list_free(ks);
        }
    }
    g_hash_table_remove_all(cfg->orig_background);
    if (json_object_has_member(o, "orig_background")) {
        JsonObject *ob = json_object_get_object_member(o, "orig_background");
        if (ob) {
            GList *ks = json_object_get_members(ob);
            for (GList *l = ks; l; l = l->next) {
                const char *v = jstr(ob, (const char *)l->data);
                if (v) g_hash_table_insert(cfg->orig_background, g_strdup((const char *)l->data), g_strdup(v));
            }
            g_list_free(ks);
        }
    }
    g_object_unref(p);
}

bool purr_cfg_save(const PurrConfig *cfg) {
    char cdir[512], path[640], tmp[680];
    purr_sys_get_paths(cdir, sizeof(cdir), NULL, 0, NULL, 0);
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
    GHashTableIter it; gpointer k, v;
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
    purr_sys_get_paths(cdir, sizeof(cdir), NULL, 0, NULL, 0);
    g_mkdir_with_parents(cdir, 0755);
    snprintf(path, sizeof(path), "%s/display.conf", cdir);
    snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long)getpid());
    const char *arr = g_ascii_strcasecmp(cfg->arrangement, "span") == 0 ? "span"
                    : (g_ascii_strcasecmp(cfg->arrangement, "duplicate") == 0 ? "duplicate" : "per");
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "arrange=%s\nmonitor=%d\n", arr, cfg->display_idx);
    fclose(f);
    rename(tmp, path);
}

void purr_cfg_write_bars_conf(const PurrConfig *cfg) {
    char cdir[512], path[640], tmp[680];
    purr_sys_get_paths(cdir, sizeof(cdir), NULL, 0, NULL, 0);
    g_mkdir_with_parents(cdir, 0755);
    snprintf(path, sizeof(path), "%s/bars.conf", cdir);
    snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long)getpid());
    int t = cfg->translucent_bars ? 1 : 0, bl = (t && cfg->dynamic_blur) ? 1 : 0;
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "translucent_bars=%d\ndynamic_blur=%d\nmode=%s\n", t, bl, bl ? "blur" : (t ? "translucent" : "disabled"));
    fclose(f);
    rename(tmp, path);
}

void purr_cfg_sync_autostart(bool enabled) {
    char path[512];
    const char *xdg = g_getenv("XDG_CONFIG_HOME");
    snprintf(path, sizeof(path), "%s/autostart/purrallax.desktop",
             (xdg && xdg[0]) ? xdg : g_get_home_dir());
    if (!(xdg && xdg[0])) snprintf(path, sizeof(path), "%s/.config/autostart/purrallax.desktop", g_get_home_dir());
    if (!enabled) { unlink(path); return; }
    char *dir = g_path_get_dirname(path);
    g_mkdir_with_parents(dir, 0755);
    g_free(dir);
    FILE *f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "[Desktop Entry]\nType=Application\nName=Purrallax Wallpaper\nExec=/usr/bin/purrallax --restore\nX-GNOME-Autostart-enabled=true\nNoDisplay=true\n");
    fclose(f);
}

static int cmp_disp(const void *a, const void *b) {
    const PurrDisplay *da = (const PurrDisplay *)a, *db = (const PurrDisplay *)b;
    if (da->primary != db->primary) return da->primary ? -1 : 1;
    if (da->x != db->x) return da->x - db->x;
    if (da->y != db->y) return da->y - db->y;
    return strcmp(da->connector, db->connector);
}

int purr_displays_list(PurrDisplay *out, int max_out) {
    int count = 0;
    GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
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
                char *conn = NULL, *ve = NULL, *pr = NULL, *se = NULL;
                GVariantIter *modes = NULL, *mp = NULL;
                while (g_variant_iter_loop(mons, "((ssss)a(siiddada{sv})a{sv})", &conn, &ve, &pr, &se, &modes, &mp)) {
                    char *mid = NULL; gint32 w = 0, h = 0; gdouble rf = 0, ps = 1.0;
                    GVariant *sc = NULL, *mdp = NULL;
                    while (g_variant_iter_loop(modes, "(siiddad@a{sv})", &mid, &w, &h, &rf, &ps, &sc, &mdp)) {
                        gboolean cur = FALSE;
                        if (mdp && g_variant_lookup(mdp, "is-current", "b", &cur) && cur) {
                            int *sz = g_new(int, 2); sz[0] = (int)w; sz[1] = (int)h;
                            g_hash_table_insert(sizes, g_strdup(conn), sz);
                        }
                    }
                }
                g_variant_iter_free(mons);
            }
            if (logical) {
                gint32 x = 0, y = 0; gdouble scale = 1.0; guint32 tr = 0; gboolean primary = FALSE;
                GVariantIter *ml = NULL, *lp = NULL;
                while (g_variant_iter_loop(logical, "(iiduba(ssss)a{sv})", &x, &y, &scale, &tr, &primary, &ml, &lp)) {
                    if (count >= max_out) continue;
                    char *conn = NULL, *ve = NULL, *pr = NULL, *se = NULL;
                    if (ml && g_variant_iter_next(ml, "(ssss)", &conn, &ve, &pr, &se)) {
                        PurrDisplay *d = &out[count++];
                        memset(d, 0, sizeof(*d));
                        scopy(d->connector, sizeof(d->connector), conn);
                        d->primary = primary ? true : false;
                        d->x = (int)x; d->y = (int)y;
                        int *sz = (int *)g_hash_table_lookup(sizes, conn);
                        int pw = sz ? sz[0] : 1920, ph = sz ? sz[1] : 1080;
                        d->w = (scale > 0.1) ? (int)(pw / scale + 0.5) : pw;
                        d->h = (scale > 0.1) ? (int)(ph / scale + 0.5) : ph;
                        g_free(conn); g_free(ve); g_free(pr); g_free(se);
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
    if (count > 1) qsort(out, (size_t)count, sizeof(PurrDisplay), cmp_disp);
    return count;
}

int purr_max_monitor_height(void) {
    PurrDisplay ds[PURR_MAX_DISPLAYS];
    int n = purr_displays_list(ds, PURR_MAX_DISPLAYS), best = 0;
    for (int i = 0; i < n; i++) if (ds[i].h > best) best = ds[i].h;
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

static void gsettings_set(const char *schema, const char *key, const char *val) {
    char *argv[] = { "gsettings", "set", (char *)schema, (char *)key, (char *)val, NULL };
    g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                 NULL, NULL, NULL, NULL, NULL, NULL);
}

static char *gsettings_get(const char *schema, const char *key) {
    char *argv[] = { "gsettings", "get", (char *)schema, (char *)key, NULL };
    char *out = NULL; gint rc = 0;
    if (!g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL,
                      NULL, NULL, &out, NULL, &rc, NULL) || rc != 0) {
        g_free(out); return NULL;
    }
    if (out) g_strstrip(out);
    return out;
}

static void save_orig_bg(PurrConfig *cfg) {
    if (g_hash_table_size(cfg->orig_background) > 0) return;
    const char *p[3][2] = {
        { "org.gnome.desktop.background", "picture-uri" },
        { "org.gnome.desktop.background", "picture-uri-dark" },
        { "org.gnome.desktop.screensaver", "picture-uri" },
    };
    for (int i = 0; i < 3; i++) {
        char *v = gsettings_get(p[i][0], p[i][1]);
        if (v && v[0]) {
            char k[160]; snprintf(k, sizeof(k), "%s|%s", p[i][0], p[i][1]);
            g_hash_table_insert(cfg->orig_background, g_strdup(k), v);
        } else g_free(v);
    }
    purr_cfg_save(cfg);
}

void purr_restore_orig_gnome_bg(const PurrConfig *cfg) {
    GHashTableIter it; gpointer k, v;
    g_hash_table_iter_init(&it, cfg->orig_background);
    while (g_hash_table_iter_next(&it, &k, &v)) {
        char *sep = strchr((char *)k, '|');
        if (!sep) continue;
        char sc[128], ky[128], val[1024];
        size_t sl = (size_t)(sep - (char *)k);
        if (sl >= sizeof(sc)) continue;
        memcpy(sc, k, sl); sc[sl] = '\0';
        scopy(ky, sizeof(ky), sep + 1);
        scopy(val, sizeof(val), (const char *)v);
        char *vp = val; if (*vp == '\'') vp++;
        size_t vl = strlen(vp); if (vl > 0 && vp[vl - 1] == '\'') vp[vl - 1] = '\0';
        if (vp[0]) gsettings_set(sc, ky, vp);
    }
    gsettings_set("org.gnome.desktop.background", "picture-options", "zoom");
    gsettings_set("org.gnome.desktop.screensaver", "picture-options", "zoom");
}

static void set_gnome_bg_file(PurrConfig *cfg, const char *img_path) {
    if (!cfg->static_fallback || purr_is_kde_session() || !img_path || !g_file_test(img_path, G_FILE_TEST_IS_REGULAR)) return;
    save_orig_bg(cfg);
    GFile *gf = g_file_new_for_path(img_path);
    char *uri = g_file_get_uri(gf);
    g_object_unref(gf);
    if (!uri) return;
    gsettings_set("org.gnome.desktop.background", "picture-uri", uri);
    gsettings_set("org.gnome.desktop.background", "picture-uri-dark", uri);
    gsettings_set("org.gnome.desktop.screensaver", "picture-uri", uri);
    const char *opt = (g_ascii_strcasecmp(cfg->arrangement, "span") == 0 && cfg->display_idx < 0) ? "spanned" : "zoom";
    gsettings_set("org.gnome.desktop.background", "picture-options", opt);
    gsettings_set("org.gnome.desktop.screensaver", "picture-options", opt);
    g_free(uri);
}

static unsigned char *bilinear_resize_rgba(const unsigned char *src, int sw, int sh, int dw, int dh) {
    if (!src || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return NULL;
    unsigned char *dst = (unsigned char *)malloc((size_t)dw * (size_t)dh * 4);
    if (!dst) return NULL;
    double sx = (double)sw / (double)dw;
    double sy = (double)sh / (double)dh;
    for (int y = 0; y < dh; y++) {
        double fy = (y + 0.5) * sy - 0.5;
        if (fy < 0.0) fy = 0.0;
        int y0 = (int)fy;
        int y1 = (y0 + 1 < sh) ? y0 + 1 : sh - 1;
        double wy = fy - y0;
        for (int x = 0; x < dw; x++) {
            double fx = (x + 0.5) * sx - 0.5;
            if (fx < 0.0) fx = 0.0;
            int x0 = (int)fx;
            int x1 = (x0 + 1 < sw) ? x0 + 1 : sw - 1;
            double wx = fx - x0;
            const unsigned char *p00 = src + ((size_t)y0 * sw + x0) * 4;
            const unsigned char *p10 = src + ((size_t)y0 * sw + x1) * 4;
            const unsigned char *p01 = src + ((size_t)y1 * sw + x0) * 4;
            const unsigned char *p11 = src + ((size_t)y1 * sw + x1) * 4;
            unsigned char *dp = dst + ((size_t)y * dw + x) * 4;
            for (int c = 0; c < 4; c++) {
                double top = p00[c] + (p10[c] - p00[c]) * wx;
                double bot = p01[c] + (p11[c] - p01[c]) * wx;
                int v = (int)(top + (bot - top) * wy + 0.5);
                dp[c] = (unsigned char)(v < 0 ? 0 : (v > 255 ? 255 : v));
            }
        }
    }
    return dst;
}

unsigned char *purr_img_load_rgba_scaled(const char *path, int max_w, int max_h, int *out_w, int *out_h) {
    if (out_w) *out_w = 0;
    if (out_h) *out_h = 0;
    if (!path || !g_file_test(path, G_FILE_TEST_IS_REGULAR)) return NULL;
    int sw = 0, sh = 0, comp = 0;
    unsigned char *raw = stbi_load(path, &sw, &sh, &comp, 4);
    if (!raw || sw <= 0 || sh <= 0) {
        if (raw) stbi_image_free(raw);
        return NULL;
    }
    if (max_w > 0 && max_h > 0 && (sw > max_w || sh > max_h)) {
        double sc = fmin((double)max_w / (double)sw, (double)max_h / (double)sh);
        int dw = MAX(1, (int)(sw * sc + 0.5));
        int dh = MAX(1, (int)(sh * sc + 0.5));
        unsigned char *scaled = bilinear_resize_rgba(raw, sw, sh, dw, dh);
        stbi_image_free(raw);
        if (!scaled) return NULL;
        if (out_w) *out_w = dw;
        if (out_h) *out_h = dh;
        return scaled;
    }
    size_t nbytes = (size_t)sw * (size_t)sh * 4;
    unsigned char *copy = (unsigned char *)malloc(nbytes);
    if (copy) memcpy(copy, raw, nbytes);
    stbi_image_free(raw);
    if (!copy) return NULL;
    if (out_w) *out_w = sw;
    if (out_h) *out_h = sh;
    return copy;
}

static void fit_blit_rgb(unsigned char *dst, int dst_w, int dst_h, const char *img, int dx, int dy, int w, int h) {
    int sw = 0, sh = 0;
    unsigned char *src = purr_img_load_rgba_scaled(img, 0, 0, &sw, &sh);
    if (!src || sw <= 0 || sh <= 0 || w <= 0 || h <= 0) { free(src); return; }
    double sc = ((double)w / sw > (double)h / sh) ? ((double)w / sw) : ((double)h / sh);
    int nw = MAX(1, (int)(sw * sc + 0.5)), nh = MAX(1, (int)(sh * sc + 0.5));
    unsigned char *sp = bilinear_resize_rgba(src, sw, sh, nw, nh);
    free(src);
    if (!sp) return;
    int cx = MAX(0, (nw - w) / 2), cy = MAX(0, (nh - h) / 2);
    int cw = MIN(w, nw - cx), ch = MIN(h, nh - cy);
    int ox = dx + (w - cw) / 2, oy = dy + (h - ch) / 2;
    for (int y = 0; y < ch; y++) {
        int ty = oy + y;
        if (ty < 0 || ty >= dst_h) continue;
        for (int x = 0; x < cw; x++) {
            int tx = ox + x;
            if (tx < 0 || tx >= dst_w) continue;
            const unsigned char *p = sp + ((size_t)(cy + y) * nw + (cx + x)) * 4;
            unsigned char *dp = dst + ((size_t)ty * dst_w + tx) * 3;
            dp[0] = p[0]; dp[1] = p[1]; dp[2] = p[2];
        }
    }
    free(sp);
}

void purr_apply_multi_static_bg(PurrConfig *cfg) {
    if (!cfg->static_fallback || purr_is_kde_session() || g_hash_table_size(cfg->display_assignments) == 0) return;
    PurrDisplay ds[PURR_MAX_DISPLAYS];
    int n = purr_displays_list(ds, PURR_MAX_DISPLAYS);
    if (n < 2) {
        GHashTableIter it; gpointer k, v;
        g_hash_table_iter_init(&it, cfg->display_assignments);
        while (g_hash_table_iter_next(&it, &k, &v)) {
            const PurrDisplayAssign *a = (const PurrDisplayAssign *)v;
            if (n == 1 && strcmp((const char *)k, ds[0].connector) != 0) continue;
            if (a->bg[0] && g_file_test(a->bg, G_FILE_TEST_IS_REGULAR)) { set_gnome_bg_file(cfg, a->bg); return; }
        }
        return;
    }
    int minx = ds[0].x, miny = ds[0].y, maxx = ds[0].x + ds[0].w, maxy = ds[0].y + ds[0].h;
    for (int i = 1; i < n; i++) {
        if (ds[i].x < minx) minx = ds[i].x; if (ds[i].y < miny) miny = ds[i].y;
        if (ds[i].x + ds[i].w > maxx) maxx = ds[i].x + ds[i].w; if (ds[i].y + ds[i].h > maxy) maxy = ds[i].y + ds[i].h;
    }
    int cw = MAX(1, maxx - minx), ch = MAX(1, maxy - miny);
    unsigned char *cv = (unsigned char *)calloc((size_t)cw * (size_t)ch * 3, 1);
    if (!cv) return;
    for (int i = 0; i < n; i++) {
        const PurrDisplayAssign *a = (const PurrDisplayAssign *)g_hash_table_lookup(cfg->display_assignments, ds[i].connector);
        if (a && a->bg[0]) fit_blit_rgb(cv, cw, ch, a->bg, ds[i].x - minx, ds[i].y - miny, ds[i].w, ds[i].h);
    }
    char cwd[512], out[640], sig_path[660];
    purr_sys_get_paths(NULL, 0, cwd, sizeof(cwd), NULL, 0);
    snprintf(out, sizeof(out), "%s/active_pack/multi_static.png", cwd);
    snprintf(sig_path, sizeof(sig_path), "%s/active_pack/multi_static.sig", cwd);
    char sig[2048];
    sig[0] = '\0';
    for (int i = 0; i < n; i++) {
        const PurrDisplayAssign *a = (const PurrDisplayAssign *)g_hash_table_lookup(cfg->display_assignments, ds[i].connector);
        char line[320];
        snprintf(line, sizeof(line), "%s:%dx%d+%d+%d=%s\n", ds[i].connector, ds[i].w, ds[i].h, ds[i].x, ds[i].y,
                 (a && a->bg[0]) ? a->bg : "");
        g_strlcat(sig, line, sizeof(sig));
    }
    if (g_file_test(out, G_FILE_TEST_IS_REGULAR)) {
        gchar *old_sig = NULL; gsize old_len = 0;
        if (g_file_get_contents(sig_path, &old_sig, &old_len, NULL)) {
            bool same = (old_sig && strcmp(old_sig, sig) == 0);
            g_free(old_sig);
            if (same) { free(cv); return; }
        }
    }
    char *dir = g_path_get_dirname(out); g_mkdir_with_parents(dir, 0755); g_free(dir);
    bool ok = (stbi_write_png(out, cw, ch, 3, cv, cw * 3) != 0);
    free(cv);
    if (!ok) return;
    g_file_set_contents(sig_path, sig, -1, NULL);
    save_orig_bg(cfg);
    GFile *gf = g_file_new_for_path(out);
    char *uri = g_file_get_uri(gf);
    g_object_unref(gf);
    if (!uri) return;
    gsettings_set("org.gnome.desktop.background", "picture-uri", uri);
    gsettings_set("org.gnome.desktop.background", "picture-uri-dark", uri);
    gsettings_set("org.gnome.desktop.screensaver", "picture-uri", uri);
    gsettings_set("org.gnome.desktop.background", "picture-options", "spanned");
    gsettings_set("org.gnome.desktop.screensaver", "picture-options", "spanned");
    g_free(uri);
}

/* ---------------- IPC ---------------- */

static void sock_path_for(const char *conn, char *out, size_t sz) {
    const char *xdg = g_getenv("XDG_RUNTIME_DIR");
    const char *base = (xdg && xdg[0]) ? xdg : "/tmp";
    char prefix[64];
    if (xdg && xdg[0]) scopy(prefix, sizeof(prefix), "purrallax");
    else snprintf(prefix, sizeof(prefix), "purrallax-%ld", (long)getuid());
    if (conn && conn[0]) {
        char safe[64]; sanitize_str(conn, safe, sizeof(safe));
        snprintf(out, sz, "%s/%s-m-%s.sock", base, prefix, safe);
    } else {
        snprintf(out, sz, "%s/%s.sock", base, prefix);
    }
}

bool purr_ipc_send(const char *sock_path, const char *cmd, char *resp, size_t resp_sz) {
    if (resp && resp_sz > 0) resp[0] = '\0';
    if (!sock_path || !g_file_test(sock_path, G_FILE_TEST_EXISTS)) return false;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    struct timeval tv = { .tv_sec = 2, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    struct sockaddr_un addr; memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(sock_path) >= sizeof(addr.sun_path)) { close(fd); return false; }
    strcpy(addr.sun_path, sock_path);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) { close(fd); return false; }
    char *line = g_strdup_printf("%s\n", cmd);
    size_t l = strlen(line);
    bool ok = (write(fd, line, l) == (ssize_t)l);
    g_free(line);
    if (ok && resp && resp_sz > 1) {
        ssize_t r = read(fd, resp, resp_sz - 1);
        if (r > 0) { resp[r] = '\0'; g_strstrip(resp); }
    }
    close(fd);
    return ok;
}

static bool is_wp_sock(const char *fn) {
    size_t l = strlen(fn);
    return l > 5 && strcmp(fn + l - 5, ".sock") == 0 &&
           (strcmp(fn, "purrallax.sock") == 0 || strncmp(fn, "purrallax-m", 11) == 0);
}

bool purr_ipc_broadcast(const char *cmd, char *last_resp, size_t resp_sz) {
    if (last_resp && resp_sz > 0) last_resp[0] = '\0';
    const char *xdg = g_getenv("XDG_RUNTIME_DIR");
    const char *rt = (xdg && xdg[0]) ? xdg : "/tmp";
    DIR *d = opendir(rt);
    if (!d) return false;
    bool any = false;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!is_wp_sock(de->d_name)) continue;
        char sp[512]; snprintf(sp, sizeof(sp), "%s/%s", rt, de->d_name);
        if (purr_ipc_send(sp, cmd, last_resp, resp_sz)) any = true;
    }
    closedir(d);
    return any;
}

int purr_ipc_count_active(void) {
    const char *xdg = g_getenv("XDG_RUNTIME_DIR");
    const char *rt = (xdg && xdg[0]) ? xdg : "/tmp";
    DIR *d = opendir(rt);
    if (!d) return 0;
    int n = 0; struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!is_wp_sock(de->d_name)) continue;
        char sp[512], resp[512]; snprintf(sp, sizeof(sp), "%s/%s", rt, de->d_name);
        if (purr_ipc_send(sp, "status", resp, sizeof(resp))) n++;
    }
    closedir(d);
    return n;
}

bool purr_ipc_is_any_paused(void) {
    const char *xdg = g_getenv("XDG_RUNTIME_DIR");
    const char *rt = (xdg && xdg[0]) ? xdg : "/tmp";
    DIR *d = opendir(rt);
    if (!d) return false;
    bool saw = false, active = false; struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!is_wp_sock(de->d_name)) continue;
        char sp[512], resp[2048]; snprintf(sp, sizeof(sp), "%s/%s", rt, de->d_name);
        if (!purr_ipc_send(sp, "status", resp, sizeof(resp))) continue;
        saw = true;
        if (strstr(resp, "worker=gpu_video") || strstr(resp, "worker=gpu_parallax")) active = true;
    }
    closedir(d);
    return saw && !active;
}

void purr_push_bars_ipc(const PurrConfig *cfg) {
    char c1[64], c2[64], r1[1024] = "", r2[1024] = "";
    int t = cfg->translucent_bars ? 1 : 0, bl = (t && cfg->dynamic_blur) ? 1 : 0;
    snprintf(c1, sizeof(c1), "config translucent_bars %d", t);
    snprintf(c2, sizeof(c2), "config dynamic_blur %d", bl);
    if (!(purr_ipc_broadcast(c1, r1, sizeof(r1)) && purr_ipc_broadcast(c2, r2, sizeof(r2)) &&
          strstr(r1, "translucent_bars=") && strstr(r2, "dynamic_blur=")))
        purr_cfg_write_bars_conf(cfg);
}

static bool ensure_daemon(const char *conn, char *err, size_t err_sz, bool *out_fresh) {
    if (out_fresh) *out_fresh = false;
    char sp[256], resp[256];
    sock_path_for(conn, sp, sizeof(sp));
    if (purr_ipc_send(sp, "status", resp, sizeof(resp))) return true;
    if (out_fresh) *out_fresh = true;
    char cwd[512], bdir[512], dbin[640], rbin[640];
    purr_sys_get_paths(NULL, 0, cwd, sizeof(cwd), bdir, sizeof(bdir));
    snprintf(dbin, sizeof(dbin), "%s/purrallaxd", bdir);
    snprintf(rbin, sizeof(rbin), "%s/purrallax-render", bdir);
    if (access(dbin, X_OK) != 0 || access(rbin, X_OK) != 0) {
        if (err && err_sz) snprintf(err, err_sz, "Missing daemon in %s", bdir);
        return false;
    }
    g_mkdir_with_parents(cwd, 0755);
    char safe[64], unit[128];
    if (conn && conn[0]) { sanitize_str(conn, safe, sizeof(safe)); snprintf(unit, sizeof(unit), "purrallaxd-m-%s", safe); }
    else snprintf(unit, sizeof(unit), "purrallaxd-%ld", (long)getpid());
    char *sr = g_find_program_in_path("systemd-run");
    if (sr) {
        GPtrArray *a = g_ptr_array_new_with_free_func(g_free);
        g_ptr_array_add(a, g_strdup(sr));
        g_ptr_array_add(a, g_strdup("--user"));
        g_ptr_array_add(a, g_strdup("--quiet"));
        g_ptr_array_add(a, g_strdup("--collect"));
        g_ptr_array_add(a, g_strdup_printf("--unit=%s", unit));
        g_ptr_array_add(a, g_strdup_printf("--working-directory=%s", cwd));
        const char *eks[] = { "WAYLAND_DISPLAY", "DISPLAY", "XDG_RUNTIME_DIR", "XDG_CURRENT_DESKTOP",
                              "XDG_SESSION_TYPE", "DBUS_SESSION_BUS_ADDRESS", "XDG_CONFIG_HOME",
                              "XDG_DATA_HOME", "HOME", "USER", "LANG", "LIBVA_DRIVER_NAME", NULL };
        for (int i = 0; eks[i]; i++) {
            const char *v = g_getenv(eks[i]);
            if (v && v[0]) g_ptr_array_add(a, g_strdup_printf("--setenv=%s=%s", eks[i], v));
        }
        if (conn && conn[0]) {
            g_ptr_array_add(a, g_strdup_printf("--setenv=PURR_SOCK=%s", sp));
            g_ptr_array_add(a, g_strdup_printf("--setenv=PURR_CONNECTOR=%s", conn));
            g_ptr_array_add(a, g_strdup("--setenv=PURR_ARRANGE=duplicate"));
        }
        g_ptr_array_add(a, g_strdup(dbin));
        g_ptr_array_add(a, g_strdup(rbin));
        g_ptr_array_add(a, NULL);
        g_spawn_sync(NULL, (char **)a->pdata, NULL, G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                     NULL, NULL, NULL, NULL, NULL, NULL);
        g_ptr_array_free(a, TRUE);
        g_free(sr);
    }
    for (int i = 0; i < 30; i++) {
        usleep(60000);
        if (purr_ipc_send(sp, "status", resp, sizeof(resp))) return true;
    }
    if (err && err_sz) scopy(err, err_sz, "purrallaxd failed to open socket");
    return false;
}

void purr_daemon_stop_all(bool restore_bg) {
    char bdir[512], tbin[640];
    purr_sys_get_paths(NULL, 0, NULL, 0, bdir, sizeof(bdir));
    snprintf(tbin, sizeof(tbin), "%s/purrallax-tray", bdir);
    if (access(tbin, X_OK) == 0 && restore_bg) {
        char *argv[] = { tbin, "--stop-all", NULL };
        g_spawn_sync(NULL, argv, NULL, G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                     NULL, NULL, NULL, NULL, NULL, NULL);
        return;
    }
    purr_ipc_broadcast("quit", NULL, 0);
}

void purr_spawn_tray(void) {
    char bdir[512], tbin[640];
    purr_sys_get_paths(NULL, 0, NULL, 0, bdir, sizeof(bdir));
    snprintf(tbin, sizeof(tbin), "%s/purrallax-tray", bdir);
    if (access(tbin, X_OK) != 0) return;
    char *argv[] = { tbin, NULL };
    g_spawn_async(NULL, argv, NULL, G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                  NULL, NULL, NULL, NULL);
}

void purr_restore_widgets(void) {
    char cdir[512], wconf[640], bdir[512], wbin[640];
    purr_sys_get_paths(cdir, sizeof(cdir), NULL, 0, bdir, sizeof(bdir));
    snprintf(wconf, sizeof(wconf), "%s/widgets.conf", cdir);
    FILE *f = fopen(wconf, "r");
    if (!f) return;
    bool has = false; char line[2048];
    while (fgets(line, sizeof(line), f)) {
        char *p = line; while (*p && isspace((unsigned char)*p)) p++;
        if (!*p || *p == '#' || *p == '@') continue;
        char *tab = strchr(p, '\t');
        if (tab && tab[1] == '1') { has = true; break; }
    }
    fclose(f);
    if (!has) return;
    const char *xdg = g_getenv("XDG_RUNTIME_DIR");
    char ws[256], resp[256];
    snprintf(ws, sizeof(ws), "%s/purrallax-widgets.sock", (xdg && xdg[0]) ? xdg : "/tmp");
    if (purr_ipc_send(ws, "status", resp, sizeof(resp))) { purr_ipc_send(ws, "reload", NULL, 0); return; }
    snprintf(wbin, sizeof(wbin), "%s/purrallax-widgets", bdir);
    if (access(wbin, X_OK) == 0) {
        char *argv[] = { wbin, NULL };
        g_spawn_async(NULL, argv, NULL, G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                      NULL, NULL, NULL, NULL);
    }
}

bool purr_is_video_ext(const char *path) {
    const char *d = path ? strrchr(path, '.') : NULL;
    return d && (!g_ascii_strcasecmp(d, ".mp4") || !g_ascii_strcasecmp(d, ".mkv") ||
                 !g_ascii_strcasecmp(d, ".webm") || !g_ascii_strcasecmp(d, ".mov") || !g_ascii_strcasecmp(d, ".avi"));
}

bool purr_is_image_ext(const char *path) {
    const char *d = path ? strrchr(path, '.') : NULL;
    return d && (!g_ascii_strcasecmp(d, ".ppm") || !g_ascii_strcasecmp(d, ".png") ||
                 !g_ascii_strcasecmp(d, ".jpg") || !g_ascii_strcasecmp(d, ".jpeg") || !g_ascii_strcasecmp(d, ".webp"));
}

static bool probe_h(const char *path, int *h) {
    *h = 0;
    char *argv[] = { "ffprobe", "-v", "error", "-select_streams", "v:0",
                     "-show_entries", "stream=height", "-of", "csv=p=0", (char *)path, NULL };
    char *out = NULL; gint rc = 0;
    if (g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL,
                     NULL, NULL, &out, NULL, &rc, NULL) && rc == 0 && out)
        *h = atoi(out);
    g_free(out);
    return *h > 0;
}

static void file_slug(const char *src, char *out, size_t sz) {
    char *bn = g_path_get_basename(src), *dot = strrchr(bn, '.');
    if (dot) *dot = '\0';
    char *hex = g_compute_checksum_for_string(G_CHECKSUM_SHA256, src, -1);
    char clean[96]; sanitize_str(bn, clean, sizeof(clean));
    snprintf(out, sz, "%s_%.8s", clean, hex ? hex : "00000000");
    g_free(hex); g_free(bn);
}

static bool purr_apply_item_ex(PurrConfig *cfg, const char *media_path, const char *depth_path,
                               const char *kind, const char *target_conn, bool skip_bg, char *err, size_t err_sz) {
    purr_cfg_write_display_conf(cfg);
    if (!media_path || !g_file_test(media_path, G_FILE_TEST_IS_REGULAR)) {
        if (err && err_sz) scopy(err, err_sz, "Wallpaper file not found");
        return false;
    }
    const char *conn = (target_conn && target_conn[0]) ? target_conn : cfg->display_connector;
    if (conn && conn[0]) {
        char shared[256]; sock_path_for(NULL, shared, sizeof(shared));
        if (g_file_test(shared, G_FILE_TEST_EXISTS)) purr_ipc_send(shared, "quit", NULL, 0);
    } else {
        const char *xdg = g_getenv("XDG_RUNTIME_DIR");
        const char *rt = (xdg && xdg[0]) ? xdg : "/tmp";
        DIR *d = opendir(rt);
        if (d) {
            struct dirent *de;
            while ((de = readdir(d)) != NULL) {
                if (strncmp(de->d_name, "purrallax-m", 11) == 0 && strstr(de->d_name, ".sock")) {
                    char sp[512]; snprintf(sp, sizeof(sp), "%s/%s", rt, de->d_name);
                    purr_ipc_send(sp, "quit", NULL, 0);
                }
            }
            closedir(d);
        }
        g_hash_table_remove_all(cfg->display_assignments);
    }
    bool fresh_daemon = false;
    if (!ensure_daemon(conn && conn[0] ? conn : NULL, err, err_sz, &fresh_daemon)) return false;

    char sp[256], cwd[512], pack[640], slug[160], rel[300], dst[768], ppm_rel[300] = "", bg_png[768] = "";
    sock_path_for(conn && conn[0] ? conn : NULL, sp, sizeof(sp));
    purr_sys_get_paths(NULL, 0, cwd, sizeof(cwd), NULL, 0);
    snprintf(pack, sizeof(pack), "%s/active_pack", cwd);
    g_mkdir_with_parents(pack, 0755);
    file_slug(media_path, slug, sizeof(slug));

    if (strcmp(kind, "video") == 0) {
        int max_h = cfg->downscale_1080p ? purr_max_monitor_height() : 0, vh = 0;
        bool trans = false;
        char cached_rel[300] = "", cached_dst[768] = "";
        if (max_h > 0) {
            snprintf(cached_rel, sizeof(cached_rel), "active_pack/%s_%dp_v3.mp4", slug, max_h);
            snprintf(cached_dst, sizeof(cached_dst), "%s/%s", cwd, cached_rel);
            if (g_file_test(cached_dst, G_FILE_TEST_IS_REGULAR)) {
                scopy(rel, sizeof(rel), cached_rel);
                scopy(dst, sizeof(dst), cached_dst);
                trans = true;
            }
        }
        if (!trans) {
            const char *dot = strrchr(media_path, '.');
            char sym_rel[300], sym_dst[768];
            snprintf(sym_rel, sizeof(sym_rel), "active_pack/%s%s", slug, dot ? dot : ".mp4");
            snprintf(sym_dst, sizeof(sym_dst), "%s/%s", cwd, sym_rel);
            if (g_file_test(sym_dst, G_FILE_TEST_IS_REGULAR)) {
                /* Already cached without transcoding — skip ffprobe completely! */
                scopy(rel, sizeof(rel), sym_rel);
                scopy(dst, sizeof(dst), sym_dst);
            } else {
                bool need_trans = (max_h > 0 && probe_h(media_path, &vh) && vh > max_h + 16);
                if (need_trans) {
                    scopy(rel, sizeof(rel), cached_rel);
                    scopy(dst, sizeof(dst), cached_dst);
                    char tmp[800], vf[64];
                    snprintf(tmp, sizeof(tmp), "%s.tmp.mp4", dst);
                    snprintf(vf, sizeof(vf), "scale=-2:%d", max_h);
                    char *av[] = { "ffmpeg", "-y", "-hide_banner", "-loglevel", "error", "-i", (char *)media_path,
                                   "-vf", vf, "-c:v", "libx264", "-preset", "veryfast", "-crf", "18",
                                   "-pix_fmt", "yuv420p", "-an", tmp, NULL };
                    gint rc = -1;
                    if (g_spawn_sync(NULL, av, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL,
                                     NULL, NULL, NULL, NULL, &rc, NULL) && rc == 0)
                        rename(tmp, dst);
                    else { unlink(tmp); need_trans = false; }
                }
                if (!need_trans) {
                    scopy(rel, sizeof(rel), sym_rel);
                    scopy(dst, sizeof(dst), sym_dst);
                    unlink(dst);
                    (void)symlink(media_path, dst);
                }
            }
        }
        snprintf(ppm_rel, sizeof(ppm_rel), "active_pack/%s_poster_f0.ppm", slug);
        char p_ppm[768]; snprintf(p_ppm, sizeof(p_ppm), "%s/%s", cwd, ppm_rel);
        snprintf(bg_png, sizeof(bg_png), "%s/active_pack/%s_poster_f0.png", cwd, slug);
        if (!g_file_test(p_ppm, G_FILE_TEST_IS_REGULAR)) {
            char *av[] = { "ffmpeg", "-y", "-hide_banner", "-loglevel", "error", "-i", dst, "-frames:v", "1", p_ppm, NULL };
            g_spawn_sync(NULL, av, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                         NULL, NULL, NULL, NULL, NULL, NULL);
        }
        if (!g_file_test(bg_png, G_FILE_TEST_IS_REGULAR)) {
            char *av[] = { "ffmpeg", "-y", "-hide_banner", "-loglevel", "error", "-i", dst, "-frames:v", "1", bg_png, NULL };
            g_spawn_sync(NULL, av, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                         NULL, NULL, NULL, NULL, NULL, NULL);
        }
    } else {
        snprintf(rel, sizeof(rel), "active_pack/%s.ppm", slug);
        snprintf(dst, sizeof(dst), "%s/%s", cwd, rel);
        if (!g_file_test(dst, G_FILE_TEST_IS_REGULAR)) {
            char *av[] = { "ffmpeg", "-y", "-hide_banner", "-loglevel", "error", "-i", (char *)media_path, "-frames:v", "1", dst, NULL };
            g_spawn_sync(NULL, av, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                         NULL, NULL, NULL, NULL, NULL, NULL);
        }
        snprintf(bg_png, sizeof(bg_png), "%s/active_pack/%s_bg.png", cwd, slug);
        if (!g_file_test(bg_png, G_FILE_TEST_IS_REGULAR)) {
            char *av[] = { "ffmpeg", "-y", "-hide_banner", "-loglevel", "error", "-i", (char *)media_path, "-frames:v", "1", bg_png, NULL };
            g_spawn_sync(NULL, av, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                         NULL, NULL, NULL, NULL, NULL, NULL);
        }
    }

    char b[128], fit_lo[32]; scopy(fit_lo, sizeof(fit_lo), cfg->fit);
    for (char *q = fit_lo; *q; q++) *q = (char)tolower((unsigned char)*q);
    snprintf(b, sizeof(b), "config fit %s", fit_lo); purr_ipc_send(sp, b, NULL, 0);
    if (fresh_daemon) {
        snprintf(b, sizeof(b), "config depth %d", cfg->depth); purr_ipc_send(sp, b, NULL, 0);
        snprintf(b, sizeof(b), "config speed %d", cfg->speed); purr_ipc_send(sp, b, NULL, 0);
        snprintf(b, sizeof(b), "config fps %s", g_ascii_strcasecmp(cfg->fps_cap, "Auto") == 0 ? "0" : cfg->fps_cap); purr_ipc_send(sp, b, NULL, 0);
        snprintf(b, sizeof(b), "policy fullscreen %s", cfg->pause_fullscreen ? "on" : "off"); purr_ipc_send(sp, b, NULL, 0);
        snprintf(b, sizeof(b), "policy occluded %s", cfg->pause_covered ? "on" : "off"); purr_ipc_send(sp, b, NULL, 0);
        snprintf(b, sizeof(b), "policy battery %s", cfg->pause_battery ? "on" : "off"); purr_ipc_send(sp, b, NULL, 0);
        snprintf(b, sizeof(b), "policy locked %s", cfg->pause_locked ? "on" : "off"); purr_ipc_send(sp, b, NULL, 0);
        snprintf(b, sizeof(b), "config translucent_bars %d", cfg->translucent_bars ? 1 : 0); purr_ipc_send(sp, b, NULL, 0);
        snprintf(b, sizeof(b), "config dynamic_blur %d", (cfg->translucent_bars && cfg->dynamic_blur) ? 1 : 0); purr_ipc_send(sp, b, NULL, 0);
    }

    char cmd[1024], resp[2048] = "";
    if (strcmp(kind, "video") == 0) snprintf(cmd, sizeof(cmd), "set video %s %s", rel, ppm_rel);
    else snprintf(cmd, sizeof(cmd), "set static %s", rel);
    if (!purr_ipc_send(sp, cmd, resp, sizeof(resp)) || strncmp(resp, "err", 3) == 0) {
        if (err && err_sz) scopy(err, err_sz, resp[0] ? resp : "Apply failed");
        return false;
    }
    purr_ipc_send(sp, "resume", NULL, 0);

    scopy(cfg->last_media, sizeof(cfg->last_media), media_path);
    scopy(cfg->last_depth, sizeof(cfg->last_depth), depth_path ? depth_path : "");
    scopy(cfg->last_kind, sizeof(cfg->last_kind), kind);
    if (conn && conn[0]) {
        PurrDisplayAssign *a = g_new0(PurrDisplayAssign, 1);
        scopy(a->media, sizeof(a->media), media_path);
        scopy(a->depth, sizeof(a->depth), depth_path ? depth_path : "");
        scopy(a->kind, sizeof(a->kind), kind);
        scopy(a->bg, sizeof(a->bg), bg_png);
        g_hash_table_insert(cfg->display_assignments, g_strdup(conn), a);
        purr_cfg_save(cfg);
        if (!skip_bg) purr_apply_multi_static_bg(cfg);
    } else {
        purr_cfg_save(cfg);
        if (!skip_bg && bg_png[0]) set_gnome_bg_file(cfg, bg_png);
    }
    return true;
}

bool purr_apply_item(PurrConfig *cfg, const char *media_path, const char *depth_path,
                     const char *kind, const char *target_conn, char *err, size_t err_sz) {
    return purr_apply_item_ex(cfg, media_path, depth_path, kind, target_conn, false, err, err_sz);
}

static void purr_apply_displays_only(PurrConfig *cfg) {
    if (g_hash_table_size(cfg->display_assignments) > 0 && !purr_is_kde_session() && !purr_is_x11_session()) {
        PurrDisplay ds[PURR_MAX_DISPLAYS];
        int nd = purr_displays_list(ds, PURR_MAX_DISPLAYS);
        for (int i = 0; i < nd; i++) {
            const PurrDisplayAssign *a = (const PurrDisplayAssign *)g_hash_table_lookup(cfg->display_assignments, ds[i].connector);
            if (!a || !a->media[0] || !g_file_test(a->media, G_FILE_TEST_IS_REGULAR)) continue;
            char m[1024], d[1024], k[32];
            scopy(m, sizeof(m), a->media);
            scopy(d, sizeof(d), a->depth);
            scopy(k, sizeof(k), a->kind[0] ? a->kind : (purr_is_video_ext(a->media) ? "video" : "static"));
            (void)purr_apply_item_ex(cfg, m, d, k, ds[i].connector, true, NULL, 0);
        }
        purr_apply_multi_static_bg(cfg);
    } else if (cfg->last_media[0] && g_file_test(cfg->last_media, G_FILE_TEST_IS_REGULAR)) {
        const char *k = cfg->last_kind[0] ? cfg->last_kind : (purr_is_video_ext(cfg->last_media) ? "video" : "static");
        (void)purr_apply_item_ex(cfg, cfg->last_media, cfg->last_depth, k, NULL, false, NULL, 0);
    }
}

void purr_run_restore(PurrConfig *cfg) {
    purr_apply_displays_only(cfg);
    purr_restore_widgets();
    purr_spawn_tray();
}

/* ---------------- Library ---------------- */

static void lib_order_path(char *out, size_t sz) {
    char cdir[512]; purr_sys_get_paths(cdir, sizeof(cdir), NULL, 0, NULL, 0);
    snprintf(out, sz, "%s/library_order.txt", cdir);
}

static GPtrArray *lib_order_load(void) {
    GPtrArray *ord = g_ptr_array_new_with_free_func(g_free);
    char path[640]; lib_order_path(path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (!f) return ord;
    char line[1200];
    while (fgets(line, sizeof(line), f)) {
        g_strstrip(line);
        if (line[0]) g_ptr_array_add(ord, g_strdup(line));
    }
    fclose(f);
    return ord;
}

void purr_library_promote(const char *media_path) {
    if (!media_path || !media_path[0]) return;
    GPtrArray *ord = lib_order_load();
    for (guint i = 0; i < ord->len; ) {
        if (strcmp((const char *)ord->pdata[i], media_path) == 0) g_ptr_array_remove_index(ord, i);
        else i++;
    }
    g_ptr_array_insert(ord, 0, g_strdup(media_path));
    char path[640], tmp[680]; lib_order_path(path, sizeof(path));
    char *dir = g_path_get_dirname(path); g_mkdir_with_parents(dir, 0755); g_free(dir);
    snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long)getpid());
    FILE *f = fopen(tmp, "w");
    if (f) {
        for (guint i = 0; i < ord->len && i < 500; i++)
            fprintf(f, "%s\n", (const char *)ord->pdata[i]);
        fclose(f);
        rename(tmp, path);
    }
    g_ptr_array_free(ord, TRUE);
}

static GHashTable *g_lib_rank_ht = NULL;
static gint cmp_lib_mru(gconstpointer a, gconstpointer b) {
    const PurrLibItem *ia = *(const PurrLibItem *const *)a;
    const PurrLibItem *ib = *(const PurrLibItem *const *)b;
    gpointer pa = g_lib_rank_ht ? g_hash_table_lookup(g_lib_rank_ht, ia->media) : NULL;
    gpointer pb = g_lib_rank_ht ? g_hash_table_lookup(g_lib_rank_ht, ib->media) : NULL;
    int ra = pa ? GPOINTER_TO_INT(pa) : 1000000;
    int rb = pb ? GPOINTER_TO_INT(pb) : 1000000;
    if (ra != rb) return ra - rb;
    return g_ascii_strcasecmp(ia->title, ib->title);
}

void purr_scan_library(const PurrConfig *cfg, GPtrArray *out_items) {
    g_ptr_array_set_size(out_items, 0);
    g_mkdir_with_parents(cfg->wallpaper_dir, 0755);
    char tdir[512];
    snprintf(tdir, sizeof(tdir), "%s/purrallax/thumbs", g_get_user_cache_dir());
    g_mkdir_with_parents(tdir, 0755);

    DIR *d = opendir(cfg->wallpaper_dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.' || strstr(de->d_name, "_depth.")) continue;
        char *full = g_build_filename(cfg->wallpaper_dir, de->d_name, NULL);
        if (!g_file_test(full, G_FILE_TEST_IS_REGULAR)) { g_free(full); continue; }
        bool is_v = purr_is_video_ext(full), is_i = purr_is_image_ext(full);
        if (!is_v && !is_i) { g_free(full); continue; }
        PurrLibItem *it = g_new0(PurrLibItem, 1);
        scopy(it->media, sizeof(it->media), full);
        scopy(it->id, sizeof(it->id), de->d_name);
        scopy(it->title, sizeof(it->title), de->d_name);
        char *dot = strrchr(it->title, '.'); if (dot) *dot = '\0';
        scopy(it->kind, sizeof(it->kind), is_v ? "video" : "static");
        char *hex = g_compute_checksum_for_string(G_CHECKSUM_SHA256, full, -1);
        if (is_v) snprintf(it->thumb, sizeof(it->thumb), "%s/%.16s.jpg", tdir, hex ? hex : "0000000000000000");
        else scopy(it->thumb, sizeof(it->thumb), full);
        g_free(hex);
        g_ptr_array_add(out_items, it);
        g_free(full);
    }
    closedir(d);
    /* Sort by MRU apply order (Lively Wallpaper style) */
    GPtrArray *ord = lib_order_load();
    g_lib_rank_ht = g_hash_table_new(g_str_hash, g_str_equal);
    for (guint i = 0; i < ord->len; i++)
        g_hash_table_insert(g_lib_rank_ht, ord->pdata[i], GINT_TO_POINTER((int)i + 1));
    if (out_items->len > 1) g_ptr_array_sort(out_items, cmp_lib_mru);
    g_hash_table_destroy(g_lib_rank_ht);
    g_lib_rank_ht = NULL;
    g_ptr_array_free(ord, TRUE);
}

bool purr_ensure_video_thumb(const char *media, const char *thumb_path) {
    if (g_file_test(thumb_path, G_FILE_TEST_IS_REGULAR)) return true;
    /* Seek 1s in so videos starting with a black fade-in get a real frame; fall back to frame 0. */
    char *av1[] = { "ffmpeg", "-y", "-hide_banner", "-loglevel", "error", "-ss", "1",
                    "-i", (char *)media, "-frames:v", "1", "-vf", "scale=480:-2", (char *)thumb_path, NULL };
    gint rc = -1;
    if (g_spawn_sync(NULL, av1, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                     NULL, NULL, NULL, NULL, &rc, NULL) && rc == 0 && g_file_test(thumb_path, G_FILE_TEST_IS_REGULAR))
        return true;
    char *av0[] = { "ffmpeg", "-y", "-hide_banner", "-loglevel", "error",
                    "-i", (char *)media, "-frames:v", "1", "-vf", "scale=480:-2", (char *)thumb_path, NULL };
    rc = -1;
    return g_spawn_sync(NULL, av0, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                        NULL, NULL, NULL, NULL, &rc, NULL) && rc == 0;
}

/* ---------------- HTTP & Discover ---------------- */

static size_t c_mem_cb(void *p, size_t s, size_t n, void *ud) {
    g_byte_array_append((GByteArray *)ud, (const guint8 *)p, (guint)(s * n));
    return s * n;
}
static size_t c_file_cb(void *p, size_t s, size_t n, void *ud) { return fwrite(p, s, n, (FILE *)ud); }
static bool url_ok(const char *u) { return u && (g_str_has_prefix(u, "https://") || g_str_has_prefix(u, "http://127.0.0.1")); }

typedef struct { PurrProgressFn cb; void *ud; double last_pct; } CurlProgCtx;
static int c_prog_cb(void *clientp, curl_off_t dltotal, curl_off_t dlnow, curl_off_t ultotal, curl_off_t ulnow) {
    (void)ultotal; (void)ulnow;
    CurlProgCtx *pc = (CurlProgCtx *)clientp;
    if (pc && pc->cb) {
        double pct = (dltotal > 0) ? ((double)dlnow * 100.0 / (double)dltotal) : -1.0;
        if (pct < 0 || fabs(pct - pc->last_pct) >= 0.5 || dlnow == dltotal) {
            pc->last_pct = pct;
            pc->cb((double)dlnow, (double)dltotal, pc->ud);
        }
    }
    return 0;
}

bool purr_http_get_mem(const char *url, GByteArray *out, long timeout_sec, char *err, size_t err_sz) {
    if (!url_ok(url)) { if (err && err_sz) scopy(err, err_sz, "HTTPS required"); return false; }
    CURL *c = curl_easy_init(); if (!c) return false;
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 12L);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, timeout_sec > 0 ? timeout_sec : 15L);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "Purrallax/0.6");
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, c_mem_cb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, out);
    CURLcode rc = curl_easy_perform(c);
    long code = 0; curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(c);
    if (rc != CURLE_OK || code < 200 || code >= 300) {
        if (err && err_sz) snprintf(err, err_sz, "HTTP %ld: %s", code, curl_easy_strerror(rc));
        return false;
    }
    return true;
}

bool purr_http_get_file_progress(const char *url, const char *dst, const char *sha256, long timeout_sec,
                                 PurrProgressFn progress_cb, void *progress_ud, char *err, size_t err_sz) {
    if (!url_ok(url)) { if (err && err_sz) scopy(err, err_sz, "HTTPS required"); return false; }
    if (!dst || !dst[0]) { if (err && err_sz) scopy(err, err_sz, "Invalid path"); return false; }
    char *dir = g_path_get_dirname(dst); g_mkdir_with_parents(dir, 0755); g_free(dir);
    char tmp[1088]; snprintf(tmp, sizeof(tmp), "%s.tmp.%ld.%lu", dst, (long)getpid(), (unsigned long)g_random_int());
    FILE *f = fopen(tmp, "wb"); if (!f) { if (err && err_sz) scopy(err, err_sz, "Cannot write file"); return false; }
    CURL *c = curl_easy_init(); if (!c) { fclose(f); unlink(tmp); return false; }
    CurlProgCtx pc = { progress_cb, progress_ud, -10.0 };
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_MAXREDIRS, 8L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, timeout_sec > 0 ? timeout_sec : 180L);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "Mozilla/5.0 (X11; Linux x86_64) Purrallax/0.6");
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, c_file_cb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, f);
    if (progress_cb) {
        curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, c_prog_cb);
        curl_easy_setopt(c, CURLOPT_XFERINFODATA, &pc);
    }
    CURLcode rc = curl_easy_perform(c);
    long code = 0; curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(c); fclose(f);
    if (rc != CURLE_OK || code < 200 || code >= 300) {
        unlink(tmp); if (err && err_sz) snprintf(err, err_sz, "Download %ld: %s", code, curl_easy_strerror(rc));
        return false;
    }
    if (sha256 && sha256[0]) {
        FILE *cf = fopen(tmp, "rb");
        GChecksum *cs = g_checksum_new(G_CHECKSUM_SHA256);
        guint8 buf[16384]; size_t n;
        while (cf && (n = fread(buf, 1, sizeof(buf), cf)) > 0) g_checksum_update(cs, buf, (gssize)n);
        if (cf) fclose(cf);
        bool match = (g_ascii_strcasecmp(g_checksum_get_string(cs), sha256) == 0);
        g_checksum_free(cs);
        if (!match) { unlink(tmp); if (err && err_sz) scopy(err, err_sz, "SHA-256 mismatch"); return false; }
    }
    if (rename(tmp, dst) != 0) { unlink(tmp); if (err && err_sz) scopy(err, err_sz, "Move failed"); return false; }
    return true;
}

bool purr_http_get_file(const char *url, const char *dst, const char *sha256, long timeout_sec, char *err, size_t err_sz) {
    return purr_http_get_file_progress(url, dst, sha256, timeout_sec, NULL, NULL, err, err_sz);
}

static char *url_enc(const char *s) {
    CURL *c = curl_easy_init(); if (!c) return g_strdup("");
    char *e = curl_easy_escape(c, s ? s : "", 0);
    char *o = g_strdup(e ? e : "");
    if (e) curl_free(e);
    curl_easy_cleanup(c);
    return o;
}

static void html_unesc(char *s) {
    char *r = s, *w = s;
    while (*r) {
        if (*r == '&') {
            if (!strncmp(r, "&amp;", 5)) { *w++ = '&'; r += 5; continue; }
            if (!strncmp(r, "&quot;", 6)) { *w++ = '"'; r += 6; continue; }
            if (!strncmp(r, "&#39;", 5)) { *w++ = '\''; r += 5; continue; }
        }
        *w++ = *r++;
    }
    *w = '\0';
}

static void title_to_filename(const char *title, const char *ext, char *out, size_t sz) {
    char clean[200];
    size_t j = 0;
    bool prev_space = true;
    for (size_t i = 0; title && title[i] && j + 1 < sizeof(clean); i++) {
        unsigned char c = (unsigned char)title[i];
        /* Strip filesystem-unsafe chars */
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' ||
            c == '"' || c == '<' || c == '>' || c == '|' || c < 32) {
            if (!prev_space && j + 1 < sizeof(clean)) { clean[j++] = ' '; prev_space = true; }
            continue;
        }
        if (c == ' ' || c == '\t' || c == '_') {
            if (!prev_space && j + 1 < sizeof(clean)) { clean[j++] = ' '; prev_space = true; }
            continue;
        }
        clean[j++] = (char)c;
        prev_space = false;
    }
    while (j > 0 && (clean[j - 1] == ' ' || clean[j - 1] == '.')) j--;
    clean[j] = '\0';
    if (!clean[0]) scopy(clean, sizeof(clean), "wallpaper");
    snprintf(out, sz, "%s.%s", clean, ext && ext[0] ? ext : "mp4");
}

static void disc_thumb_path(const char *id, char *out, size_t sz) {
    char dir[512], safe[128];
    snprintf(dir, sizeof(dir), "%s/purrallax/discover", g_get_user_cache_dir());
    g_mkdir_with_parents(dir, 0755);
    sanitize_str(id, safe, sizeof(safe));
    snprintf(out, sz, "%s/%s.jpg", dir, safe);
}

static void parse_mb(const char *html, bool prefer_hd, GPtrArray *out) {
    GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    const char *p = strstr(html, "class=tmb");
    if (!p) p = html;
    while ((p = strstr(p, "<a title=\"")) != NULL) {
        const char *end_a = strstr(p, "</a>");
        if (!end_a) break;
        size_t span = (size_t)(end_a - p); if (span > 4096) span = 4096;
        char blk[4097]; memcpy(blk, p, span); blk[span] = '\0';
        p = end_a + 4;
        char slug[128] = "", title[160] = "", id[32] = "";
        const char *hp = strstr(blk, "href=/");
        if (hp) {
            hp += 6; size_t j = 0;
            while (hp[j] && hp[j] != ' ' && hp[j] != '>' && hp[j] != '"' && hp[j] != '\'' && hp[j] != '/' && j + 1 < sizeof(slug))
                slug[j] = hp[j], j++;
            slug[j] = '\0';
        }
        if (!slug[0]) continue;
        const char *tp = strstr(blk, "title=\"");
        if (tp) {
            tp += 7; const char *te = strchr(tp, '"');
            if (te) {
                size_t tl = MIN((size_t)(te - tp), sizeof(title) - 1);
                memcpy(title, tp, tl); title[tl] = '\0'; html_unesc(title);
                size_t l = strlen(title);
                if (l > 15 && !g_ascii_strcasecmp(title + l - 15, " live wallpaper")) title[l - 15] = '\0';
            }
        }
        if (!title[0]) scopy(title, sizeof(title), slug);
        const char *mp = strstr(blk, "/media/");
        if (!mp) continue;
        const char *ip = mp + 7; size_t il = 0;
        while (isdigit((unsigned char)ip[il]) && il + 1 < sizeof(id)) id[il] = ip[il], il++;
        id[il] = '\0';
        if (!id[0] || g_hash_table_contains(seen, id)) continue;
        g_hash_table_insert(seen, g_strdup(id), GINT_TO_POINTER(1));
        char thumb[512] = "";
        const char *sc = blk;
        while ((sc = strstr(sc, "/i/c/")) != NULL) {
            const char *e = sc; while (*e && *e != ' ' && *e != '>' && *e != '"' && *e != '\'') e++;
            size_t len = (size_t)(e - sc);
            if (len > 4 && len < 400 && !strncmp(e - 4, ".jpg", 4)) {
                snprintf(thumb, sizeof(thumb), "https://motionbgs.com%.*s", (int)len, sc);
                if (strstr(thumb, "546x308")) break;
            }
            sc = e;
        }
        PurrDiscoverItem *it = g_new0(PurrDiscoverItem, 1);
        snprintf(it->id, sizeof(it->id), "mb-%s", id);
        scopy(it->title, sizeof(it->title), title);
        snprintf(it->meta, sizeof(it->meta), "MotionBGs · %s MP4", prefer_hd ? "1080p" : "4K");
        snprintf(it->desc, sizeof(it->desc), "Animated MP4 wallpaper from MotionBGs.\nQuality: %s · Preview: 960×540 stream",
                 prefer_hd ? "1920×1080 (1080p)" : "3840×2160 (4K)");
        snprintf(it->source_page, sizeof(it->source_page), "https://motionbgs.com/%s", slug);
        scopy(it->thumb_url, sizeof(it->thumb_url), thumb);
        disc_thumb_path(it->id, it->thumb_path, sizeof(it->thumb_path));
        snprintf(it->download_url, sizeof(it->download_url), "https://motionbgs.com/dl/%s/%s", prefer_hd ? "hd" : "4k", id);
        snprintf(it->fallback_url, sizeof(it->fallback_url), "https://motionbgs.com/dl/%s/%s", prefer_hd ? "4k" : "hd", id);
        snprintf(it->preview_video_url, sizeof(it->preview_video_url), "https://motionbgs.com/media/%s/%s.960x540.mp4", id, slug);
        title_to_filename(title, "mp4", it->filename, sizeof(it->filename));
        it->is_video = true;
        g_ptr_array_add(out, it);
    }
    g_hash_table_destroy(seen);
}

void purr_fetch_discover(const PurrConfig *cfg, int source, const char *query, int page, GPtrArray *out_items, char *err, size_t err_sz) {
    GByteArray *buf = g_byte_array_new();
    char url[1024], *enc = url_enc(query);
    if (source == 0) { /* Wallhaven */
        if (query && query[0]) snprintf(url, sizeof(url), "https://wallhaven.cc/api/v1/search?q=%s&purity=100&sorting=relevance&page=%d", enc, page);
        else snprintf(url, sizeof(url), "https://wallhaven.cc/api/v1/search?purity=100&sorting=toplist&page=%d", page);
        if (purr_http_get_mem(url, buf, 15, err, err_sz) && buf->len > 0) {
            JsonParser *p = json_parser_new();
            if (json_parser_load_from_data(p, (const char *)buf->data, (gssize)buf->len, NULL)) {
                JsonObject *ro = json_node_get_object(json_parser_get_root(p));
                JsonArray *arr = ro && json_object_has_member(ro, "data") ? json_object_get_array_member(ro, "data") : NULL;
                for (guint i = 0; arr && i < json_array_get_length(arr); i++) {
                    JsonObject *wo = json_array_get_object_element(arr, i);
                    const char *id = wo ? jstr(wo, "id") : NULL, *path = wo ? jstr(wo, "path") : NULL;
                    if (!id || !path) continue;
                    PurrDiscoverItem *it = g_new0(PurrDiscoverItem, 1);
                    snprintf(it->id, sizeof(it->id), "wh-%s", id);
                    snprintf(it->title, sizeof(it->title), "Wallhaven %s", id);
                    const char *res = jstr(wo, "resolution") ? jstr(wo, "resolution") : "";
                    const char *cat = jstr(wo, "category") ? jstr(wo, "category") : "general";
                    const char *rat = jstr(wo, "ratio") ? jstr(wo, "ratio") : "";
                    double mb = (double)jint(wo, "file_size", 0) / (1024.0 * 1024.0);
                    gint64 views = jint(wo, "views", 0), favs = jint(wo, "favorites", 0);
                    char cat_cap[32]; scopy(cat_cap, sizeof(cat_cap), cat);
                    if (cat_cap[0]) cat_cap[0] = (char)toupper((unsigned char)cat_cap[0]);
                    snprintf(it->meta, sizeof(it->meta), "Wallhaven · %s", res[0] ? res : "Image");
                    snprintf(it->desc, sizeof(it->desc), "%s · %s%s%s · %.1f MB\n%lld views · %lld favorites",
                             cat_cap, res[0] ? res : "Image",
                             rat[0] ? " (" : "", rat[0] ? rat : "",
                             mb, (long long)views, (long long)favs);
                    if (rat[0]) {
                        char dbuf[256];
                        snprintf(dbuf, sizeof(dbuf), "%s · %s (%s) · %.1f MB\n%lld views · %lld favorites",
                                 cat_cap, res[0] ? res : "Image", rat, mb, (long long)views, (long long)favs);
                        scopy(it->desc, sizeof(it->desc), dbuf);
                    }
                    scopy(it->download_url, sizeof(it->download_url), path);
                    if (jstr(wo, "url")) scopy(it->source_page, sizeof(it->source_page), jstr(wo, "url"));
                    if (json_object_has_member(wo, "thumbs")) {
                        JsonObject *th = json_object_get_object_member(wo, "thumbs");
                        if (th && jstr(th, "large")) scopy(it->thumb_url, sizeof(it->thumb_url), jstr(th, "large"));
                    }
                    disc_thumb_path(it->id, it->thumb_path, sizeof(it->thumb_path));
                    const char *ext = g_str_has_suffix(path, ".png") ? "png" : (g_str_has_suffix(path, ".webp") ? "webp" : "jpg");
                    title_to_filename(it->title, ext, it->filename, sizeof(it->filename));
                    g_ptr_array_add(out_items, it);
                }
            }
            g_object_unref(p);
        }
    } else if (source == 1) { /* MotionBGs */
        if (query && query[0]) snprintf(url, sizeof(url), "https://motionbgs.com/search?q=%s", enc);
        else if (page <= 1) scopy(url, sizeof(url), "https://motionbgs.com/4k/");
        else snprintf(url, sizeof(url), "https://motionbgs.com/4k/%d/", page);
        if (purr_http_get_mem(url, buf, 20, err, err_sz) && buf->len > 0) {
            g_byte_array_append(buf, (const guint8 *)"", 1);
            parse_mb((const char *)buf->data, cfg->downscale_1080p, out_items);
        }
    } else { /* Purrallax Community */
        if (purr_http_get_mem(cfg->community_url, buf, 15, err, err_sz) && buf->len > 0) {
            JsonParser *p = json_parser_new();
            if (json_parser_load_from_data(p, (const char *)buf->data, (gssize)buf->len, NULL)) {
                JsonNode *root = json_parser_get_root(p);
                JsonArray *arr = NULL;
                if (root && JSON_NODE_HOLDS_OBJECT(root)) {
                    JsonObject *ro = json_node_get_object(root);
                    arr = json_object_has_member(ro, "items") ? json_object_get_array_member(ro, "items")
                        : (json_object_has_member(ro, "wallpapers") ? json_object_get_array_member(ro, "wallpapers") : NULL);
                } else if (root && JSON_NODE_HOLDS_ARRAY(root)) arr = json_node_get_array(root);
                for (guint i = 0; arr && i < json_array_get_length(arr); i++) {
                    JsonObject *wo = json_array_get_object_element(arr, i);
                    if (!wo || !jstr(wo, "title") || !jstr(wo, "media_url")) continue;
                    PurrDiscoverItem *it = g_new0(PurrDiscoverItem, 1);
                    snprintf(it->id, sizeof(it->id), "pr-%s", jstr(wo, "id") ? jstr(wo, "id") : "item");
                    scopy(it->title, sizeof(it->title), jstr(wo, "title"));
                    const char *au = jstr(wo, "author") ? jstr(wo, "author") : "rezhox";
                    scopy(it->author, sizeof(it->author), au);
                    const char *kd = jstr(wo, "kind") ? jstr(wo, "kind") : "video";
                    char kd_cap[24];
                    scopy(kd_cap, sizeof(kd_cap), kd);
                    if (kd_cap[0]) kd_cap[0] = (char)toupper((unsigned char)kd_cap[0]);
                    int w_px = (int)jint(wo, "width", 0), h_px = (int)jint(wo, "height", 0);
                    int fps_v = (int)jint(wo, "fps", 0);
                    char res_buf[32] = "";
                    if (w_px >= 3840 || h_px >= 2160) scopy(res_buf, sizeof(res_buf), "4K");
                    else if (w_px > 0 && h_px > 0) snprintf(res_buf, sizeof(res_buf), "%dx%d", w_px, h_px);
                    if (res_buf[0] && fps_v > 0)
                        snprintf(it->meta, sizeof(it->meta), "@%s · %s · %s · %d fps", au, kd_cap, res_buf, fps_v);
                    else if (res_buf[0])
                        snprintf(it->meta, sizeof(it->meta), "@%s · %s · %s", au, kd_cap, res_buf);
                    else
                        snprintf(it->meta, sizeof(it->meta), "@%s · %s", au, kd_cap);
                    it->upvotes = (int)jint(wo, "upvotes", 0);
                    scopy(it->download_url, sizeof(it->download_url), jstr(wo, "media_url"));
                    if (purr_is_video_ext(jstr(wo, "media_filename") ? jstr(wo, "media_filename") : jstr(wo, "media_url")))
                        scopy(it->preview_video_url, sizeof(it->preview_video_url), jstr(wo, "media_url"));
                    if (jstr(wo, "thumb_url")) scopy(it->thumb_url, sizeof(it->thumb_url), jstr(wo, "thumb_url"));
                    else if (jstr(wo, "thumbnail_url")) scopy(it->thumb_url, sizeof(it->thumb_url), jstr(wo, "thumbnail_url"));
                    else if (jstr(wo, "preview_url")) scopy(it->thumb_url, sizeof(it->thumb_url), jstr(wo, "preview_url"));
                    if (jstr(wo, "media_filename")) scopy(it->filename, sizeof(it->filename), jstr(wo, "media_filename"));
                    else snprintf(it->filename, sizeof(it->filename), "%s.mp4", it->id);
                    if (jstr(wo, "media_sha256")) scopy(it->sha256, sizeof(it->sha256), jstr(wo, "media_sha256"));
                    else if (jstr(wo, "sha256")) scopy(it->sha256, sizeof(it->sha256), jstr(wo, "sha256"));
                    disc_thumb_path(it->id, it->thumb_path, sizeof(it->thumb_path));
                    it->is_video = purr_is_video_ext(it->filename);
                    g_ptr_array_add(out_items, it);
                }
            }
            g_object_unref(p);
        }
    }
    g_free(enc);
    g_byte_array_free(buf, TRUE);
}

/* ---------------- Widgets ---------------- */

static void w_conf_path(char *out, size_t sz) {
    char cdir[512]; purr_sys_get_paths(cdir, sizeof(cdir), NULL, 0, NULL, 0);
    snprintf(out, sz, "%s/widgets.conf", cdir);
}
static void w_user_dir(char *out, size_t sz) {
    const char *xdg_data = g_getenv("XDG_DATA_HOME");
    if (xdg_data && xdg_data[0]) snprintf(out, sz, "%s/purrallax/widgets/skins", xdg_data);
    else snprintf(out, sz, "%s/.local/share/purrallax/widgets/skins", g_get_home_dir());
    g_mkdir_with_parents(out, 0755);
}
static void w_preview_path(const char *wid, char *out, size_t sz) {
    char dir[512]; snprintf(dir, sizeof(dir), "%s/purrallax/widget_previews", g_get_user_cache_dir());
    g_mkdir_with_parents(dir, 0755);
    snprintf(out, sz, "%s/%s.png", dir, wid);
}

static void parse_ini_meta(const char *path, PurrWidgetRow *r) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[512], sec[128] = "";
    int meters = 0;
    while (fgets(line, sizeof(line), f)) {
        g_strstrip(line);
        if (!line[0] || line[0] == ';') continue;
        if (line[0] == '[') {
            char *e = strchr(line, ']');
            if (e) {
                *e = '\0';
                scopy(sec, sizeof(sec), line + 1);
                if (g_ascii_strcasecmp(sec, "Metadata") != 0 &&
                    g_ascii_strcasecmp(sec, "Rainmeter") != 0 &&
                    g_ascii_strcasecmp(sec, "Variables") != 0 &&
                    !g_str_has_prefix(sec, "Measure") &&
                    !g_str_has_prefix(sec, "measure")) {
                    meters++;
                }
            }
            continue;
        }
        if (g_ascii_strcasecmp(sec, "Metadata") == 0) {
            char *eq = strchr(line, '=');
            if (!eq) continue;
            *eq = '\0';
            char *k = g_strstrip(line), *v = g_strstrip(eq + 1);
            if (g_ascii_strcasecmp(k, "Name") == 0 && v[0]) scopy(r->title, sizeof(r->title), v);
            else if (g_ascii_strcasecmp(k, "Author") == 0 && v[0]) scopy(r->author, sizeof(r->author), v);
            else if (g_ascii_strcasecmp(k, "Information") == 0 && v[0]) scopy(r->desc, sizeof(r->desc), v);
            else if (g_ascii_strcasecmp(k, "Version") == 0 && v[0]) scopy(r->version, sizeof(r->version), v);
        }
    }
    fclose(f);
    r->meter_count = meters;
}

static gint cmp_widget_row(gconstpointer a, gconstpointer b) {
    const PurrWidgetRow *ra = *(const PurrWidgetRow *const *)a;
    const PurrWidgetRow *rb = *(const PurrWidgetRow *const *)b;
    bool pa = g_ascii_strcasecmp(ra->group, "Purrallax") == 0;
    bool pb = g_ascii_strcasecmp(rb->group, "Purrallax") == 0;
    if (pa != pb) return pa ? -1 : 1;
    int g = g_ascii_strcasecmp(ra->group, rb->group);
    if (g != 0) return g;
    return g_ascii_strcasecmp(ra->title, rb->title);
}

static bool ini_has_any_meter(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    char buf[8192];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    if (n >= 2 && (unsigned char)buf[0] == 0xFF && (unsigned char)buf[1] == 0xFE) {
        gsize br = 0, bw = 0;
        gchar *u8 = g_convert(buf + 2, (gssize)(n - 2), "UTF-8", "UTF-16LE", &br, &bw, NULL);
        if (u8) {
            bool has = (strcasestr(u8, "Meter=") != NULL || strcasestr(u8, "Meter =") != NULL ||
                        strcasestr(u8, "@include") != NULL);
            g_free(u8);
            return has;
        }
    }
    return (strcasestr(buf, "Meter=") != NULL || strcasestr(buf, "Meter =") != NULL ||
            strcasestr(buf, "@include") != NULL);
}

static void add_skin_row(GPtrArray *out, GHashTable *saved, const char *full,
                         const char *pbn, const char *group_name, bool is_user,
                         const char *title_override, const char *author_override) {
    char *bn = g_path_get_basename(full), *dot = strrchr(bn, '.'); if (dot && dot > bn) *dot = '\0';
    char raw[256], wid[160]; snprintf(raw, sizeof(raw), "%s_%s", pbn, bn);
    size_t j = 0; for (size_t i = 0; raw[i] && j + 1 < sizeof(wid); i++) wid[j++] = isalnum((unsigned char)raw[i]) ? (char)tolower(raw[i]) : '_';
    wid[j] = '\0';
    bool dup = false;
    for (guint k = 0; k < out->len; k++) if (!strcmp(((PurrWidgetRow *)out->pdata[k])->wid, wid)) { dup = true; break; }
    if (!dup) {
        PurrWidgetRow *r = g_new0(PurrWidgetRow, 1);
        scopy(r->wid, sizeof(r->wid), wid);
        scopy(r->title, sizeof(r->title), (title_override && title_override[0]) ? title_override : bn);
        scopy(r->group, sizeof(r->group), group_name);
        PurrWidgetRow *sv = (PurrWidgetRow *)g_hash_table_lookup(saved, wid);
        if (sv) {
            r->enabled = sv->enabled; r->x = sv->x; r->y = sv->y; scopy(r->anchor, sizeof(r->anchor), sv->anchor);
            r->monitor = sv->monitor; r->opacity_pct = sv->opacity_pct; r->scale_pct = sv->scale_pct;
            r->scale_x_pct = sv->scale_x_pct; r->scale_y_pct = sv->scale_y_pct;
            r->click_through = sv->click_through; r->pause_fullscreen = sv->pause_fullscreen; r->refresh_ms = sv->refresh_ms;
        } else {
            r->x = 42; r->y = 64; scopy(r->anchor, sizeof(r->anchor), "top_left");
            r->monitor = -1; r->opacity_pct = 95; r->scale_pct = r->scale_x_pct = r->scale_y_pct = 100;
            r->click_through = r->pause_fullscreen = true;
        }
        scopy(r->skin_path, sizeof(r->skin_path), full);
        parse_ini_meta(full, r);
        if (author_override && author_override[0]) scopy(r->author, sizeof(r->author), author_override);
        else if (!r->author[0]) scopy(r->author, sizeof(r->author), r->group);
        w_preview_path(r->wid, r->preview_path, sizeof(r->preview_path));
        r->is_user = is_user;
        g_ptr_array_add(out, r);
    }
    g_free(bn);
}

static bool try_add_rmskin_manager(GPtrArray *out, GHashTable *saved, const char *pack_dir) {
    char rmskin[1024]; snprintf(rmskin, sizeof(rmskin), "%s/RMSKIN.ini", pack_dir);
    if (!g_file_test(rmskin, G_FILE_TEST_IS_REGULAR)) return false;
    GKeyFile *kf = g_key_file_new();
    bool ok = g_key_file_load_from_file(kf, rmskin, G_KEY_FILE_NONE, NULL);
    if (!ok) { g_key_file_free(kf); return false; }
    gchar *load = g_key_file_get_string(kf, "rmskin", "Load", NULL);
    gchar *ltype = g_key_file_get_string(kf, "rmskin", "LoadType", NULL);
    gchar *name = g_key_file_get_string(kf, "rmskin", "Name", NULL);
    gchar *author = g_key_file_get_string(kf, "rmskin", "Author", NULL);
    char entry[1024] = "";
    if (load && load[0]) {
        for (char *p = load; *p; p++) if (*p == '\\') *p = '/';
        if (!ltype || g_ascii_strcasecmp(ltype, "Skin") == 0) {
            snprintf(entry, sizeof(entry), "%s/Skins/%s", pack_dir, load);
            if (!g_file_test(entry, G_FILE_TEST_IS_REGULAR)) {
                snprintf(entry, sizeof(entry), "%s/%s", pack_dir, load);
                if (!g_file_test(entry, G_FILE_TEST_IS_REGULAR)) entry[0] = '\0';
            }
        }
    }
    /* For LoadType=Layout packs (e.g. Conky Vision, Enmon, Robik), prefer a single
     * Settings/Settings.ini manager card when shipped so one toggle controls the suite! */
    if (!entry[0]) {
        char cand[1024];
        snprintf(cand, sizeof(cand), "%s/Settings/Settings.ini", pack_dir);
        if (g_file_test(cand, G_FILE_TEST_IS_REGULAR)) scopy(entry, sizeof(entry), cand);
        else {
            snprintf(cand, sizeof(cand), "%s/Skins/%s/Settings/Settings.ini", pack_dir, (name && name[0]) ? name : "");
            if (g_file_test(cand, G_FILE_TEST_IS_REGULAR)) scopy(entry, sizeof(entry), cand);
        }
    }
    bool added = false;
    if (entry[0]) {
        char *bn = g_path_get_basename(pack_dir);
        add_skin_row(out, saved, entry, (name && name[0]) ? name : bn, "Imported", true, name, author);
        g_free(bn);
        added = true;
    }
    g_free(ltype); g_free(load); g_free(name); g_free(author); g_key_file_free(kf);
    return added;
}

static bool is_conky_widget_file(const char *path, const char *name) {
    if (g_str_has_suffix(name, ".conkyrc") || g_str_has_suffix(name, ".conky") ||
        g_ascii_strcasecmp(name, "conkyrc") == 0 || g_ascii_strcasecmp(name, ".conkyrc") == 0)
        return true;
    if (!g_str_has_suffix(name, ".conf")) return false;
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    char head[4096];
    size_t n = fread(head, 1, sizeof(head) - 1, f);
    fclose(f);
    head[n] = '\0';
    return (strcasestr(head, "conky.config") != NULL || strcasestr(head, "conky.text") != NULL ||
            strstr(head, "\nTEXT\n") != NULL || strstr(head, "\nTEXT\r\n") != NULL);
}

static void scan_skins(GPtrArray *out, GHashTable *saved, const char *dir, bool is_user, int depth) {
    if (depth > 5 || !g_file_test(dir, G_FILE_TEST_IS_DIR)) return;
    /* Exact Rainmeter UX: when a pack folder provides RMSKIN.ini with Load=<manager.ini>,
     * show its single manager/entry skin instead of flooding the grid with internal helper .inis! */
    if (is_user && depth > 0 && try_add_rmskin_manager(out, saved, dir)) return;
    DIR *d = opendir(dir); if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        char *full = g_build_filename(dir, de->d_name, NULL);
        if (g_file_test(full, G_FILE_TEST_IS_DIR)) {
            if (de->d_name[0] != '.' &&
                g_ascii_strcasecmp(de->d_name, "@Resources") != 0 &&
                g_ascii_strcasecmp(de->d_name, "Addons") != 0 &&
                g_ascii_strcasecmp(de->d_name, "Layouts") != 0 &&
                g_ascii_strcasecmp(de->d_name, "Filler") != 0 &&
                g_ascii_strcasecmp(de->d_name, "Extra") != 0 &&
                g_ascii_strcasecmp(de->d_name, "Position Help") != 0 &&
                g_ascii_strcasecmp(de->d_name, "X,Y Position Help") != 0)
                scan_skins(out, saved, full, is_user, depth + 1);
        } else if (is_conky_widget_file(full, de->d_name)) {
            char *par = g_path_get_dirname(full), *pbn = g_path_get_basename(par);
            add_skin_row(out, saved, full, pbn, "Conky", is_user, NULL, "Conky");
            g_free(par); g_free(pbn);
        } else if (de->d_name[0] != '.' &&
                   (g_str_has_suffix(de->d_name, ".ini") || g_str_has_suffix(de->d_name, ".INI")) &&
                   g_ascii_strcasecmp(de->d_name, "RMSKIN.ini") != 0 &&
                   g_ascii_strcasecmp(de->d_name, "variables.ini") != 0 &&
                   ini_has_any_meter(full)) {
            char *par = g_path_get_dirname(full), *pbn = g_path_get_basename(par);
            char *gp = g_path_get_dirname(par), *gpbn = g_path_get_basename(gp);
            const char *grp = (gpbn && strcmp(gpbn, "skins") != 0) ? gpbn : pbn;
            add_skin_row(out, saved, full, pbn, grp, is_user, NULL, NULL);
            g_free(par); g_free(pbn); g_free(gp); g_free(gpbn);
        }
        g_free(full);
    }
    closedir(d);
}

void purr_widgets_load(GPtrArray *out_rows, bool *out_edit_mode) {
    GHashTable *saved = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    if (out_edit_mode) *out_edit_mode = false;
    char path[640]; w_conf_path(path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (f) {
        char line[2048];
        while (fgets(line, sizeof(line), f)) {
            g_strstrip(line);
            if (!line[0] || line[0] == '#') continue;
            if (g_str_has_prefix(line, "@edit ")) { if (out_edit_mode) *out_edit_mode = (line[6] == '1'); continue; }
            char **p = g_strsplit(line, "\t", -1); int n = (int)g_strv_length(p);
            if (n >= 12) {
                PurrWidgetRow *r = g_new0(PurrWidgetRow, 1);
                scopy(r->wid, sizeof(r->wid), p[0]); r->enabled = (p[1][0] == '1');
                r->x = atoi(p[2]); r->y = atoi(p[3]); scopy(r->anchor, sizeof(r->anchor), p[4][0] ? p[4] : "top_left");
                r->monitor = atoi(p[5]); r->opacity_pct = CLAMP(atoi(p[6]), 10, 100);
                r->scale_pct = CLAMP(atoi(p[7]), 50, 400);
                r->scale_x_pct = (n >= 13 && p[12][0]) ? CLAMP(atoi(p[12]), 50, 400) : r->scale_pct;
                r->scale_y_pct = (n >= 14 && p[13][0]) ? CLAMP(atoi(p[13]), 50, 400) : r->scale_pct;
                r->click_through = (p[8][0] == '1'); r->pause_fullscreen = (p[9][0] == '1');
                r->refresh_ms = atoi(p[10]); scopy(r->skin_path, sizeof(r->skin_path), p[11]);
                g_hash_table_insert(saved, g_strdup(r->wid), r);
            }
            g_strfreev(p);
        }
        fclose(f);
    }
    g_ptr_array_set_size(out_rows, 0);
    if (g_file_test("/usr/share/purrallax/widgets/skins", G_FILE_TEST_IS_DIR))
        scan_skins(out_rows, saved, "/usr/share/purrallax/widgets/skins", false, 0);
    else if (g_file_test("widgets/skins", G_FILE_TEST_IS_DIR))
        scan_skins(out_rows, saved, "widgets/skins", false, 0);
    char ud[640]; w_user_dir(ud, sizeof(ud));
    scan_skins(out_rows, saved, ud, true, 0);
    g_ptr_array_sort(out_rows, cmp_widget_row);
    g_hash_table_destroy(saved);
}

void purr_widgets_save(GPtrArray *rows, bool edit_mode) {
    char path[640], tmp[680]; w_conf_path(path, sizeof(path));
    char *dir = g_path_get_dirname(path); g_mkdir_with_parents(dir, 0755); g_free(dir);
    snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long)getpid());
    FILE *f = fopen(tmp, "w"); if (!f) return;
    fprintf(f, "# Purrallax widgets config (tab-separated)\n@edit %d\n", edit_mode ? 1 : 0);
    for (guint i = 0; i < rows->len; i++) {
        const PurrWidgetRow *w = (const PurrWidgetRow *)rows->pdata[i];
        fprintf(f, "%s\t%d\t%d\t%d\t%s\t%d\t%d\t%d\t%d\t%d\t%d\t%s\t%d\t%d\n",
                w->wid, w->enabled ? 1 : 0, w->x, w->y, w->anchor, w->monitor,
                w->opacity_pct, w->scale_pct, w->click_through ? 1 : 0,
                w->pause_fullscreen ? 1 : 0, w->refresh_ms, w->skin_path,
                w->scale_x_pct, w->scale_y_pct);
    }
    fclose(f);
    rename(tmp, path);
}

void purr_widgets_send_edit(bool edit_mode) {
    const char *xdg = g_getenv("XDG_RUNTIME_DIR");
    char ws[256]; snprintf(ws, sizeof(ws), "%s/purrallax-widgets.sock", (xdg && xdg[0]) ? xdg : "/tmp");
    purr_ipc_send(ws, edit_mode ? "edit on" : "edit off", NULL, 0);
}

void purr_widgets_sync_daemon(GPtrArray *rows, bool edit_mode) {
    bool any = false;
    for (guint i = 0; i < rows->len; i++) if (((PurrWidgetRow *)rows->pdata[i])->enabled) { any = true; break; }
    const char *xdg = g_getenv("XDG_RUNTIME_DIR");
    char ws[256], resp[256];
    snprintf(ws, sizeof(ws), "%s/purrallax-widgets.sock", (xdg && xdg[0]) ? xdg : "/tmp");
    if (!any) { purr_ipc_send(ws, "quit", NULL, 0); return; }
    if (purr_ipc_send(ws, "status", resp, sizeof(resp))) {
        purr_ipc_send(ws, "reload", NULL, 0);
        purr_ipc_send(ws, edit_mode ? "edit on" : "edit off", NULL, 0);
        return;
    }
    char bdir[512], wbin[640]; purr_sys_get_paths(NULL, 0, NULL, 0, bdir, sizeof(bdir));
    snprintf(wbin, sizeof(wbin), "%s/purrallax-widgets", bdir);
    if (access(wbin, X_OK) == 0) {
        char *av[] = { wbin, NULL };
        g_spawn_async(NULL, av, NULL, G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, NULL, NULL);
    }
}

bool purr_widgets_render_preview(const char *ini_path, const char *png_out) {
    char bdir[512], wbin[640]; purr_sys_get_paths(NULL, 0, NULL, 0, bdir, sizeof(bdir));
    snprintf(wbin, sizeof(wbin), "%s/purrallax-widgets", bdir);
    struct stat st_out, st_ini, st_bin;
    if (stat(png_out, &st_out) == 0 && st_out.st_size > 0) {
        bool fresh = true;
        if (ini_path && stat(ini_path, &st_ini) == 0 && st_ini.st_mtime > st_out.st_mtime) fresh = false;
        if (stat(wbin, &st_bin) == 0 && st_bin.st_mtime > st_out.st_mtime) fresh = false;
        if (fresh) return true;
    }
    if (access(wbin, X_OK) != 0) return false;
    char *av[] = { wbin, "--preview", (char *)ini_path, (char *)png_out, "420", "220", NULL };
    gint rc = -1;
    return g_spawn_sync(NULL, av, NULL, G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                        NULL, NULL, NULL, NULL, &rc, NULL) && rc == 0;
}

bool purr_widgets_import_rmskin(const char *rmskin_path) {
    if (!rmskin_path || !rmskin_path[0]) return false;
    char ud[640], tmp[640]; w_user_dir(ud, sizeof(ud));
    char *bn = g_path_get_basename(rmskin_path);
    if (is_conky_widget_file(rmskin_path, bn ? bn : "")) {
        char cdir[700], dst[1024];
        snprintf(cdir, sizeof(cdir), "%s/Conky", ud);
        g_mkdir_with_parents(cdir, 0755);
        snprintf(dst, sizeof(dst), "%s/%s", cdir, bn ? bn : "conky.conf");
        g_free(bn);
        gchar *data = NULL; gsize len = 0;
        if (!g_file_get_contents(rmskin_path, &data, &len, NULL)) return false;
        bool ok = g_file_set_contents(dst, data, (gssize)len, NULL);
        g_free(data);
        return ok;
    }
    g_free(bn);
    snprintf(tmp, sizeof(tmp), "%s/.rmskin_%ld", ud, (long)getpid());
    g_mkdir_with_parents(tmp, 0755);
    char *av[] = { "unzip", "-o", "-q", (char *)rmskin_path, "-d", tmp, NULL };
    gint rc = -1;
    bool ok = g_spawn_sync(NULL, av, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                           NULL, NULL, NULL, NULL, &rc, NULL) && rc == 0;
    if (ok) {
        char *sub = g_build_filename(tmp, "Skins", NULL);
        char *tsub = g_build_filename(tmp, "Template", "Skins", NULL);
        const char *src = g_file_test(sub, G_FILE_TEST_IS_DIR) ? sub
                        : (g_file_test(tsub, G_FILE_TEST_IS_DIR) ? tsub : tmp);
        /* Remember the top-level pack folder name so we preserve RMSKIN.ini & Layouts/ inside it! */
        char pack_name[160] = "";
        if (src != tmp) {
            DIR *sd = opendir(src);
            if (sd) {
                struct dirent *sde;
                while ((sde = readdir(sd)) != NULL) {
                    if (sde->d_name[0] == '.') continue;
                    char *cand = g_build_filename(src, sde->d_name, NULL);
                    if (g_file_test(cand, G_FILE_TEST_IS_DIR)) { scopy(pack_name, sizeof(pack_name), sde->d_name); g_free(cand); break; }
                    g_free(cand);
                }
                closedir(sd);
            }
        }
        char src_dot[768];
        snprintf(src_dot, sizeof(src_dot), "%s/.", src);
        char *cp[] = { "cp", "-rn", src_dot, ud, NULL };
        gint cprc = -1;
        ok = g_spawn_sync(NULL, cp, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                          NULL, NULL, NULL, NULL, &cprc, NULL) && cprc == 0;
        if (ok && pack_name[0]) {
            char rms_src[768], rms_dst[768], lay_src[768], lay_dst[768];
            snprintf(rms_src, sizeof(rms_src), "%s/RMSKIN.ini", tmp);
            snprintf(rms_dst, sizeof(rms_dst), "%s/%s/RMSKIN.ini", ud, pack_name);
            if (g_file_test(rms_src, G_FILE_TEST_IS_REGULAR)) {
                gchar *rd = NULL; gsize rl = 0;
                if (g_file_get_contents(rms_src, &rd, &rl, NULL)) { g_file_set_contents(rms_dst, rd, (gssize)rl, NULL); g_free(rd); }
            }
            snprintf(lay_src, sizeof(lay_src), "%s/Layouts", tmp);
            snprintf(lay_dst, sizeof(lay_dst), "%s/%s/Layouts", ud, pack_name);
            if (g_file_test(lay_src, G_FILE_TEST_IS_DIR)) {
                char *cpl[] = { "cp", "-rn", lay_src, lay_dst, NULL };
                g_spawn_sync(NULL, cpl, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                             NULL, NULL, NULL, NULL, NULL, NULL);
            }
        }
        g_free(sub);
        g_free(tsub);
    }
    char *rm[] = { "rm", "-rf", tmp, NULL };
    g_spawn_sync(NULL, rm, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL);
    return ok;
}

void purr_widgets_fetch_comm(GPtrArray *out_items, char *err, size_t err_sz) {
    const char *env = g_getenv("PURR_COMMUNITY_WIDGETS_URL");
    const char *url = (env && env[0]) ? env : DEFAULT_WIDGETS_URL;
    GByteArray *buf = g_byte_array_new();
    if (purr_http_get_mem(url, buf, 15, err, err_sz) && buf->len > 0) {
        JsonParser *p = json_parser_new();
        if (json_parser_load_from_data(p, (const char *)buf->data, (gssize)buf->len, NULL)) {
            JsonNode *root = json_parser_get_root(p);
            JsonArray *arr = NULL;
            if (root && JSON_NODE_HOLDS_OBJECT(root)) {
                JsonObject *ro = json_node_get_object(root);
                arr = json_object_has_member(ro, "widgets") ? json_object_get_array_member(ro, "widgets")
                    : (json_object_has_member(ro, "items") ? json_object_get_array_member(ro, "items") : NULL);
            } else if (root && JSON_NODE_HOLDS_ARRAY(root)) arr = json_node_get_array(root);
            g_ptr_array_set_size(out_items, 0);
            for (guint i = 0; arr && i < json_array_get_length(arr); i++) {
                JsonObject *wo = json_array_get_object_element(arr, i);
                const char *title = wo ? (jstr(wo, "title") ? jstr(wo, "title") : jstr(wo, "name")) : NULL;
                if (!wo || !jstr(wo, "id") || !title) continue;
                PurrCommWidget *cw = g_new0(PurrCommWidget, 1);
                scopy(cw->id, sizeof(cw->id), jstr(wo, "id"));
                scopy(cw->title, sizeof(cw->title), title);
                scopy(cw->author, sizeof(cw->author), jstr(wo, "author") ? jstr(wo, "author") : "Purrallax");
                scopy(cw->license, sizeof(cw->license), jstr(wo, "license") ? jstr(wo, "license") : "MIT");
                scopy(cw->desc, sizeof(cw->desc), jstr(wo, "description") ? jstr(wo, "description") : "");
                scopy(cw->pack, sizeof(cw->pack), jstr(wo, "pack") ? jstr(wo, "pack") : "Purrallax");
                cw->meter_count = (int)jint(wo, "meters", 0);
                cw->size_bytes = (long)(json_object_has_member(wo, "size_bytes") ? jint(wo, "size_bytes", 0) : jint(wo, "size", 0));
                scopy(cw->preview_url, sizeof(cw->preview_url), jstr(wo, "preview_url") ? jstr(wo, "preview_url") : "");
                snprintf(cw->preview_path, sizeof(cw->preview_path), "%s/purrallax/widget_previews/comm_%s.png", g_get_user_cache_dir(), cw->id);
                scopy(cw->download_url, sizeof(cw->download_url), jstr(wo, "download_url"));
                scopy(cw->sha256, sizeof(cw->sha256), jstr(wo, "sha256"));
                g_ptr_array_add(out_items, cw);
            }
        }
        g_object_unref(p);
    }
    g_byte_array_free(buf, TRUE);
}

bool purr_widgets_install_comm(const PurrCommWidget *cw, char *err, size_t err_sz) {
    char dst[640];
    snprintf(dst, sizeof(dst), "%s/purrallax/%s.rmskin", g_get_user_cache_dir(), cw->id);
    if (!purr_http_get_file(cw->download_url, dst, cw->sha256, 60, err, err_sz)) return false;
    return purr_widgets_import_rmskin(dst);
}

bool purr_widgets_remove(const PurrWidgetRow *row) {
    if (!row || !row->is_user || !row->skin_path[0]) return false;
    char ud[640]; w_user_dir(ud, sizeof(ud));
    size_t ulen = strlen(ud);
    if (ulen == 0 || strncmp(row->skin_path, ud, ulen) != 0) return false;
    const char *rel = row->skin_path + ulen;
    if (*rel == '/') rel++;
    if (!*rel || strstr(rel, "..") != NULL) return false;
    const char *sl = strchr(rel, '/');
    char target[1024];
    if (sl) {
        size_t dl = (size_t)(sl - rel);
        if (dl == 0) return false;
        snprintf(target, sizeof(target), "%s/%.*s", ud, (int)dl, rel);
    } else {
        snprintf(target, sizeof(target), "%s/%s", ud, rel);
    }
    if (strcmp(target, ud) == 0) return false;
    char *av[] = { "rm", "-rf", target, NULL };
    gint rc = -1;
    bool ok = g_spawn_sync(NULL, av, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, &rc, NULL) && rc == 0;
    if (ok && row->preview_path[0]) unlink(row->preview_path);
    return ok;
}

/* ---------------- Local Evolving Taste Engine ---------------- */
/* Learns locally from previews, searches, Try-on-Desktop, downloads, and applies,
 * weighted by time-of-day bucket with gentle daily exponential decay so rankings evolve. */
static GHashTable *g_taste_tags = NULL;   /* tag -> double* */
static GHashTable *g_taste_tod[4];        /* morning/afternoon/evening/night */
static double g_taste_src[3] = { 0 };     /* purrallax/wallhaven/motionbgs */
static int g_taste_events = 0;
static gint64 g_taste_last_decay = 0;

static int current_tod_bucket(void) {
    time_t now = time(NULL);
    struct tm tmv;
    localtime_r(&now, &tmv);
    int h = tmv.tm_hour;
    if (h >= 5 && h < 12) return 0;   /* morning */
    if (h >= 12 && h < 17) return 1;  /* afternoon */
    if (h >= 17 && h < 21) return 2;  /* evening */
    return 3;                         /* night */
}

static bool is_stop_word(const char *w) {
    static const char *const stops[] = {
        "the", "and", "for", "with", "from", "live", "wallpaper", "wallpapers",
        "wallhaven", "motionbgs", "purrallax", "video", "image", "mp4", "1080p",
        "2160p", "3840x2160", "1920x1080", "hd", "4k", "fps", NULL
    };
    if (!w || strlen(w) < 3) return true;
    for (int i = 0; stops[i]; i++) if (g_ascii_strcasecmp(w, stops[i]) == 0) return true;
    bool all_digit = true;
    for (const char *p = w; *p; p++) if (!isdigit((unsigned char)*p)) { all_digit = false; break; }
    return all_digit;
}

static void taste_add_tag(GHashTable *ht, const char *tok, double w) {
    if (!ht || !tok || !tok[0]) return;
    double *cur = (double *)g_hash_table_lookup(ht, tok);
    if (!cur) { cur = g_new0(double, 1); g_hash_table_insert(ht, g_strdup(tok), cur); }
    *cur += w;
}

static void taste_path(char *out, size_t sz) {
    char cdir[512]; purr_sys_get_paths(cdir, sizeof(cdir), NULL, 0, NULL, 0);
    snprintf(out, sz, "%s/taste.json", cdir);
}

static void taste_decay_table(GHashTable *ht, double factor) {
    if (!ht) return;
    GHashTableIter it; gpointer k, v;
    g_hash_table_iter_init(&it, ht);
    while (g_hash_table_iter_next(&it, &k, &v)) {
        double *val = (double *)v;
        *val *= factor;
        if (*val < 0.05) g_hash_table_iter_remove(&it);
    }
}

static void taste_save(void) {
    if (!g_taste_tags) return;
    char path[640], tmp[680]; taste_path(path, sizeof(path));
    char *dir = g_path_get_dirname(path); g_mkdir_with_parents(dir, 0755); g_free(dir);
    snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long)getpid());
    JsonBuilder *b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "events"); json_builder_add_int_value(b, g_taste_events);
    json_builder_set_member_name(b, "last_decay"); json_builder_add_int_value(b, g_taste_last_decay);
    json_builder_set_member_name(b, "sources");
    json_builder_begin_array(b);
    for (int i = 0; i < 3; i++) json_builder_add_double_value(b, g_taste_src[i]);
    json_builder_end_array(b);
    json_builder_set_member_name(b, "tags");
    json_builder_begin_object(b);
    GHashTableIter it; gpointer k, v;
    g_hash_table_iter_init(&it, g_taste_tags);
    while (g_hash_table_iter_next(&it, &k, &v)) {
        json_builder_set_member_name(b, (const char *)k);
        json_builder_add_double_value(b, *(double *)v);
    }
    json_builder_end_object(b);
    json_builder_set_member_name(b, "tod");
    json_builder_begin_array(b);
    for (int t = 0; t < 4; t++) {
        json_builder_begin_object(b);
        g_hash_table_iter_init(&it, g_taste_tod[t]);
        while (g_hash_table_iter_next(&it, &k, &v)) {
            json_builder_set_member_name(b, (const char *)k);
            json_builder_add_double_value(b, *(double *)v);
        }
        json_builder_end_object(b);
    }
    json_builder_end_array(b);
    json_builder_end_object(b);
    JsonGenerator *gen = json_generator_new();
    JsonNode *root = json_builder_get_root(b);
    json_generator_set_root(gen, root);
    if (json_generator_to_file(gen, tmp, NULL)) rename(tmp, path);
    else unlink(tmp);
    json_node_unref(root);
    g_object_unref(gen);
    g_object_unref(b);
}

void purr_taste_init(void) {
    if (g_taste_tags) return;
    g_taste_tags = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    for (int t = 0; t < 4; t++) g_taste_tod[t] = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    char path[640]; taste_path(path, sizeof(path));
    JsonParser *p = json_parser_new();
    if (json_parser_load_from_file(p, path, NULL)) {
        JsonNode *root = json_parser_get_root(p);
        if (root && JSON_NODE_HOLDS_OBJECT(root)) {
            JsonObject *o = json_node_get_object(root);
            g_taste_events = (int)jint(o, "events", 0);
            g_taste_last_decay = jint(o, "last_decay", 0);
            if (json_object_has_member(o, "sources")) {
                JsonArray *sa = json_object_get_array_member(o, "sources");
                for (int i = 0; sa && i < 3 && i < (int)json_array_get_length(sa); i++)
                    g_taste_src[i] = json_array_get_double_element(sa, (guint)i);
            }
            if (json_object_has_member(o, "tags")) {
                JsonObject *to = json_object_get_object_member(o, "tags");
                GList *ks = to ? json_object_get_members(to) : NULL;
                for (GList *l = ks; l; l = l->next)
                    taste_add_tag(g_taste_tags, (const char *)l->data, json_object_get_double_member(to, (const char *)l->data));
                if (ks) g_list_free(ks);
            }
            if (json_object_has_member(o, "tod")) {
                JsonArray *ta = json_object_get_array_member(o, "tod");
                for (int t = 0; ta && t < 4 && t < (int)json_array_get_length(ta); t++) {
                    JsonObject *to = json_array_get_object_element(ta, (guint)t);
                    GList *ks = to ? json_object_get_members(to) : NULL;
                    for (GList *l = ks; l; l = l->next)
                        taste_add_tag(g_taste_tod[t], (const char *)l->data, json_object_get_double_member(to, (const char *)l->data));
                    if (ks) g_list_free(ks);
                }
            }
        }
    }
    g_object_unref(p);
    /* Daily exponential decay so recommendations evolve with changing preferences */
    gint64 now = (gint64)time(NULL);
    if (g_taste_last_decay == 0) g_taste_last_decay = now;
    else if (now - g_taste_last_decay > 86400) {
        double days = (double)(now - g_taste_last_decay) / 86400.0;
        double f = pow(0.95, fmin(days, 30.0));
        taste_decay_table(g_taste_tags, f);
        for (int t = 0; t < 4; t++) taste_decay_table(g_taste_tod[t], f);
        for (int i = 0; i < 3; i++) g_taste_src[i] *= f;
        g_taste_last_decay = now;
        taste_save();
    }
}

void purr_taste_free(void) {
    if (!g_taste_tags) return;
    taste_save();
    g_hash_table_destroy(g_taste_tags);
    g_taste_tags = NULL;
    for (int t = 0; t < 4; t++) {
        if (g_taste_tod[t]) { g_hash_table_destroy(g_taste_tod[t]); g_taste_tod[t] = NULL; }
    }
}

void purr_taste_record(const char *text, int source, double weight) {
    if (!g_taste_tags) purr_taste_init();
    if (source >= 0 && source < 3) g_taste_src[source] += weight;
    g_taste_events++;
    int tod = current_tod_bucket();
    if (text && text[0]) {
        char *lo = g_ascii_strdown(text, -1);
        char *p = lo;
        while (*p) {
            while (*p && !isalnum((unsigned char)*p)) p++;
            char *st = p;
            while (*p && isalnum((unsigned char)*p)) p++;
            if (p > st) {
                char saved = *p; *p = '\0';
                if (!is_stop_word(st)) {
                    taste_add_tag(g_taste_tags, st, weight);
                    taste_add_tag(g_taste_tod[tod], st, weight * 1.4);
                }
                *p = saved;
            }
        }
        g_free(lo);
    }
    if ((g_taste_events % 2) == 0 || weight >= 3.0) taste_save();
}

static double taste_score_item(const PurrDiscoverItem *it, int tod) {
    if (!it || !g_taste_tags) return 0.0;
    double score = 0.0;
    char combined[320];
    snprintf(combined, sizeof(combined), "%s %s", it->title, it->meta);
    char *lo = g_ascii_strdown(combined, -1);
    char *p = lo;
    while (*p) {
        while (*p && !isalnum((unsigned char)*p)) p++;
        char *st = p;
        while (*p && isalnum((unsigned char)*p)) p++;
        if (p > st) {
            char saved = *p; *p = '\0';
            if (!is_stop_word(st)) {
                double *gv = (double *)g_hash_table_lookup(g_taste_tags, st);
                double *tv = (double *)g_hash_table_lookup(g_taste_tod[tod], st);
                if (gv) score += *gv;
                if (tv) score += (*tv) * 1.6;
            }
            *p = saved;
        }
    }
    g_free(lo);
    /* Subtle diversity boost so the feed keeps evolving */
    score += (double)g_random_double_range(0.0, 0.35);
    return score;
}

typedef struct { PurrDiscoverItem *it; double score; } ScoredItem;
static gint cmp_scored(gconstpointer a, gconstpointer b) {
    double da = ((const ScoredItem *)a)->score, db = ((const ScoredItem *)b)->score;
    return (db > da) ? 1 : (db < da ? -1 : 0);
}

void purr_taste_rank_discover(GPtrArray *items, int source) {
    (void)source;
    if (!items || items->len < 2 || !g_taste_tags || g_taste_events < 2) return;
    int tod = current_tod_bucket();
    guint n = items->len;
    ScoredItem *arr = g_new(ScoredItem, n);
    for (guint i = 0; i < n; i++) {
        arr[i].it = (PurrDiscoverItem *)items->pdata[i];
        arr[i].score = taste_score_item(arr[i].it, tod);
    }
    qsort(arr, n, sizeof(ScoredItem), cmp_scored);
    for (guint i = 0; i < n; i++) items->pdata[i] = arr[i].it;
    g_free(arr);
}

bool purr_taste_top_query(char *out, size_t sz) {
    if (!out || sz == 0 || !g_taste_tags || g_taste_events < 3) return false;
    int tod = current_tod_bucket();
    const char *best = NULL; double best_v = 0.0;
    GHashTableIter it; gpointer k, v;
    g_hash_table_iter_init(&it, g_taste_tod[tod]);
    while (g_hash_table_iter_next(&it, &k, &v)) {
        if (*(double *)v > best_v) { best_v = *(double *)v; best = (const char *)k; }
    }
    if (!best) {
        g_hash_table_iter_init(&it, g_taste_tags);
        while (g_hash_table_iter_next(&it, &k, &v)) {
            if (*(double *)v > best_v) { best_v = *(double *)v; best = (const char *)k; }
        }
    }
    if (!best) return false;
    scopy(out, sz, best);
    return true;
}

int purr_taste_total_events(void) { return g_taste_events; }

/* ---------------- Wallpaper + Widget Presets ---------------- */
static void presets_paths(char *json_out, size_t jsz, char *dir_out, size_t dsz) {
    char cdir[512]; purr_sys_get_paths(cdir, sizeof(cdir), NULL, 0, NULL, 0);
    if (json_out && jsz) snprintf(json_out, jsz, "%s/presets.json", cdir);
    if (dir_out && dsz) {
        snprintf(dir_out, dsz, "%s/presets", cdir);
        g_mkdir_with_parents(dir_out, 0755);
    }
}

static void preset_slug(const char *name, char *out, size_t sz) {
    size_t j = 0;
    for (size_t i = 0; name && name[i] && j + 1 < sz; i++) {
        unsigned char c = (unsigned char)name[i];
        if (isalnum(c)) out[j++] = (char)tolower(c);
        else if (c == ' ' || c == '-' || c == '_') {
            if (j > 0 && out[j - 1] != '_') out[j++] = '_';
        }
    }
    while (j > 0 && out[j - 1] == '_') j--;
    out[j] = '\0';
    if (!out[0]) scopy(out, sz, "preset");
}

static void preset_thumb_for(const char *media, const char *kind, char *out, size_t sz) {
    out[0] = '\0';
    if (!media || !media[0]) return;
    if (kind && strcmp(kind, "video") == 0) {
        char tdir[512];
        snprintf(tdir, sizeof(tdir), "%s/purrallax/thumbs", g_get_user_cache_dir());
        g_mkdir_with_parents(tdir, 0755);
        gchar *hex = g_compute_checksum_for_string(G_CHECKSUM_SHA256, media, -1);
        snprintf(out, sz, "%s/%.16s.jpg", tdir, hex ? hex : "0000000000000000");
        g_free(hex);
    } else if (g_file_test(media, G_FILE_TEST_IS_REGULAR)) {
        scopy(out, sz, media);
    }
}

static void preset_load_mini_widgets(PurrPreset *p) {
    p->num_widgets = 0;
    if (!p->widgets_file[0] || !g_file_test(p->widgets_file, G_FILE_TEST_IS_REGULAR)) return;
    FILE *f = fopen(p->widgets_file, "r");
    if (!f) return;
    char line[2048];
    while (fgets(line, sizeof(line), f) && p->num_widgets < PURR_MAX_PRESET_WIDGETS) {
        g_strstrip(line);
        if (!line[0] || line[0] == '#' || g_str_has_prefix(line, "@edit ")) continue;
        char **sp = g_strsplit(line, "\t", -1);
        int n = (int)g_strv_length(sp);
        if (n >= 12 && sp[1][0] == '1') {
            PurrMiniWidget *mw = &p->widgets[p->num_widgets++];
            memset(mw, 0, sizeof(*mw));
            scopy(mw->wid, sizeof(mw->wid), sp[0]);
            mw->x = atoi(sp[2]);
            mw->y = atoi(sp[3]);
            scopy(mw->anchor, sizeof(mw->anchor), sp[4][0] ? sp[4] : "top_left");
            mw->opacity_pct = CLAMP(atoi(sp[6]), 10, 100);
            int sc = CLAMP(atoi(sp[7]), 50, 400);
            mw->scale_x_pct = (n >= 13 && sp[12][0]) ? CLAMP(atoi(sp[12]), 50, 400) : sc;
            mw->scale_y_pct = (n >= 14 && sp[13][0]) ? CLAMP(atoi(sp[13]), 50, 400) : sc;
            scopy(mw->skin_path, sizeof(mw->skin_path), sp[11]);
            w_preview_path(mw->wid, mw->preview_path, sizeof(mw->preview_path));
        }
        g_strfreev(sp);
    }
    fclose(f);
}

void purr_presets_load(GPtrArray *out_presets) {
    g_ptr_array_set_size(out_presets, 0);
    char jp[640], pd[640]; presets_paths(jp, sizeof(jp), pd, sizeof(pd));
    gchar *data = NULL; gsize len = 0;
    if (!g_file_get_contents(jp, &data, &len, NULL) || len == 0) { g_free(data); return; }
    JsonParser *par = json_parser_new();
    if (json_parser_load_from_data(par, data, (gssize)len, NULL)) {
        JsonNode *root = json_parser_get_root(par);
        if (root && JSON_NODE_HOLDS_OBJECT(root)) {
            JsonObject *ro = json_node_get_object(root);
            const char *active_id = jstr(ro, "active");
            JsonArray *arr = json_object_has_member(ro, "presets") ? json_object_get_array_member(ro, "presets") : NULL;
            for (guint i = 0; arr && i < json_array_get_length(arr); i++) {
                JsonObject *po = json_array_get_object_element(arr, i);
                if (!po || !jstr(po, "id") || !jstr(po, "name")) continue;
                PurrPreset *p = g_new0(PurrPreset, 1);
                scopy(p->id, sizeof(p->id), jstr(po, "id"));
                scopy(p->name, sizeof(p->name), jstr(po, "name"));
                scopy(p->media, sizeof(p->media), jstr(po, "media"));
                scopy(p->depth, sizeof(p->depth), jstr(po, "depth"));
                scopy(p->kind, sizeof(p->kind), jstr(po, "kind") ? jstr(po, "kind") : "video");
                scopy(p->fit, sizeof(p->fit), jstr(po, "fit") ? jstr(po, "fit") : "fill");
                scopy(p->arrangement, sizeof(p->arrangement), jstr(po, "arrangement") ? jstr(po, "arrangement") : "per_display");
                scopy(p->display_connector, sizeof(p->display_connector), jstr(po, "display_connector"));
                scopy(p->widgets_file, sizeof(p->widgets_file), jstr(po, "widgets_file"));
                p->widget_count = (int)jint(po, "widget_count", 0);
                p->is_active = (active_id && strcmp(active_id, p->id) == 0);
                preset_thumb_for(p->media, p->kind, p->thumb, sizeof(p->thumb));
                preset_load_mini_widgets(p);
                g_ptr_array_add(out_presets, p);
            }
        }
    }
    g_object_unref(par);
    g_free(data);
}

static void presets_default_keys(char *prev_out, size_t psz, char *next_out, size_t nsz) {
    if (prev_out && psz) scopy(prev_out, psz, "Super+Alt+[");
    if (next_out && nsz) scopy(next_out, nsz, "Super+Alt+]");
}

static void presets_read_keys_raw(char *prev_out, size_t psz, char *next_out, size_t nsz, char *active_out, size_t asz) {
    presets_default_keys(prev_out, psz, next_out, nsz);
    if (active_out && asz) active_out[0] = '\0';
    char jp[640], pd[640]; presets_paths(jp, sizeof(jp), pd, sizeof(pd));
    gchar *data = NULL; gsize len = 0;
    if (!g_file_get_contents(jp, &data, &len, NULL) || len == 0) { g_free(data); return; }
    JsonParser *par = json_parser_new();
    if (json_parser_load_from_data(par, data, (gssize)len, NULL)) {
        JsonNode *root = json_parser_get_root(par);
        if (root && JSON_NODE_HOLDS_OBJECT(root)) {
            JsonObject *ro = json_node_get_object(root);
            const char *kp = jstr(ro, "key_prev");
            const char *kn = jstr(ro, "key_next");
            const char *act = jstr(ro, "active");
            if (kp && kp[0] && prev_out && psz) scopy(prev_out, psz, kp);
            if (kn && kn[0] && next_out && nsz) scopy(next_out, nsz, kn);
            if (act && active_out && asz) scopy(active_out, asz, act);
        }
    }
    g_object_unref(par);
    g_free(data);
}

void purr_presets_load_keys(char *prev_out, size_t psz, char *next_out, size_t nsz) {
    presets_read_keys_raw(prev_out, psz, next_out, nsz, NULL, 0);
}

static bool presets_write_json(GPtrArray *list, const char *active_id, GHashTable *assign_map_for_id, const char *assign_id,
                               const char *opt_key_prev, const char *opt_key_next) {
    char jp[640], pd[640]; presets_paths(jp, sizeof(jp), pd, sizeof(pd));
    char cur_prev[64], cur_next[64];
    presets_read_keys_raw(cur_prev, sizeof(cur_prev), cur_next, sizeof(cur_next), NULL, 0);
    const char *save_prev = (opt_key_prev && opt_key_prev[0]) ? opt_key_prev : cur_prev;
    const char *save_next = (opt_key_next && opt_key_next[0]) ? opt_key_next : cur_next;
    /* Preserve existing display_assignments for untouched presets */
    GHashTable *old_assigns = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)json_object_unref);
    gchar *old_data = NULL; gsize old_len = 0;
    if (g_file_get_contents(jp, &old_data, &old_len, NULL) && old_len > 0) {
        JsonParser *par = json_parser_new();
        if (json_parser_load_from_data(par, old_data, (gssize)old_len, NULL)) {
            JsonNode *root = json_parser_get_root(par);
            if (root && JSON_NODE_HOLDS_OBJECT(root)) {
                JsonObject *ro = json_node_get_object(root);
                JsonArray *arr = json_object_has_member(ro, "presets") ? json_object_get_array_member(ro, "presets") : NULL;
                for (guint i = 0; arr && i < json_array_get_length(arr); i++) {
                    JsonObject *po = json_array_get_object_element(arr, i);
                    const char *pid = po ? jstr(po, "id") : NULL;
                    if (pid && json_object_has_member(po, "displays")) {
                        JsonObject *dm = json_object_get_object_member(po, "displays");
                        if (dm) g_hash_table_insert(old_assigns, g_strdup(pid), json_object_ref(dm));
                    }
                }
            }
        }
        g_object_unref(par);
    }
    g_free(old_data);

    JsonBuilder *b = json_builder_new();
    json_builder_begin_object(b);
    json_builder_set_member_name(b, "active");
    json_builder_add_string_value(b, active_id ? active_id : "");
    json_builder_set_member_name(b, "key_prev");
    json_builder_add_string_value(b, save_prev);
    json_builder_set_member_name(b, "key_next");
    json_builder_add_string_value(b, save_next);
    json_builder_set_member_name(b, "presets");
    json_builder_begin_array(b);
    for (guint i = 0; i < list->len; i++) {
        const PurrPreset *p = (const PurrPreset *)list->pdata[i];
        json_builder_begin_object(b);
        json_builder_set_member_name(b, "id"); json_builder_add_string_value(b, p->id);
        json_builder_set_member_name(b, "name"); json_builder_add_string_value(b, p->name);
        json_builder_set_member_name(b, "media"); json_builder_add_string_value(b, p->media);
        json_builder_set_member_name(b, "depth"); json_builder_add_string_value(b, p->depth);
        json_builder_set_member_name(b, "kind"); json_builder_add_string_value(b, p->kind);
        json_builder_set_member_name(b, "fit"); json_builder_add_string_value(b, p->fit);
        json_builder_set_member_name(b, "arrangement"); json_builder_add_string_value(b, p->arrangement);
        json_builder_set_member_name(b, "display_connector"); json_builder_add_string_value(b, p->display_connector);
        json_builder_set_member_name(b, "widgets_file"); json_builder_add_string_value(b, p->widgets_file);
        json_builder_set_member_name(b, "widget_count"); json_builder_add_int_value(b, p->widget_count);
        if (assign_map_for_id && assign_id && strcmp(p->id, assign_id) == 0) {
            json_builder_set_member_name(b, "displays");
            json_builder_begin_object(b);
            GHashTableIter it; gpointer k, v;
            g_hash_table_iter_init(&it, assign_map_for_id);
            while (g_hash_table_iter_next(&it, &k, &v)) {
                const PurrDisplayAssign *da = (const PurrDisplayAssign *)v;
                json_builder_set_member_name(b, (const char *)k);
                json_builder_begin_object(b);
                json_builder_set_member_name(b, "media"); json_builder_add_string_value(b, da->media);
                json_builder_set_member_name(b, "depth"); json_builder_add_string_value(b, da->depth);
                json_builder_set_member_name(b, "kind"); json_builder_add_string_value(b, da->kind);
                json_builder_set_member_name(b, "bg"); json_builder_add_string_value(b, da->bg);
                json_builder_end_object(b);
            }
            json_builder_end_object(b);
        } else {
            JsonObject *odm = (JsonObject *)g_hash_table_lookup(old_assigns, p->id);
            if (odm) {
                json_builder_set_member_name(b, "displays");
                json_builder_begin_object(b);
                GList *keys = json_object_get_members(odm);
                for (GList *l = keys; l; l = l->next) {
                    const char *dk = (const char *)l->data;
                    JsonObject *ao = json_object_get_object_member(odm, dk);
                    if (!ao) continue;
                    json_builder_set_member_name(b, dk);
                    json_builder_begin_object(b);
                    json_builder_set_member_name(b, "media"); json_builder_add_string_value(b, jstr(ao, "media") ? jstr(ao, "media") : "");
                    json_builder_set_member_name(b, "depth"); json_builder_add_string_value(b, jstr(ao, "depth") ? jstr(ao, "depth") : "");
                    json_builder_set_member_name(b, "kind"); json_builder_add_string_value(b, jstr(ao, "kind") ? jstr(ao, "kind") : "video");
                    json_builder_set_member_name(b, "bg"); json_builder_add_string_value(b, jstr(ao, "bg") ? jstr(ao, "bg") : "");
                    json_builder_end_object(b);
                }
                g_list_free(keys);
                json_builder_end_object(b);
            }
        }
        json_builder_end_object(b);
    }
    json_builder_end_array(b);
    json_builder_end_object(b);

    JsonGenerator *gen = json_generator_new();
    json_generator_set_pretty(gen, TRUE);
    json_generator_set_root(gen, json_builder_get_root(b));
    gsize out_len = 0;
    gchar *out_str = json_generator_to_data(gen, &out_len);
    char tmp[680]; snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", jp, (long)getpid());
    bool ok = g_file_set_contents(tmp, out_str, (gssize)out_len, NULL) && rename(tmp, jp) == 0;
    g_free(out_str);
    g_object_unref(gen);
    g_object_unref(b);
    g_hash_table_destroy(old_assigns);
    return ok;
}

bool purr_presets_save_current(const PurrConfig *cfg, GPtrArray *w_rows, const char *name, char *err, size_t err_sz) {
    if (!cfg || !name || !name[0]) { if (err && err_sz) scopy(err, err_sz, "Enter a preset name"); return false; }
    char jp[640], pd[640]; presets_paths(jp, sizeof(jp), pd, sizeof(pd));
    char id[96]; preset_slug(name, id, sizeof(id));

    /* Snapshot current widgets.conf directly */
    char wsrc[640], wdst[640];
    w_conf_path(wsrc, sizeof(wsrc));
    snprintf(wdst, sizeof(wdst), "%s/%s.widgets", pd, id);
    gchar *wdata = NULL; gsize wlen = 0;
    if (g_file_get_contents(wsrc, &wdata, &wlen, NULL)) {
        g_file_set_contents(wdst, wdata, (gssize)wlen, NULL);
        g_free(wdata);
    } else {
        g_file_set_contents(wdst, "# Purrallax widgets config (tab-separated)\n@edit 0\n", -1, NULL);
    }

    int wc = 0;
    if (w_rows) {
        for (guint i = 0; i < w_rows->len; i++)
            if (((const PurrWidgetRow *)w_rows->pdata[i])->enabled) wc++;
    }

    GPtrArray *list = g_ptr_array_new_with_free_func(g_free);
    purr_presets_load(list);
    PurrPreset *target = NULL;
    for (guint i = 0; i < list->len; i++) {
        PurrPreset *p = (PurrPreset *)list->pdata[i];
        if (strcmp(p->id, id) == 0) { target = p; break; }
    }
    if (!target) { target = g_new0(PurrPreset, 1); scopy(target->id, sizeof(target->id), id); g_ptr_array_add(list, target); }
    scopy(target->name, sizeof(target->name), name);
    scopy(target->media, sizeof(target->media), cfg->last_media);
    scopy(target->depth, sizeof(target->depth), cfg->last_depth);
    scopy(target->kind, sizeof(target->kind), cfg->last_kind[0] ? cfg->last_kind : "video");
    scopy(target->fit, sizeof(target->fit), cfg->fit[0] ? cfg->fit : "fill");
    scopy(target->arrangement, sizeof(target->arrangement), cfg->arrangement[0] ? cfg->arrangement : "per_display");
    scopy(target->display_connector, sizeof(target->display_connector), cfg->display_connector);
    scopy(target->widgets_file, sizeof(target->widgets_file), wdst);
    target->widget_count = wc;
    bool ok = presets_write_json(list, id, cfg->display_assignments, id, NULL, NULL);
    g_ptr_array_free(list, TRUE);
    if (!ok && err && err_sz) scopy(err, err_sz, "Failed to write presets.json");
    return ok;
}

bool purr_presets_apply(PurrConfig *cfg, GPtrArray *w_rows, const PurrPreset *p, char *err, size_t err_sz) {
    if (!cfg || !p) return false;
    /* 1. Restore multi-monitor display assignments from presets.json if stored */
    char jp[640], pd[640]; presets_paths(jp, sizeof(jp), pd, sizeof(pd));
    gchar *data = NULL; gsize len = 0;
    bool restored_displays = false;
    if (g_file_get_contents(jp, &data, &len, NULL) && len > 0) {
        JsonParser *par = json_parser_new();
        if (json_parser_load_from_data(par, data, (gssize)len, NULL)) {
            JsonNode *root = json_parser_get_root(par);
            if (root && JSON_NODE_HOLDS_OBJECT(root)) {
                JsonObject *ro = json_node_get_object(root);
                JsonArray *arr = json_object_has_member(ro, "presets") ? json_object_get_array_member(ro, "presets") : NULL;
                for (guint i = 0; arr && i < json_array_get_length(arr); i++) {
                    JsonObject *po = json_array_get_object_element(arr, i);
                    const char *pid = po ? jstr(po, "id") : NULL;
                    if (pid && strcmp(pid, p->id) == 0 && json_object_has_member(po, "displays")) {
                        JsonObject *dm = json_object_get_object_member(po, "displays");
                        if (dm && cfg->display_assignments) {
                            g_hash_table_remove_all(cfg->display_assignments);
                            GList *keys = json_object_get_members(dm);
                            for (GList *l = keys; l; l = l->next) {
                                const char *dk = (const char *)l->data;
                                JsonObject *ao = json_object_get_object_member(dm, dk);
                                if (!ao) continue;
                                PurrDisplayAssign *da = g_new0(PurrDisplayAssign, 1);
                                scopy(da->media, sizeof(da->media), jstr(ao, "media"));
                                scopy(da->depth, sizeof(da->depth), jstr(ao, "depth"));
                                scopy(da->kind, sizeof(da->kind), jstr(ao, "kind") ? jstr(ao, "kind") : "video");
                                scopy(da->bg, sizeof(da->bg), jstr(ao, "bg"));
                                if (da->media[0]) {
                                    g_hash_table_insert(cfg->display_assignments, g_strdup(dk), da);
                                    restored_displays = true;
                                } else g_free(da);
                            }
                            g_list_free(keys);
                        }
                        break;
                    }
                }
            }
        }
        g_object_unref(par);
    }
    g_free(data);

    /* 2. Restore widgets.conf snapshot and sync daemon only if changed */
    bool widgets_changed = true;
    if (p->widgets_file[0] && g_file_test(p->widgets_file, G_FILE_TEST_IS_REGULAR)) {
        char wdst[640], tmp[680]; w_conf_path(wdst, sizeof(wdst));
        gchar *wdata = NULL, *cur_data = NULL; gsize wlen = 0, cur_len = 0;
        if (g_file_get_contents(p->widgets_file, &wdata, &wlen, NULL)) {
            if (g_file_get_contents(wdst, &cur_data, &cur_len, NULL) &&
                cur_len == wlen && memcmp(cur_data, wdata, wlen) == 0) {
                widgets_changed = false;
            }
            g_free(cur_data);
            if (widgets_changed) {
                char *dir = g_path_get_dirname(wdst); g_mkdir_with_parents(dir, 0755); g_free(dir);
                snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", wdst, (long)getpid());
                if (g_file_set_contents(tmp, wdata, (gssize)wlen, NULL)) rename(tmp, wdst);
            }
            g_free(wdata);
        }
    } else {
        widgets_changed = false;
    }
    bool w_edit = false;
    if (w_rows) {
        if (widgets_changed) {
            purr_widgets_load(w_rows, &w_edit);
            purr_widgets_sync_daemon(w_rows, false);
        }
    } else if (widgets_changed) {
        GPtrArray *tmp_rows = g_ptr_array_new_with_free_func(g_free);
        purr_widgets_load(tmp_rows, &w_edit);
        purr_widgets_sync_daemon(tmp_rows, false);
        g_ptr_array_free(tmp_rows, TRUE);
    }

    /* 3. Restore wallpaper config & apply (skip redundant widget reload / tray spawn / multi_static rebuilds) */
    if (p->fit[0]) scopy(cfg->fit, sizeof(cfg->fit), p->fit);
    if (p->arrangement[0]) scopy(cfg->arrangement, sizeof(cfg->arrangement), p->arrangement);
    scopy(cfg->display_connector, sizeof(cfg->display_connector), p->display_connector);
    if (p->media[0]) {
        scopy(cfg->last_media, sizeof(cfg->last_media), p->media);
        scopy(cfg->last_depth, sizeof(cfg->last_depth), p->depth);
        scopy(cfg->last_kind, sizeof(cfg->last_kind), p->kind);
    }
    purr_cfg_save(cfg);
    purr_cfg_write_display_conf(cfg);

    bool ok = true;
    bool is_per_disp = (g_ascii_strcasecmp(cfg->arrangement, "Per display") == 0 ||
                        g_ascii_strcasecmp(cfg->arrangement, "per_display") == 0);
    if (restored_displays && is_per_disp) {
        purr_apply_displays_only(cfg);
    } else if (p->media[0] && g_file_test(p->media, G_FILE_TEST_IS_REGULAR)) {
        const char *target = is_per_disp ? p->display_connector : "";
        ok = purr_apply_item_ex(cfg, p->media, p->depth, p->kind, target, false, err, err_sz);
    }

    GPtrArray *list = g_ptr_array_new_with_free_func(g_free);
    purr_presets_load(list);
    presets_write_json(list, p->id, NULL, NULL, NULL, NULL);
    g_ptr_array_free(list, TRUE);
    return ok;
}

bool purr_presets_delete(const char *id) {
    if (!id || !id[0]) return false;
    GPtrArray *list = g_ptr_array_new_with_free_func(g_free);
    purr_presets_load(list);
    char active[96] = "";
    bool found = false;
    for (guint i = 0; i < list->len; ) {
        PurrPreset *p = (PurrPreset *)list->pdata[i];
        if (strcmp(p->id, id) == 0) {
            if (p->widgets_file[0]) unlink(p->widgets_file);
            g_ptr_array_remove_index(list, i);
            found = true;
        } else {
            if (p->is_active) scopy(active, sizeof(active), p->id);
            i++;
        }
    }
    if (found) presets_write_json(list, active, NULL, NULL, NULL, NULL);
    g_ptr_array_free(list, TRUE);
    return found;
}

bool purr_presets_cycle(PurrConfig *cfg, GPtrArray *w_rows, int dir, char *out_name, size_t out_sz) {
    GPtrArray *list = g_ptr_array_new_with_free_func(g_free);
    purr_presets_load(list);
    if (list->len == 0) { g_ptr_array_free(list, TRUE); return false; }
    int cur = -1;
    for (guint i = 0; i < list->len; i++) if (((PurrPreset *)list->pdata[i])->is_active) { cur = (int)i; break; }
    int n = (int)list->len;
    int next = (cur < 0) ? 0 : (((cur + (dir >= 0 ? 1 : -1)) % n + n) % n);
    PurrPreset *p = (PurrPreset *)list->pdata[next];
    char err[160] = "";
    bool ok = purr_presets_apply(cfg, w_rows, p, err, sizeof(err));
    if (ok && out_name && out_sz) scopy(out_name, out_sz, p->name);
    g_ptr_array_free(list, TRUE);
    return ok;
}

void purr_presets_save_keys(const char *prev_bind, const char *next_bind) {
    char def_p[64], def_n[64], cur_act[96];
    presets_read_keys_raw(def_p, sizeof(def_p), def_n, sizeof(def_n), cur_act, sizeof(cur_act));
    const char *pb = (prev_bind && prev_bind[0]) ? prev_bind : def_p;
    const char *nb = (next_bind && next_bind[0]) ? next_bind : def_n;
    GPtrArray *list = g_ptr_array_new_with_free_func(g_free);
    purr_presets_load(list);
    presets_write_json(list, cur_act, NULL, NULL, pb, nb);
    g_ptr_array_free(list, TRUE);
}

static bool friendly_to_gnome_binding(const char *in, char *out, size_t sz) {
    if (!in || !in[0] || !out || sz < 4) return false;
    bool ctrl = false, alt = false, shift = false, super = false;
    char key[64] = "";
    const char *p = in;
    while (*p) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        /* Handle literal '+' key at end (e.g. "Super+Alt++") */
        if (strcmp(p, "+") == 0) {
            scopy(key, sizeof(key), "plus");
            break;
        }
        const char *plus = strchr(p, '+');
        char tok[64];
        size_t tlen = plus ? (size_t)(plus - p) : strlen(p);
        if (tlen >= sizeof(tok)) tlen = sizeof(tok) - 1;
        memcpy(tok, p, tlen);
        tok[tlen] = '\0';
        g_strstrip(tok);
        if (g_ascii_strcasecmp(tok, "Ctrl") == 0 || g_ascii_strcasecmp(tok, "Control") == 0 || g_ascii_strcasecmp(tok, "Primary") == 0) ctrl = true;
        else if (g_ascii_strcasecmp(tok, "Alt") == 0) alt = true;
        else if (g_ascii_strcasecmp(tok, "Shift") == 0) shift = true;
        else if (g_ascii_strcasecmp(tok, "Super") == 0 || g_ascii_strcasecmp(tok, "Meta") == 0 ||
                 g_ascii_strcasecmp(tok, "GUI") == 0 || g_ascii_strcasecmp(tok, "Win") == 0) super = true;
        else if (tok[0]) scopy(key, sizeof(key), tok);
        if (!plus) break;
        p = plus + 1;
    }
    if (!key[0]) return false;

    const char *gkey = key;
    char lower[64];
    if (strcmp(key, "[") == 0) gkey = "bracketleft";
    else if (strcmp(key, "]") == 0) gkey = "bracketright";
    else if (strcmp(key, ",") == 0) gkey = "comma";
    else if (strcmp(key, ".") == 0) gkey = "period";
    else if (strcmp(key, "/") == 0) gkey = "slash";
    else if (strcmp(key, "\\") == 0) gkey = "backslash";
    else if (strcmp(key, "-") == 0) gkey = "minus";
    else if (strcmp(key, "=") == 0) gkey = "equal";
    else if (strcmp(key, ";") == 0) gkey = "semicolon";
    else if (strcmp(key, "'") == 0) gkey = "apostrophe";
    else if (strcmp(key, "`") == 0) gkey = "grave";
    else if (strcmp(key, "+") == 0 || g_ascii_strcasecmp(key, "Plus") == 0) gkey = "plus";
    else if (g_ascii_strcasecmp(key, "PageUp") == 0 || g_ascii_strcasecmp(key, "Page_Up") == 0) gkey = "Page_Up";
    else if (g_ascii_strcasecmp(key, "PageDown") == 0 || g_ascii_strcasecmp(key, "Page_Down") == 0) gkey = "Page_Down";
    else if (g_ascii_strcasecmp(key, "Space") == 0) gkey = "space";
    else if (strlen(key) == 1 && isalpha((unsigned char)key[0])) {
        lower[0] = (char)tolower((unsigned char)key[0]);
        lower[1] = '\0';
        gkey = lower;
    }

    out[0] = '\0';
    if (super) g_strlcat(out, "<Super>", sz);
    if (ctrl)  g_strlcat(out, "<Primary>", sz);
    if (alt)   g_strlcat(out, "<Alt>", sz);
    if (shift) g_strlcat(out, "<Shift>", sz);
    g_strlcat(out, gkey, sz);
    return true;
}

uint64_t purr_presets_mtime(void) {
    char jp[640], pd[640]; presets_paths(jp, sizeof(jp), pd, sizeof(pd));
    struct stat st;
    if (stat(jp, &st) != 0) return 0;
    return (uint64_t)st.st_mtim.tv_sec * 1000000000ULL + (uint64_t)st.st_mtim.tv_nsec;
}

bool purr_presets_global_keys_registered(void) {
    const char *p0 = "/org/gnome/settings-daemon/plugins/media-keys/custom-keybindings/purrallax-preset-next/";
    const char *p1 = "/org/gnome/settings-daemon/plugins/media-keys/custom-keybindings/purrallax-preset-prev/";
    gchar *out = NULL; gint rc = -1;
    char *av_get[] = { "gsettings", "get", "org.gnome.settings-daemon.plugins.media-keys", "custom-keybindings", NULL };
    bool ok = g_spawn_sync(NULL, av_get, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, &out, NULL, &rc, NULL) &&
              rc == 0 && out && strstr(out, p0) && strstr(out, p1);
    g_free(out);
    return ok;
}

bool purr_presets_bind_global_keys(const char *prev_bind, const char *next_bind, char *msg, size_t msg_sz) {
    char def_p[64], def_n[64];
    presets_default_keys(def_p, sizeof(def_p), def_n, sizeof(def_n));
    const char *pb = (prev_bind && prev_bind[0]) ? prev_bind : def_p;
    const char *nb = (next_bind && next_bind[0]) ? next_bind : def_n;
    purr_presets_save_keys(pb, nb);

    char g_prev[96], g_next[96];
    if (!friendly_to_gnome_binding(pb, g_prev, sizeof(g_prev)) ||
        !friendly_to_gnome_binding(nb, g_next, sizeof(g_next))) {
        if (msg && msg_sz) scopy(msg, msg_sz, "Invalid keybind format");
        return false;
    }

    char bdir[512]; purr_sys_get_paths(NULL, 0, NULL, 0, bdir, sizeof(bdir));
    char cmd_next[640], cmd_prev[640];
    snprintf(cmd_next, sizeof(cmd_next), "%s/purrallax-ui --preset-next", bdir);
    snprintf(cmd_prev, sizeof(cmd_prev), "%s/purrallax-ui --preset-prev", bdir);
    const char *p0 = "/org/gnome/settings-daemon/plugins/media-keys/custom-keybindings/purrallax-preset-next/";
    const char *p1 = "/org/gnome/settings-daemon/plugins/media-keys/custom-keybindings/purrallax-preset-prev/";
    char s0[128], s1[128];
    snprintf(s0, sizeof(s0), "org.gnome.settings-daemon.plugins.media-keys.custom-keybinding:%s", p0);
    snprintf(s1, sizeof(s1), "org.gnome.settings-daemon.plugins.media-keys.custom-keybinding:%s", p1);
    gchar *out = NULL; gint rc = -1;
    char *av_get[] = { "gsettings", "get", "org.gnome.settings-daemon.plugins.media-keys", "custom-keybindings", NULL };
    if (!g_spawn_sync(NULL, av_get, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, &out, NULL, &rc, NULL) || rc != 0) {
        g_free(out);
        if (msg && msg_sz) scopy(msg, msg_sz, "Use purrallax-ui --preset-next / --preset-prev in your DE shortcut settings");
        return false;
    }
    char merged[2048];
    g_strstrip(out);
    if (strstr(out, p0) && strstr(out, p1)) {
        scopy(merged, sizeof(merged), out);
    } else if (strcmp(out, "@as []") == 0 || strcmp(out, "[]") == 0) {
        snprintf(merged, sizeof(merged), "['%s', '%s']", p0, p1);
    } else {
        size_t l = strlen(out);
        if (l > 0 && out[l - 1] == ']') out[l - 1] = '\0';
        snprintf(merged, sizeof(merged), "%s%s'%s'%s'%s']", out,
                 (strlen(out) > 1 ? ", " : ""), p0, ", ", p1);
    }
    g_free(out);
    char *set_list[] = { "gsettings", "set", "org.gnome.settings-daemon.plugins.media-keys", "custom-keybindings", merged, NULL };
    char *a0[] = { "gsettings", "set", s0, "name", "Purrallax Next Preset", NULL };
    char *b0[] = { "gsettings", "set", s0, "command", cmd_next, NULL };
    char *c0[] = { "gsettings", "set", s0, "binding", g_next, NULL };
    char *d0[] = { "gsettings", "set", s0, "enable-in-lockscreen", "false", NULL };
    char *a1[] = { "gsettings", "set", s1, "name", "Purrallax Previous Preset", NULL };
    char *b1[] = { "gsettings", "set", s1, "command", cmd_prev, NULL };
    char *c1[] = { "gsettings", "set", s1, "binding", g_prev, NULL };
    char *d1[] = { "gsettings", "set", s1, "enable-in-lockscreen", "false", NULL };
    char **cmds[9] = { set_list, a0, b0, c0, d0, a1, b1, c1, d1 };
    int fails = 0;
    for (int i = 0; i < 9; i++) {
        gint crc = -1;
        if (!g_spawn_sync(NULL, cmds[i], NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                          NULL, NULL, NULL, NULL, &crc, NULL) || crc != 0)
            fails++;
    }
    if (fails > 0) {
        if (msg && msg_sz) snprintf(msg, msg_sz, "Failed to update %d GNOME shortcut field(s)", fails);
        return false;
    }
    if (msg && msg_sz) snprintf(msg, msg_sz, "Bound %s (prev) / %s (next) globally", pb, nb);
    return true;
}
