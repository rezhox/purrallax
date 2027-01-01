/* SPDX-License-Identifier: MIT
 * Purrallax C11 Widgets Manager page (Installed + Community + .rmskin import + Preview).
 */
#define _GNU_SOURCE
#include "purr_widgets_page.h"
#include "purr_config.h"
#include "purr_ipc.h"
#include "purr_style.h"

#include <ctype.h>
#include <dirent.h>
#include <json-glib/json-glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define DEFAULT_WIDGETS_URL "https://raw.githubusercontent.com/rezhox/purrallax-wallpapers/main/widgets/index.json"
#define WIDGET_UPLOAD_URL   "https://github.com/rezhox/purrallax-wallpapers/issues/new?template=submit-widget.yml"

typedef struct {
    char wid[160];
    char title[128];
    char group[128];
    bool enabled;
    int x, y;
    char anchor[32];
    int monitor;
    int opacity_pct;
    int scale_pct;
    int scale_x_pct;
    int scale_y_pct;
    bool click_through;
    bool pause_fullscreen;
    int refresh_ms;
    char skin_path[1024];
    bool is_user;
} WidgetRow;

typedef struct {
    char id[128];
    char title[128];
    char author[128];
    char desc[256];
    char preview_url[512];
    char download_url[512];
    char sha256[80];
    char category[64];
} CommWidget;

struct PurrWidgetsPage {
    GtkWindow *parent;
    PurrToastFn toast_cb;
    void *toast_ud;
    GtkWidget *root;
    GtkWidget *installed_box;
    GtkWidget *comm_box;
    GtkWidget *view_stack;
    GtkWidget *edit_btn;
    GtkWidget *insp_box;
    GtkWidget *insp_pic;
    GtkWidget *insp_title;
    GtkWidget *insp_group;
    GtkWidget *insp_x;
    GtkWidget *insp_y;
    GtkWidget *insp_opacity;
    GtkWidget *insp_sx;
    GtkWidget *insp_sy;
    GtkWidget *insp_click;
    GtkWidget *insp_remove;
    GtkWidget *anchor_btns[9];
    bool edit_mode;
    bool suppress_sync;
    bool comm_loaded;
    char selected_id[160];
    GPtrArray *rows;       /* WidgetRow* */
    GPtrArray *comm_items; /* CommWidget* */
    GHashTable *thumb_pics; /* char* wid -> GtkPicture* (weak ref reset on rebuild) */
};

static const char *ANCHOR_KEYS[9] = {
    "top_left", "top_center", "top_right",
    "center_left", "center", "center_right",
    "bottom_left", "bottom_center", "bottom_right",
};
static const char *ANCHOR_LABELS[9] = { "↖", "↑", "↗", "←", "•", "→", "↙", "↓", "↘" };

static void toast(PurrWidgetsPage *wp, const char *msg) {
    if (wp->toast_cb) wp->toast_cb(msg, wp->toast_ud);
}

static void w_conf_path(char *out, size_t sz) {
    char cdir[512];
    purr_cfg_get_paths(cdir, sizeof(cdir), NULL, 0, NULL, 0);
    snprintf(out, sz, "%s/widgets.conf", cdir);
}

static void user_skins_dir(char *out, size_t sz) {
    char cwd[512];
    purr_cfg_get_paths(NULL, 0, cwd, sizeof(cwd), NULL, 0);
    snprintf(out, sz, "%s/widgets/skins", cwd);
    g_mkdir_with_parents(out, 0755);
}

static void widgets_sock(char *out, size_t sz) {
    const char *xdg = g_getenv("XDG_RUNTIME_DIR");
    snprintf(out, sz, "%s/purrallax-widgets.sock", (xdg && xdg[0]) ? xdg : "/tmp");
}

static void preview_cache_path(const char *wid, char *out, size_t sz) {
    char dir[512];
    snprintf(dir, sizeof(dir), "%s/purrallax/widget_previews", g_get_user_cache_dir());
    g_mkdir_with_parents(dir, 0755);
    snprintf(out, sz, "%s/%s.png", dir, wid);
}

static void make_wid(const char *ini_path, char *out, size_t sz, char *group, size_t gsz, char *title, size_t tsz) {
    char *bn = g_path_get_basename(ini_path);
    char *dot = strrchr(bn, '.');
    if (dot) *dot = '\0';
    char *parent = g_path_get_dirname(ini_path);
    char *pbn = g_path_get_basename(parent);
    char *gparent = g_path_get_dirname(parent);
    char *gpbn = g_path_get_basename(gparent);

    if (group && gsz) g_strlcpy(group, gpbn && strcmp(gpbn, "skins") != 0 ? gpbn : pbn, gsz);
    if (title && tsz) g_strlcpy(title, bn, tsz);

    char raw[256];
    snprintf(raw, sizeof(raw), "%s_%s", pbn, bn);
    size_t j = 0;
    for (size_t i = 0; raw[i] && j + 1 < sz; i++) {
        unsigned char c = (unsigned char)raw[i];
        out[j++] = isalnum(c) ? (char)tolower(c) : '_';
    }
    out[j] = '\0';
    g_free(bn); g_free(parent); g_free(pbn); g_free(gparent); g_free(gpbn);
}

static WidgetRow *find_row(PurrWidgetsPage *wp, const char *wid) {
    if (!wid || !wid[0]) return NULL;
    for (guint i = 0; i < wp->rows->len; i++) {
        WidgetRow *r = (WidgetRow *)wp->rows->pdata[i];
        if (strcmp(r->wid, wid) == 0) return r;
    }
    return NULL;
}

static void save_conf(PurrWidgetsPage *wp) {
    char path[640], tmp[680];
    w_conf_path(path, sizeof(path));
    char *dir = g_path_get_dirname(path);
    g_mkdir_with_parents(dir, 0755);
    g_free(dir);
    snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long)getpid());
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "# Purrallax widgets config (tab-separated)\n@edit %d\n", wp->edit_mode ? 1 : 0);
    for (guint i = 0; i < wp->rows->len; i++) {
        const WidgetRow *w = (const WidgetRow *)wp->rows->pdata[i];
        fprintf(f, "%s\t%d\t%d\t%d\t%s\t%d\t%d\t%d\t%d\t%d\t%d\t%s\t%d\t%d\n",
                w->wid, w->enabled ? 1 : 0, w->x, w->y, w->anchor,
                w->monitor, w->opacity_pct, w->scale_pct,
                w->click_through ? 1 : 0, w->pause_fullscreen ? 1 : 0,
                w->refresh_ms, w->skin_path, w->scale_x_pct, w->scale_y_pct);
    }
    fclose(f);
    rename(tmp, path);
}

static void ensure_daemon_state(PurrWidgetsPage *wp) {
    bool any = false;
    for (guint i = 0; i < wp->rows->len; i++) {
        if (((WidgetRow *)wp->rows->pdata[i])->enabled) { any = true; break; }
    }
    char ws[256], resp[256];
    widgets_sock(ws, sizeof(ws));
    if (!any) {
        purr_ipc_send(ws, "quit", NULL, 0);
        return;
    }
    if (purr_ipc_send(ws, "status", resp, sizeof(resp))) {
        purr_ipc_send(ws, "reload", NULL, 0);
        purr_ipc_send(ws, wp->edit_mode ? "edit on" : "edit off", NULL, 0);
        return;
    }
    char bdir[512], wbin[640];
    purr_cfg_get_paths(NULL, 0, NULL, 0, bdir, sizeof(bdir));
    snprintf(wbin, sizeof(wbin), "%s/purrallax-widgets", bdir);
    if (access(wbin, X_OK) != 0) { toast(wp, "purrallax-widgets binary not found"); return; }
    char *argv[] = { wbin, NULL };
    g_spawn_async(NULL, argv, NULL, G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                  NULL, NULL, NULL, NULL);
}

static void scan_ini_recursive(PurrWidgetsPage *wp, const char *dir, bool is_user, GHashTable *saved, int depth) {
    if (depth > 5 || !g_file_test(dir, G_FILE_TEST_IS_DIR)) return;
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char *full = g_build_filename(dir, de->d_name, NULL);
        if (g_file_test(full, G_FILE_TEST_IS_DIR)) {
            if (g_ascii_strcasecmp(de->d_name, "@Resources") != 0)
                scan_ini_recursive(wp, full, is_user, saved, depth + 1);
        } else if (g_str_has_suffix(de->d_name, ".ini") || g_str_has_suffix(de->d_name, ".INI")) {
            WidgetRow *r = g_new0(WidgetRow, 1);
            make_wid(full, r->wid, sizeof(r->wid), r->group, sizeof(r->group), r->title, sizeof(r->title));
            if (find_row(wp, r->wid)) { g_free(r); g_free(full); continue; }
            WidgetRow *sv = (WidgetRow *)g_hash_table_lookup(saved, r->wid);
            if (sv) {
                r->enabled = sv->enabled;
                r->x = sv->x; r->y = sv->y;
                g_strlcpy(r->anchor, sv->anchor, sizeof(r->anchor));
                r->monitor = sv->monitor;
                r->opacity_pct = sv->opacity_pct;
                r->scale_pct = sv->scale_pct;
                r->scale_x_pct = sv->scale_x_pct;
                r->scale_y_pct = sv->scale_y_pct;
                r->click_through = sv->click_through;
                r->pause_fullscreen = sv->pause_fullscreen;
                r->refresh_ms = sv->refresh_ms;
            } else {
                r->enabled = false;
                r->x = 42; r->y = 64;
                g_strlcpy(r->anchor, "top_left", sizeof(r->anchor));
                r->monitor = -1;
                r->opacity_pct = 95;
                r->scale_pct = r->scale_x_pct = r->scale_y_pct = 100;
                r->click_through = true;
                r->pause_fullscreen = true;
            }
            g_strlcpy(r->skin_path, full, sizeof(r->skin_path));
            r->is_user = is_user;
            g_ptr_array_add(wp->rows, r);
        }
        g_free(full);
    }
    closedir(d);
}

static void load_all_rows(PurrWidgetsPage *wp) {
    GHashTable *saved = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    wp->edit_mode = false;
    char path[640];
    w_conf_path(path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (f) {
        char line[2048];
        while (fgets(line, sizeof(line), f)) {
            g_strstrip(line);
            if (!line[0] || line[0] == '#') continue;
            if (g_str_has_prefix(line, "@edit ")) { wp->edit_mode = (line[6] == '1'); continue; }
            char **p = g_strsplit(line, "\t", -1);
            int n = (int)g_strv_length(p);
            if (n >= 12) {
                WidgetRow *r = g_new0(WidgetRow, 1);
                g_strlcpy(r->wid, p[0], sizeof(r->wid));
                r->enabled = (p[1][0] == '1');
                r->x = atoi(p[2]);
                r->y = atoi(p[3]);
                g_strlcpy(r->anchor, p[4][0] ? p[4] : "top_left", sizeof(r->anchor));
                r->monitor = atoi(p[5]);
                r->opacity_pct = CLAMP(atoi(p[6]), 10, 100);
                r->scale_pct = CLAMP(atoi(p[7]), 50, 400);
                r->scale_x_pct = (n >= 13 && p[12][0]) ? CLAMP(atoi(p[12]), 50, 400) : r->scale_pct;
                r->scale_y_pct = (n >= 14 && p[13][0]) ? CLAMP(atoi(p[13]), 50, 400) : r->scale_pct;
                r->click_through = (p[8][0] == '1');
                r->pause_fullscreen = (p[9][0] == '1');
                r->refresh_ms = atoi(p[10]);
                g_strlcpy(r->skin_path, p[11], sizeof(r->skin_path));
                g_hash_table_insert(saved, g_strdup(r->wid), r);
            }
            g_strfreev(p);
        }
        fclose(f);
    }
    g_ptr_array_set_size(wp->rows, 0);
    if (g_file_test("/usr/share/purrallax/widgets/skins", G_FILE_TEST_IS_DIR))
        scan_ini_recursive(wp, "/usr/share/purrallax/widgets/skins", false, saved, 0);
    else if (g_file_test("widgets/skins", G_FILE_TEST_IS_DIR))
        scan_ini_recursive(wp, "widgets/skins", false, saved, 0);
    char udir[640];
    user_skins_dir(udir, sizeof(udir));
    scan_ini_recursive(wp, udir, true, saved, 0);
    g_hash_table_destroy(saved);
}

static void sync_inspector(PurrWidgetsPage *wp) {
    WidgetRow *r = find_row(wp, wp->selected_id);
    wp->suppress_sync = true;
    if (!r) {
        gtk_label_set_text(GTK_LABEL(wp->insp_title), "Select a widget");
        gtk_label_set_text(GTK_LABEL(wp->insp_group), "");
        gtk_picture_set_paintable(GTK_PICTURE(wp->insp_pic), NULL);
        gtk_widget_set_sensitive(wp->insp_remove, FALSE);
        wp->suppress_sync = false;
        return;
    }
    gtk_label_set_text(GTK_LABEL(wp->insp_title), r->title);
    gtk_label_set_text(GTK_LABEL(wp->insp_group), r->group);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(wp->insp_x), r->x);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(wp->insp_y), r->y);
    gtk_range_set_value(GTK_RANGE(wp->insp_opacity), r->opacity_pct);
    gtk_range_set_value(GTK_RANGE(wp->insp_sx), r->scale_x_pct);
    gtk_range_set_value(GTK_RANGE(wp->insp_sy), r->scale_y_pct);
    gtk_switch_set_active(GTK_SWITCH(wp->insp_click), r->click_through);
    gtk_widget_set_sensitive(wp->insp_remove, r->is_user);
    for (int i = 0; i < 9; i++) {
        if (strcmp(r->anchor, ANCHOR_KEYS[i]) == 0) gtk_widget_add_css_class(wp->anchor_btns[i], "active");
        else gtk_widget_remove_css_class(wp->anchor_btns[i], "active");
    }
    char png[640];
    preview_cache_path(r->wid, png, sizeof(png));
    GdkTexture *tex = purr_texture_from_file(png, 260, 140);
    gtk_picture_set_paintable(GTK_PICTURE(wp->insp_pic), GDK_PAINTABLE(tex));
    if (tex) g_object_unref(tex);
    wp->suppress_sync = false;
}

typedef struct {
    PurrWidgetsPage *wp;
    char wid[160];
    char png[640];
} PreviewDone;

static gboolean preview_done_idle(gpointer d) {
    PreviewDone *pd = (PreviewDone *)d;
    GdkTexture *tex = purr_texture_from_file(pd->png, 220, 110);
    if (tex) {
        GtkPicture *pic = (GtkPicture *)g_hash_table_lookup(pd->wp->thumb_pics, pd->wid);
        if (pic && GTK_IS_PICTURE(pic)) gtk_picture_set_paintable(pic, GDK_PAINTABLE(tex));
        if (strcmp(pd->wp->selected_id, pd->wid) == 0) {
            gtk_picture_set_paintable(GTK_PICTURE(pd->wp->insp_pic), GDK_PAINTABLE(tex));
        }
        g_object_unref(tex);
    }
    g_free(pd);
    return G_SOURCE_REMOVE;
}

typedef struct {
    PurrWidgetsPage *wp;
    char wid[160];
    char ini[1024];
    char png[640];
} PreviewJob;

static gpointer preview_thread(gpointer d) {
    PreviewJob *job = (PreviewJob *)d;
    char bdir[512], wbin[640];
    purr_cfg_get_paths(NULL, 0, NULL, 0, bdir, sizeof(bdir));
    snprintf(wbin, sizeof(wbin), "%s/purrallax-widgets", bdir);
    if (access(wbin, X_OK) == 0 && !g_file_test(job->png, G_FILE_TEST_IS_REGULAR)) {
        char *argv[] = { wbin, "--preview", job->ini, job->png, "420", "220", NULL };
        g_spawn_sync(NULL, argv, NULL, G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                     NULL, NULL, NULL, NULL, NULL, NULL);
    }
    if (g_file_test(job->png, G_FILE_TEST_IS_REGULAR)) {
        PreviewDone *pd = g_new0(PreviewDone, 1);
        pd->wp = job->wp;
        g_strlcpy(pd->wid, job->wid, sizeof(pd->wid));
        g_strlcpy(pd->png, job->png, sizeof(pd->png));
        g_idle_add(preview_done_idle, pd);
    }
    g_free(job);
    return NULL;
}

static void on_card_click(GtkButton *btn, gpointer ud) {
    PurrWidgetsPage *wp = (PurrWidgetsPage *)ud;
    const char *wid = (const char *)g_object_get_data(G_OBJECT(btn), "wid");
    if (!wid) return;
    g_strlcpy(wp->selected_id, wid, sizeof(wp->selected_id));
    sync_inspector(wp);
}

static gboolean on_row_switch(GtkSwitch *sw, gboolean state, gpointer ud) {
    PurrWidgetsPage *wp = (PurrWidgetsPage *)ud;
    if (wp->suppress_sync) return FALSE;
    const char *wid = (const char *)g_object_get_data(G_OBJECT(sw), "wid");
    WidgetRow *r = find_row(wp, wid);
    if (!r) return FALSE;
    r->enabled = state ? true : false;
    save_conf(wp);
    ensure_daemon_state(wp);
    toast(wp, state ? "Widget enabled" : "Widget hidden");
    return FALSE;
}

static void rebuild_installed_grid(PurrWidgetsPage *wp) {
    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(wp->installed_box)) != NULL)
        gtk_box_remove(GTK_BOX(wp->installed_box), child);
    g_hash_table_remove_all(wp->thumb_pics);

    if (wp->rows->len == 0) {
        GtkWidget *lbl = gtk_label_new("No widgets found. Click Import .rmskin or check Community.");
        gtk_widget_add_css_class(lbl, "purr-muted");
        gtk_box_append(GTK_BOX(wp->installed_box), lbl);
        return;
    }

    GtkWidget *flow = gtk_flow_box_new();
    gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(flow), GTK_SELECTION_NONE);
    gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(flow), 12);
    gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(flow), 12);
    gtk_flow_box_set_min_children_per_line(GTK_FLOW_BOX(flow), 2);
    gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(flow), 4);

    for (guint i = 0; i < wp->rows->len; i++) {
        WidgetRow *r = (WidgetRow *)wp->rows->pdata[i];
        GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        gtk_widget_add_css_class(card, "purr-w-grid-card");
        gtk_widget_set_margin_top(card, 0);
        gtk_widget_set_size_request(card, 210, -1);

        GtkWidget *checker = gtk_frame_new(NULL);
        gtk_widget_add_css_class(checker, "purr-checker");
        gtk_widget_set_size_request(checker, 194, 102);
        gtk_widget_set_margin_top(checker, 8);
        gtk_widget_set_margin_start(checker, 8);
        gtk_widget_set_margin_end(checker, 8);
        gtk_widget_set_overflow(checker, GTK_OVERFLOW_HIDDEN);
        GtkWidget *pic = gtk_picture_new();
        gtk_picture_set_content_fit(GTK_PICTURE(pic), GTK_CONTENT_FIT_CONTAIN);
        gtk_widget_set_size_request(pic, 194, 102);
        gtk_frame_set_child(GTK_FRAME(checker), pic);
        g_hash_table_insert(wp->thumb_pics, g_strdup(r->wid), pic);

        char png[640];
        preview_cache_path(r->wid, png, sizeof(png));
        if (g_file_test(png, G_FILE_TEST_IS_REGULAR)) {
            GdkTexture *tex = purr_texture_from_file(png, 194, 102);
            if (tex) { gtk_picture_set_paintable(GTK_PICTURE(pic), GDK_PAINTABLE(tex)); g_object_unref(tex); }
        } else {
            PreviewJob *job = g_new0(PreviewJob, 1);
            job->wp = wp;
            g_strlcpy(job->wid, r->wid, sizeof(job->wid));
            g_strlcpy(job->ini, r->skin_path, sizeof(job->ini));
            g_strlcpy(job->png, png, sizeof(job->png));
            g_thread_unref(g_thread_new("wprev", preview_thread, job));
        }

        GtkWidget *hit = gtk_button_new();
        gtk_widget_add_css_class(hit, "purr-row-hit");
        gtk_button_set_child(GTK_BUTTON(hit), checker);
        g_object_set_data_full(G_OBJECT(hit), "wid", g_strdup(r->wid), g_free);
        g_signal_connect(hit, "clicked", G_CALLBACK(on_card_click), wp);
        gtk_box_append(GTK_BOX(card), hit);

        GtkWidget *foot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_widget_set_margin_start(foot, 10);
        gtk_widget_set_margin_end(foot, 10);
        gtk_widget_set_margin_bottom(foot, 10);
        GtkWidget *meta = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
        gtk_widget_set_hexpand(meta, TRUE);
        GtkWidget *tl = gtk_label_new(r->title);
        gtk_label_set_xalign(GTK_LABEL(tl), 0);
        gtk_label_set_ellipsize(GTK_LABEL(tl), PANGO_ELLIPSIZE_END);
        gtk_widget_add_css_class(tl, "purr-item-title");
        GtkWidget *gl = gtk_label_new(r->group);
        gtk_label_set_xalign(GTK_LABEL(gl), 0);
        gtk_widget_add_css_class(gl, "purr-item-meta");
        gtk_box_append(GTK_BOX(meta), tl);
        gtk_box_append(GTK_BOX(meta), gl);
        GtkWidget *sw = gtk_switch_new();
        gtk_widget_add_css_class(sw, "purr-switch");
        gtk_switch_set_active(GTK_SWITCH(sw), r->enabled);
        gtk_widget_set_valign(sw, GTK_ALIGN_CENTER);
        g_object_set_data_full(G_OBJECT(sw), "wid", g_strdup(r->wid), g_free);
        g_signal_connect(sw, "state-set", G_CALLBACK(on_row_switch), wp);
        gtk_box_append(GTK_BOX(foot), meta);
        gtk_box_append(GTK_BOX(foot), sw);
        gtk_box_append(GTK_BOX(card), foot);
        gtk_flow_box_append(GTK_FLOW_BOX(flow), card);
    }
    gtk_box_append(GTK_BOX(wp->installed_box), flow);
}

static void on_edit_toggle(GtkToggleButton *btn, gpointer ud) {
    PurrWidgetsPage *wp = (PurrWidgetsPage *)ud;
    wp->edit_mode = gtk_toggle_button_get_active(btn);
    if (wp->edit_mode) gtk_widget_add_css_class(GTK_WIDGET(btn), "active");
    else gtk_widget_remove_css_class(GTK_WIDGET(btn), "active");
    save_conf(wp);
    char ws[256];
    widgets_sock(ws, sizeof(ws));
    purr_ipc_send(ws, wp->edit_mode ? "edit on" : "edit off", NULL, 0);
    toast(wp, wp->edit_mode ? "Edit Mode ON — drag/resize widgets" : "Edit Mode OFF — locked");
}

static void on_anchor_click(GtkButton *btn, gpointer ud) {
    PurrWidgetsPage *wp = (PurrWidgetsPage *)ud;
    WidgetRow *r = find_row(wp, wp->selected_id);
    if (!r) return;
    const char *ak = (const char *)g_object_get_data(G_OBJECT(btn), "ak");
    if (!ak) return;
    g_strlcpy(r->anchor, ak, sizeof(r->anchor));
    if (strcmp(ak, "center") == 0) { r->x = 0; r->y = 0; }
    save_conf(wp);
    sync_inspector(wp);
    ensure_daemon_state(wp);
}

static void on_insp_val(GtkWidget *w, gpointer ud) {
    PurrWidgetsPage *wp = (PurrWidgetsPage *)ud;
    if (wp->suppress_sync) return;
    WidgetRow *r = find_row(wp, wp->selected_id);
    if (!r) return;
    r->x = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(wp->insp_x));
    r->y = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(wp->insp_y));
    r->opacity_pct = (int)gtk_range_get_value(GTK_RANGE(wp->insp_opacity));
    r->scale_x_pct = (int)gtk_range_get_value(GTK_RANGE(wp->insp_sx));
    r->scale_y_pct = (int)gtk_range_get_value(GTK_RANGE(wp->insp_sy));
    r->scale_pct = r->scale_x_pct;
    (void)w;
    save_conf(wp);
    ensure_daemon_state(wp);
}

static gboolean on_click_through(GtkSwitch *sw, gboolean state, gpointer ud) {
    (void)sw;
    PurrWidgetsPage *wp = (PurrWidgetsPage *)ud;
    if (wp->suppress_sync) return FALSE;
    WidgetRow *r = find_row(wp, wp->selected_id);
    if (!r) return FALSE;
    r->click_through = state ? true : false;
    save_conf(wp);
    ensure_daemon_state(wp);
    return FALSE;
}

static void on_remove_widget(GtkButton *btn, gpointer ud) {
    (void)btn;
    PurrWidgetsPage *wp = (PurrWidgetsPage *)ud;
    WidgetRow *r = find_row(wp, wp->selected_id);
    if (!r || !r->is_user) return;
    unlink(r->skin_path);
    wp->selected_id[0] = '\0';
    purr_widgets_page_refresh(wp);
    save_conf(wp);
    ensure_daemon_state(wp);
    toast(wp, "Removed widget");
}

static void import_rmskin_file(PurrWidgetsPage *wp, const char *path) {
    char udir[640], tmpdir[640];
    user_skins_dir(udir, sizeof(udir));
    snprintf(tmpdir, sizeof(tmpdir), "%s/.rmskin_tmp_%ld", udir, (long)getpid());
    g_mkdir_with_parents(tmpdir, 0755);
    char *argv[] = { "unzip", "-o", "-q", (char *)path, "-d", tmpdir, NULL };
    gint rc = -1;
    g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                 NULL, NULL, NULL, NULL, &rc, NULL);
    if (rc != 0) {
        toast(wp, "Failed to unpack .rmskin (install unzip)");
        return;
    }
    char *skins_sub = g_build_filename(tmpdir, "Skins", NULL);
    const char *src = g_file_test(skins_sub, G_FILE_TEST_IS_DIR) ? skins_sub : tmpdir;
    char *cp_argv[] = { "cp", "-rn", (char *)src, udir, NULL };
    g_spawn_sync(NULL, cp_argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                 NULL, NULL, NULL, NULL, NULL, NULL);
    char *rm_argv[] = { "rm", "-rf", tmpdir, NULL };
    g_spawn_sync(NULL, rm_argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL);
    g_free(skins_sub);
    purr_widgets_page_refresh(wp);
    toast(wp, "Imported .rmskin widgets");
}

static void on_import_done(GObject *src, GAsyncResult *res, gpointer ud) {
    PurrWidgetsPage *wp = (PurrWidgetsPage *)ud;
    GFile *gf = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(src), res, NULL);
    if (!gf) return;
    char *p = g_file_get_path(gf);
    if (p) { import_rmskin_file(wp, p); g_free(p); }
    g_object_unref(gf);
}

static void on_import_click(GtkButton *btn, gpointer ud) {
    (void)btn;
    PurrWidgetsPage *wp = (PurrWidgetsPage *)ud;
    GtkFileDialog *dlg = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dlg, "Import Rainmeter Skin (.rmskin / .zip)");
    gtk_file_dialog_open(dlg, wp->parent, NULL, on_import_done, wp);
    g_object_unref(dlg);
}

typedef struct {
    PurrWidgetsPage *wp;
    char url[512];
    char sha[80];
    char id[128];
} CommInstallJob;

static gboolean comm_install_done(gpointer d) {
    CommInstallJob *j = (CommInstallJob *)d;
    purr_widgets_page_refresh(j->wp);
    toast(j->wp, "Installed community widget");
    g_free(j);
    return G_SOURCE_REMOVE;
}

static gpointer comm_install_thread(gpointer d) {
    CommInstallJob *j = (CommInstallJob *)d;
    char dst[640], err[256];
    snprintf(dst, sizeof(dst), "%s/purrallax/%s.rmskin", g_get_user_cache_dir(), j->id);
    if (purr_http_get_to_file(j->url, dst, j->sha, 60, err, sizeof(err))) {
        char udir[640];
        user_skins_dir(udir, sizeof(udir));
        char *argv[] = { "unzip", "-o", "-q", dst, "-d", udir, NULL };
        g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                     NULL, NULL, NULL, NULL, NULL, NULL);
        g_idle_add(comm_install_done, j);
    } else {
        g_free(j);
    }
    return NULL;
}

static void on_comm_install(GtkButton *btn, gpointer ud) {
    PurrWidgetsPage *wp = (PurrWidgetsPage *)ud;
    CommWidget *cw = (CommWidget *)g_object_get_data(G_OBJECT(btn), "cw");
    if (!cw || !cw->download_url[0]) return;
    CommInstallJob *j = g_new0(CommInstallJob, 1);
    j->wp = wp;
    g_strlcpy(j->url, cw->download_url, sizeof(j->url));
    g_strlcpy(j->sha, cw->sha256, sizeof(j->sha));
    g_strlcpy(j->id, cw->id, sizeof(j->id));
    toast(wp, "Downloading widget…");
    g_thread_unref(g_thread_new("cwinst", comm_install_thread, j));
}

static gboolean comm_loaded_idle(gpointer d) {
    PurrWidgetsPage *wp = (PurrWidgetsPage *)d;
    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(wp->comm_box)) != NULL)
        gtk_box_remove(GTK_BOX(wp->comm_box), child);
    GtkWidget *flow = gtk_flow_box_new();
    gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(flow), GTK_SELECTION_NONE);
    gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(flow), 12);
    gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(flow), 12);
    for (guint i = 0; i < wp->comm_items->len; i++) {
        CommWidget *cw = (CommWidget *)wp->comm_items->pdata[i];
        GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        gtk_widget_add_css_class(card, "purr-card");
        gtk_widget_set_size_request(card, 230, -1);
        GtkWidget *in = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        gtk_widget_set_margin_top(in, 12);
        gtk_widget_set_margin_bottom(in, 12);
        gtk_widget_set_margin_start(in, 12);
        gtk_widget_set_margin_end(in, 12);
        GtkWidget *tl = gtk_label_new(cw->title);
        gtk_label_set_xalign(GTK_LABEL(tl), 0);
        gtk_widget_add_css_class(tl, "purr-item-title");
        GtkWidget *au = gtk_label_new(cw->author);
        gtk_label_set_xalign(GTK_LABEL(au), 0);
        gtk_widget_add_css_class(au, "purr-muted");
        GtkWidget *btn = gtk_button_new_with_label("Install");
        gtk_widget_add_css_class(btn, "purr-secondary");
        g_object_set_data(G_OBJECT(btn), "cw", cw);
        g_signal_connect(btn, "clicked", G_CALLBACK(on_comm_install), wp);
        gtk_box_append(GTK_BOX(in), tl);
        gtk_box_append(GTK_BOX(in), au);
        gtk_box_append(GTK_BOX(in), btn);
        gtk_box_append(GTK_BOX(card), in);
        gtk_flow_box_append(GTK_FLOW_BOX(flow), card);
    }
    gtk_box_append(GTK_BOX(wp->comm_box), flow);
    return G_SOURCE_REMOVE;
}

static gpointer comm_fetch_thread(gpointer d) {
    PurrWidgetsPage *wp = (PurrWidgetsPage *)d;
    const char *env_u = g_getenv("PURR_COMMUNITY_WIDGETS_URL");
    const char *url = (env_u && env_u[0]) ? env_u : DEFAULT_WIDGETS_URL;
    GByteArray *buf = g_byte_array_new();
    char err[256];
    if (purr_http_get_to_mem(url, buf, 15, err, sizeof(err)) && buf->len > 0) {
        JsonParser *p = json_parser_new();
        if (json_parser_load_from_data(p, (const char *)buf->data, (gssize)buf->len, NULL)) {
            JsonNode *root = json_parser_get_root(p);
            JsonArray *arr = NULL;
            if (root && JSON_NODE_HOLDS_OBJECT(root)) {
                JsonObject *o = json_node_get_object(root);
                if (json_object_has_member(o, "widgets")) arr = json_object_get_array_member(o, "widgets");
                else if (json_object_has_member(o, "items")) arr = json_object_get_array_member(o, "items");
            } else if (root && JSON_NODE_HOLDS_ARRAY(root)) {
                arr = json_node_get_array(root);
            }
            if (arr) {
                g_ptr_array_set_size(wp->comm_items, 0);
                guint n = json_array_get_length(arr);
                for (guint i = 0; i < n; i++) {
                    JsonObject *wo = json_array_get_object_element(arr, i);
                    if (!wo) continue;
                    CommWidget *cw = g_new0(CommWidget, 1);
                    if (json_object_has_member(wo, "id")) g_strlcpy(cw->id, json_object_get_string_member(wo, "id"), sizeof(cw->id));
                    if (json_object_has_member(wo, "title")) g_strlcpy(cw->title, json_object_get_string_member(wo, "title"), sizeof(cw->title));
                    if (json_object_has_member(wo, "author")) g_strlcpy(cw->author, json_object_get_string_member(wo, "author"), sizeof(cw->author));
                    if (json_object_has_member(wo, "download_url")) g_strlcpy(cw->download_url, json_object_get_string_member(wo, "download_url"), sizeof(cw->download_url));
                    if (json_object_has_member(wo, "sha256")) g_strlcpy(cw->sha256, json_object_get_string_member(wo, "sha256"), sizeof(cw->sha256));
                    if (cw->id[0] && cw->title[0]) g_ptr_array_add(wp->comm_items, cw);
                    else g_free(cw);
                }
            }
        }
        g_object_unref(p);
    }
    g_byte_array_free(buf, TRUE);
    g_idle_add(comm_loaded_idle, wp);
    return NULL;
}

static void on_view_seg(const char *val, void *ud) {
    PurrWidgetsPage *wp = (PurrWidgetsPage *)ud;
    if (strcmp(val, "Community") == 0) {
        gtk_stack_set_visible_child_name(GTK_STACK(wp->view_stack), "community");
        if (!wp->comm_loaded) {
            wp->comm_loaded = true;
            g_thread_unref(g_thread_new("cwfetch", comm_fetch_thread, wp));
        }
    } else {
        gtk_stack_set_visible_child_name(GTK_STACK(wp->view_stack), "installed");
    }
}

PurrWidgetsPage *purr_widgets_page_new(GtkWindow *parent, PurrToastFn toast_cb, void *toast_ud) {
    PurrWidgetsPage *wp = g_new0(PurrWidgetsPage, 1);
    wp->parent = parent;
    wp->toast_cb = toast_cb;
    wp->toast_ud = toast_ud;
    wp->rows = g_ptr_array_new_with_free_func(g_free);
    wp->comm_items = g_ptr_array_new_with_free_func(g_free);
    wp->thumb_pics = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

    wp->root = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    GtkWidget *center = gtk_box_new(GTK_ORIENTATION_VERTICAL, 16);
    gtk_widget_set_hexpand(center, TRUE);
    gtk_widget_set_margin_top(center, 6);
    gtk_widget_set_margin_bottom(center, 20);
    gtk_widget_set_margin_start(center, 28);
    gtk_widget_set_margin_end(center, 28);

    GtkWidget *hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget *title = gtk_label_new("Widgets");
    gtk_label_set_xalign(GTK_LABEL(title), 0);
    gtk_widget_set_hexpand(title, TRUE);
    gtk_widget_add_css_class(title, "purr-page-title");
    const char *tabs[] = { "Installed", "Community" };
    GtkWidget *seg = purr_seg_new(tabs, 2, "Installed", on_view_seg, wp);
    wp->edit_btn = gtk_toggle_button_new_with_label("Edit Mode");
    gtk_widget_add_css_class(wp->edit_btn, "purr-w-edit");
    g_signal_connect(wp->edit_btn, "toggled", G_CALLBACK(on_edit_toggle), wp);
    GtkWidget *imp = gtk_button_new_with_label("Import .rmskin");
    gtk_widget_add_css_class(imp, "purr-secondary");
    g_signal_connect(imp, "clicked", G_CALLBACK(on_import_click), wp);
    gtk_box_append(GTK_BOX(hdr), title);
    gtk_box_append(GTK_BOX(hdr), seg);
    gtk_box_append(GTK_BOX(hdr), wp->edit_btn);
    gtk_box_append(GTK_BOX(hdr), imp);
    gtk_box_append(GTK_BOX(center), hdr);

    wp->view_stack = gtk_stack_new();
    gtk_widget_set_vexpand(wp->view_stack, TRUE);

    GtkWidget *sc1 = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sc1), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    wp->installed_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sc1), wp->installed_box);
    gtk_stack_add_named(GTK_STACK(wp->view_stack), sc1, "installed");

    GtkWidget *sc2 = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sc2), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    wp->comm_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    GtkWidget *loading = gtk_label_new("Loading community widgets…");
    gtk_widget_add_css_class(loading, "purr-muted");
    gtk_box_append(GTK_BOX(wp->comm_box), loading);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sc2), wp->comm_box);
    gtk_stack_add_named(GTK_STACK(wp->view_stack), sc2, "community");

    gtk_box_append(GTK_BOX(center), wp->view_stack);
    gtk_box_append(GTK_BOX(wp->root), center);

    /* Right inspector */
    wp->insp_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_size_request(wp->insp_box, 300, -1);
    gtk_widget_add_css_class(wp->insp_box, "purr-inspector");
    GtkWidget *in = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_top(in, 18);
    gtk_widget_set_margin_bottom(in, 18);
    gtk_widget_set_margin_start(in, 20);
    gtk_widget_set_margin_end(in, 20);

    GtkWidget *pf = gtk_frame_new(NULL);
    gtk_widget_add_css_class(pf, "purr-checker");
    gtk_widget_set_size_request(pf, 260, 140);
    wp->insp_pic = gtk_picture_new();
    gtk_picture_set_content_fit(GTK_PICTURE(wp->insp_pic), GTK_CONTENT_FIT_CONTAIN);
    gtk_frame_set_child(GTK_FRAME(pf), wp->insp_pic);
    gtk_box_append(GTK_BOX(in), pf);

    wp->insp_title = gtk_label_new("Select a widget");
    gtk_label_set_xalign(GTK_LABEL(wp->insp_title), 0);
    gtk_widget_add_css_class(wp->insp_title, "purr-brand");
    wp->insp_group = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(wp->insp_group), 0);
    gtk_widget_add_css_class(wp->insp_group, "purr-muted");
    gtk_box_append(GTK_BOX(in), wp->insp_title);
    gtk_box_append(GTK_BOX(in), wp->insp_group);

    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 4);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 4);
    for (int i = 0; i < 9; i++) {
        GtkWidget *ab = gtk_button_new_with_label(ANCHOR_LABELS[i]);
        gtk_widget_add_css_class(ab, "purr-w-anchor");
        g_object_set_data(G_OBJECT(ab), "ak", (gpointer)ANCHOR_KEYS[i]);
        g_signal_connect(ab, "clicked", G_CALLBACK(on_anchor_click), wp);
        gtk_grid_attach(GTK_GRID(grid), ab, i % 3, i / 3, 1, 1);
        wp->anchor_btns[i] = ab;
    }
    gtk_box_append(GTK_BOX(in), grid);

    GtkWidget *pos = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    wp->insp_x = gtk_spin_button_new_with_range(-4000, 4000, 1);
    wp->insp_y = gtk_spin_button_new_with_range(-4000, 4000, 1);
    g_signal_connect(wp->insp_x, "value-changed", G_CALLBACK(on_insp_val), wp);
    g_signal_connect(wp->insp_y, "value-changed", G_CALLBACK(on_insp_val), wp);
    gtk_box_append(GTK_BOX(pos), gtk_label_new("X"));
    gtk_box_append(GTK_BOX(pos), wp->insp_x);
    gtk_box_append(GTK_BOX(pos), gtk_label_new("Y"));
    gtk_box_append(GTK_BOX(pos), wp->insp_y);
    gtk_box_append(GTK_BOX(in), pos);

    wp->insp_opacity = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 10, 100, 1);
    gtk_widget_add_css_class(wp->insp_opacity, "purr-slider");
    g_signal_connect(wp->insp_opacity, "value-changed", G_CALLBACK(on_insp_val), wp);
    gtk_box_append(GTK_BOX(in), gtk_label_new("Opacity"));
    gtk_box_append(GTK_BOX(in), wp->insp_opacity);

    wp->insp_sx = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 50, 400, 1);
    wp->insp_sy = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 50, 400, 1);
    gtk_widget_add_css_class(wp->insp_sx, "purr-slider");
    gtk_widget_add_css_class(wp->insp_sy, "purr-slider");
    g_signal_connect(wp->insp_sx, "value-changed", G_CALLBACK(on_insp_val), wp);
    g_signal_connect(wp->insp_sy, "value-changed", G_CALLBACK(on_insp_val), wp);
    gtk_box_append(GTK_BOX(in), gtk_label_new("Width Scale %"));
    gtk_box_append(GTK_BOX(in), wp->insp_sx);
    gtk_box_append(GTK_BOX(in), gtk_label_new("Height Scale %"));
    gtk_box_append(GTK_BOX(in), wp->insp_sy);

    GtkWidget *crow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *cl = gtk_label_new("Click-through");
    gtk_label_set_xalign(GTK_LABEL(cl), 0);
    gtk_widget_set_hexpand(cl, TRUE);
    wp->insp_click = gtk_switch_new();
    gtk_widget_add_css_class(wp->insp_click, "purr-switch");
    g_signal_connect(wp->insp_click, "state-set", G_CALLBACK(on_click_through), wp);
    gtk_box_append(GTK_BOX(crow), cl);
    gtk_box_append(GTK_BOX(crow), wp->insp_click);
    gtk_box_append(GTK_BOX(in), crow);

    wp->insp_remove = gtk_button_new_with_label("Remove Widget");
    gtk_widget_add_css_class(wp->insp_remove, "purr-danger");
    gtk_widget_set_sensitive(wp->insp_remove, FALSE);
    g_signal_connect(wp->insp_remove, "clicked", G_CALLBACK(on_remove_widget), wp);
    gtk_box_append(GTK_BOX(in), wp->insp_remove);

    gtk_box_append(GTK_BOX(wp->insp_box), in);
    gtk_box_append(GTK_BOX(wp->root), wp->insp_box);

    purr_widgets_page_refresh(wp);
    return wp;
}

void purr_widgets_page_free(PurrWidgetsPage *wp) {
    if (!wp) return;
    g_ptr_array_free(wp->rows, TRUE);
    g_ptr_array_free(wp->comm_items, TRUE);
    g_hash_table_destroy(wp->thumb_pics);
    g_free(wp);
}

GtkWidget *purr_widgets_page_widget(PurrWidgetsPage *wp) { return wp->root; }

void purr_widgets_page_refresh(PurrWidgetsPage *wp) {
    load_all_rows(wp);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(wp->edit_btn), wp->edit_mode);
    if (wp->edit_mode) gtk_widget_add_css_class(wp->edit_btn, "active");
    else gtk_widget_remove_css_class(wp->edit_btn, "active");
    rebuild_installed_grid(wp);
    sync_inspector(wp);
}
