/* SPDX-License-Identifier: MIT
 * Purrallax Studio — pure C11 GTK4 / libadwaita desktop app.
 * Replaces purrallax_ui.py + purrallax_widgets_ui.py + purrallax_ctl.py completely.
 */
#define _GNU_SOURCE
#include "purr_config.h"
#include "purr_ipc.h"
#include "purr_style.h"
#include "purr_widgets_page.h"

#include <adwaita.h>
#include <curl/curl.h>
#include <dirent.h>
#include <gtk/gtk.h>
#include <json-glib/json-glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    char id[256];
    char title[128];
    char kind[16]; /* video | parallax | static */
    char media[1024];
    char depth[1024];
} LibItem;

typedef struct {
    char id[128];
    char title[128];
    char author[128];
    char kind[32];
    char thumb_url[512];
    char media_url[512];
    char filename[256];
    char sha256[80];
} CommItem;

typedef struct {
    AdwApplication *app;
    GtkWindow *win;
    AdwToastOverlay *toasts;
    GtkWidget *stack;
    GtkWidget *nav_btns[4];
    GtkWidget *nav_icos[4];
    PurrConfig cfg;
    PurrDisplay displays[PURR_MAX_DISPLAYS];
    int num_displays;

    /* Library */
    GPtrArray *items; /* LibItem* */
    LibItem *selected;
    GtkWidget *lib_grid;
    GtkWidget *lib_count;
    GtkWidget *insp_pic;
    GtkWidget *insp_title;
    GtkWidget *insp_kind;
    GtkWidget *apply_btn;
    GtkWidget *pause_btn;
    GtkWidget *remove_btn;
    GtkWidget *depth_scale;
    GtkWidget *speed_scale;
    GtkWidget *depth_val;
    GtkWidget *speed_val;
    bool paused;
    bool busy_apply;

    /* Community */
    GPtrArray *comm_items; /* CommItem* */
    GtkWidget *comm_grid;
    bool comm_loaded;

    /* Settings */
    GtkWidget *folder_lbl;
    GtkWidget *blur_switch;
    GtkWidget *blur_row;
    bool syncing_ap;

    /* Widgets */
    PurrWidgetsPage *widgets_page;
} Studio;

static const char *NAV_KEYS[4]   = { "library", "community", "widgets", "settings" };
static const char *NAV_LABELS[4] = { "Library", "Community", "Widgets", "Settings" };

static void show_toast(const char *msg, void *ud) {
    Studio *st = (Studio *)ud;
    if (!st->toasts || !msg) return;
    AdwToast *t = adw_toast_new(msg);
    adw_toast_set_timeout(t, 2);
    adw_toast_overlay_add_toast(st->toasts, t);
}

static void thumb_cache_path(const char *media, char *out, size_t sz) {
    char dir[512];
    snprintf(dir, sizeof(dir), "%s/purrallax/thumbs", g_get_user_cache_dir());
    g_mkdir_with_parents(dir, 0755);
    char *hex = g_compute_checksum_for_string(G_CHECKSUM_SHA256, media, -1);
    snprintf(out, sz, "%s/%.16s.jpg", dir, hex ? hex : "0000000000000000");
    g_free(hex);
}

static void sync_apply_btn(Studio *st) {
    if (st->busy_apply) {
        gtk_widget_set_sensitive(st->apply_btn, FALSE);
        gtk_button_set_label(GTK_BUTTON(st->apply_btn), "Applying…");
        return;
    }
    if (!st->selected) {
        gtk_widget_set_sensitive(st->apply_btn, FALSE);
        gtk_button_set_label(GTK_BUTTON(st->apply_btn), "Apply");
        return;
    }
    bool is_applied = false;
    if (st->cfg.display_connector[0]) {
        const PurrDisplayAssign *a = (const PurrDisplayAssign *)g_hash_table_lookup(st->cfg.display_assignments, st->cfg.display_connector);
        if (a && strcmp(a->media, st->selected->media) == 0) is_applied = true;
    } else if (strcmp(st->cfg.last_media, st->selected->media) == 0) {
        is_applied = true;
    }
    gtk_widget_set_sensitive(st->apply_btn, !is_applied);
    gtk_button_set_label(GTK_BUTTON(st->apply_btn), is_applied ? "Applied" : "Apply");
}

static void on_lib_click(GtkButton *btn, gpointer ud) {
    Studio *st = (Studio *)ud;
    LibItem *it = (LibItem *)g_object_get_data(G_OBJECT(btn), "item");
    if (!it) return;
    st->selected = it;
    gtk_label_set_text(GTK_LABEL(st->insp_title), it->title);
    gtk_label_set_text(GTK_LABEL(st->insp_kind),
                       strcmp(it->kind, "video") == 0 ? "Video" : (strcmp(it->kind, "parallax") == 0 ? "Parallax" : "Static"));
    gtk_widget_set_sensitive(st->remove_btn, TRUE);
    char tp[640];
    thumb_cache_path(it->media, tp, sizeof(tp));
    GdkTexture *tex = purr_texture_from_file(g_file_test(tp, G_FILE_TEST_IS_REGULAR) ? tp : it->media, 260, 152);
    gtk_picture_set_paintable(GTK_PICTURE(st->insp_pic), GDK_PAINTABLE(tex));
    if (tex) g_object_unref(tex);
    sync_apply_btn(st);
}

typedef struct {
    Studio *st;
    char media[1024];
    char thumb[640];
    GtkPicture *pic;
} ThumbJob;

static gboolean thumb_done_idle(gpointer d) {
    ThumbJob *j = (ThumbJob *)d;
    GdkTexture *tex = purr_texture_from_file(j->thumb, 240, 140);
    if (tex && j->pic && GTK_IS_PICTURE(j->pic)) {
        gtk_picture_set_paintable(j->pic, GDK_PAINTABLE(tex));
        if (j->st->selected && strcmp(j->st->selected->media, j->media) == 0)
            gtk_picture_set_paintable(GTK_PICTURE(j->st->insp_pic), GDK_PAINTABLE(tex));
    }
    if (tex) g_object_unref(tex);
    if (j->pic) g_object_unref(j->pic);
    g_free(j);
    return G_SOURCE_REMOVE;
}

static gpointer thumb_thread(gpointer d) {
    ThumbJob *j = (ThumbJob *)d;
    char *argv[] = {
        "ffmpeg", "-y", "-hide_banner", "-loglevel", "error",
        "-i", j->media, "-frames:v", "1", "-vf", "scale=480:-2", j->thumb, NULL
    };
    g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                 NULL, NULL, NULL, NULL, NULL, NULL);
    g_idle_add(thumb_done_idle, j);
    return NULL;
}

static void refresh_library(Studio *st) {
    g_ptr_array_set_size(st->items, 0);
    st->selected = NULL;
    g_mkdir_with_parents(st->cfg.wallpaper_dir, 0755);
    DIR *d = opendir(st->cfg.wallpaper_dir);
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (de->d_name[0] == '.') continue;
            if (strstr(de->d_name, "_depth.")) continue;
            char *full = g_build_filename(st->cfg.wallpaper_dir, de->d_name, NULL);
            if (!g_file_test(full, G_FILE_TEST_IS_REGULAR)) { g_free(full); continue; }
            bool is_v = purr_is_video_ext(full);
            bool is_i = purr_is_image_ext(full);
            if (!is_v && !is_i) { g_free(full); continue; }
            LibItem *it = g_new0(LibItem, 1);
            g_strlcpy(it->media, full, sizeof(it->media));
            g_strlcpy(it->id, de->d_name, sizeof(it->id));
            g_strlcpy(it->title, de->d_name, sizeof(it->title));
            char *dot = strrchr(it->title, '.');
            if (dot) *dot = '\0';
            if (is_v) g_strlcpy(it->kind, "video", sizeof(it->kind));
            else g_strlcpy(it->kind, "static", sizeof(it->kind));
            g_ptr_array_add(st->items, it);
            g_free(full);
        }
        closedir(d);
    }

    char cnt[64];
    snprintf(cnt, sizeof(cnt), "%u items", st->items->len);
    gtk_label_set_text(GTK_LABEL(st->lib_count), cnt);

    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(st->lib_grid)) != NULL)
        gtk_box_remove(GTK_BOX(st->lib_grid), child);

    GtkWidget *flow = gtk_flow_box_new();
    gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(flow), GTK_SELECTION_NONE);
    gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(flow), 14);
    gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(flow), 14);
    gtk_flow_box_set_min_children_per_line(GTK_FLOW_BOX(flow), 2);
    gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(flow), 4);

    for (guint i = 0; i < st->items->len; i++) {
        LibItem *it = (LibItem *)st->items->pdata[i];
        GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        gtk_widget_set_size_request(col, 220, -1);

        GtkWidget *frame = gtk_frame_new(NULL);
        gtk_widget_add_css_class(frame, "purr-thumb-frame");
        gtk_widget_set_size_request(frame, 220, 128);
        gtk_widget_set_overflow(frame, GTK_OVERFLOW_HIDDEN);
        GtkWidget *pic = gtk_picture_new();
        gtk_picture_set_content_fit(GTK_PICTURE(pic), GTK_CONTENT_FIT_COVER);
        gtk_widget_set_size_request(pic, 220, 128);
        gtk_frame_set_child(GTK_FRAME(frame), pic);

        char tp[640];
        thumb_cache_path(it->media, tp, sizeof(tp));
        if (g_file_test(tp, G_FILE_TEST_IS_REGULAR)) {
            GdkTexture *tex = purr_texture_from_file(tp, 240, 140);
            if (tex) { gtk_picture_set_paintable(GTK_PICTURE(pic), GDK_PAINTABLE(tex)); g_object_unref(tex); }
        } else if (strcmp(it->kind, "video") == 0) {
            ThumbJob *j = g_new0(ThumbJob, 1);
            j->st = st;
            g_strlcpy(j->media, it->media, sizeof(j->media));
            g_strlcpy(j->thumb, tp, sizeof(j->thumb));
            j->pic = GTK_PICTURE(g_object_ref(pic));
            g_thread_unref(g_thread_new("thumb", thumb_thread, j));
        } else {
            GdkTexture *tex = purr_texture_from_file(it->media, 240, 140);
            if (tex) { gtk_picture_set_paintable(GTK_PICTURE(pic), GDK_PAINTABLE(tex)); g_object_unref(tex); }
        }

        GtkWidget *btn = gtk_button_new();
        gtk_widget_add_css_class(btn, "purr-row-hit");
        gtk_button_set_child(GTK_BUTTON(btn), frame);
        g_object_set_data(G_OBJECT(btn), "item", it);
        g_signal_connect(btn, "clicked", G_CALLBACK(on_lib_click), st);

        GtkWidget *tl = gtk_label_new(it->title);
        gtk_label_set_xalign(GTK_LABEL(tl), 0);
        gtk_label_set_ellipsize(GTK_LABEL(tl), PANGO_ELLIPSIZE_END);
        gtk_widget_add_css_class(tl, "purr-item-title");
        GtkWidget *ml = gtk_label_new(strcmp(it->kind, "video") == 0 ? "Video" : "Static");
        gtk_label_set_xalign(GTK_LABEL(ml), 0);
        gtk_widget_add_css_class(ml, "purr-item-meta");

        gtk_box_append(GTK_BOX(col), btn);
        gtk_box_append(GTK_BOX(col), tl);
        gtk_box_append(GTK_BOX(col), ml);
        gtk_flow_box_append(GTK_FLOW_BOX(flow), col);
    }
    gtk_box_append(GTK_BOX(st->lib_grid), flow);
    sync_apply_btn(st);
}

typedef struct {
    Studio *st;
    char media[1024];
    char depth[1024];
    char kind[16];
    char title[128];
    bool ok;
    char err[256];
} ApplyJob;

static gboolean apply_done_idle(gpointer d) {
    ApplyJob *j = (ApplyJob *)d;
    j->st->busy_apply = false;
    if (j->ok) {
        j->st->paused = false;
        gtk_button_set_label(GTK_BUTTON(j->st->pause_btn), "Pause");
        char msg[200];
        snprintf(msg, sizeof(msg), "Applied %s", j->title);
        show_toast(msg, j->st);
    } else {
        show_toast(j->err[0] ? j->err : "Apply failed", j->st);
    }
    sync_apply_btn(j->st);
    g_free(j);
    return G_SOURCE_REMOVE;
}

static gpointer apply_thread(gpointer d) {
    ApplyJob *j = (ApplyJob *)d;
    j->ok = purr_apply_item_headless(&j->st->cfg, j->media, j->depth, j->kind, NULL, j->err, sizeof(j->err));
    g_idle_add(apply_done_idle, j);
    return NULL;
}

static void on_apply_click(GtkButton *btn, gpointer ud) {
    (void)btn;
    Studio *st = (Studio *)ud;
    if (!st->selected || st->busy_apply) return;
    st->busy_apply = true;
    sync_apply_btn(st);
    ApplyJob *j = g_new0(ApplyJob, 1);
    j->st = st;
    g_strlcpy(j->media, st->selected->media, sizeof(j->media));
    g_strlcpy(j->depth, st->selected->depth, sizeof(j->depth));
    g_strlcpy(j->kind, st->selected->kind, sizeof(j->kind));
    g_strlcpy(j->title, st->selected->title, sizeof(j->title));
    g_thread_unref(g_thread_new("apply", apply_thread, j));
}

static void on_pause_click(GtkButton *btn, gpointer ud) {
    (void)btn;
    Studio *st = (Studio *)ud;
    if (purr_ipc_count_active() == 0) { show_toast("Apply a wallpaper first", st); return; }
    st->paused = !st->paused;
    char resp[256];
    if (purr_ipc_broadcast(st->paused ? "pause" : "resume", resp, sizeof(resp))) {
        gtk_button_set_label(GTK_BUTTON(st->pause_btn), st->paused ? "Resume" : "Pause");
        show_toast(st->paused ? "Wallpaper paused" : "Wallpaper resumed", st);
    } else {
        st->paused = !st->paused;
        show_toast("Failed to toggle pause", st);
    }
}

static void on_remove_click(GtkButton *btn, gpointer ud) {
    (void)btn;
    Studio *st = (Studio *)ud;
    if (!st->selected) return;
    if (strcmp(st->cfg.last_media, st->selected->media) == 0) {
        purr_ipc_broadcast("pause", NULL, 0);
        st->cfg.last_media[0] = '\0';
        purr_cfg_save(&st->cfg);
    }
    unlink(st->selected->media);
    char msg[200];
    snprintf(msg, sizeof(msg), "Removed %s", st->selected->title);
    refresh_library(st);
    show_toast(msg, st);
}

static void on_add_done(GObject *src, GAsyncResult *res, gpointer ud) {
    Studio *st = (Studio *)ud;
    GFile *gf = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(src), res, NULL);
    if (!gf) return;
    char *p = g_file_get_path(gf);
    if (p) {
        char *bn = g_path_get_basename(p);
        char *dst = g_build_filename(st->cfg.wallpaper_dir, bn, NULL);
        char *argv[] = { "cp", "-n", p, dst, NULL };
        g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL);
        g_free(dst); g_free(bn); g_free(p);
        refresh_library(st);
        show_toast("Added wallpaper to library", st);
    }
    g_object_unref(gf);
}

static void on_add_click(GtkButton *btn, gpointer ud) {
    (void)btn;
    Studio *st = (Studio *)ud;
    GtkFileDialog *dlg = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dlg, "Add wallpaper");
    gtk_file_dialog_open(dlg, st->win, NULL, on_add_done, st);
    g_object_unref(dlg);
}

static void on_stop_quit(GtkButton *btn, gpointer ud) {
    (void)btn;
    Studio *st = (Studio *)ud;
    purr_daemon_stop_all(true);
    g_application_quit(G_APPLICATION(st->app));
}

static void on_depth_speed(GtkRange *range, gpointer ud) {
    Studio *st = (Studio *)ud;
    const char *key = (const char *)g_object_get_data(G_OBJECT(range), "key");
    int v = (int)gtk_range_get_value(range);
    char lb[16], cmd[64];
    snprintf(lb, sizeof(lb), "%d", v);
    if (strcmp(key, "depth") == 0) {
        st->cfg.depth = v;
        gtk_label_set_text(GTK_LABEL(st->depth_val), lb);
    } else {
        st->cfg.speed = v;
        gtk_label_set_text(GTK_LABEL(st->speed_val), lb);
    }
    purr_cfg_save(&st->cfg);
    snprintf(cmd, sizeof(cmd), "config %s %d", key, v);
    purr_ipc_broadcast(cmd, NULL, 0);
}

/* ---------------- Community ---------------- */

typedef struct {
    Studio *st;
    CommItem item;
    bool ok;
    char err[256];
} CommDlJob;

static gboolean comm_dl_done(gpointer d) {
    CommDlJob *j = (CommDlJob *)d;
    if (j->ok) { refresh_library(j->st); show_toast("Downloaded to Library", j->st); }
    else show_toast(j->err[0] ? j->err : "Download failed", j->st);
    g_free(j);
    return G_SOURCE_REMOVE;
}

static gpointer comm_dl_thread(gpointer d) {
    CommDlJob *j = (CommDlJob *)d;
    char *dst = g_build_filename(j->st->cfg.wallpaper_dir, j->item.filename, NULL);
    j->ok = purr_http_get_to_file(j->item.media_url, dst, j->item.sha256, 90, j->err, sizeof(j->err));
    g_free(dst);
    g_idle_add(comm_dl_done, j);
    return NULL;
}

static void on_comm_dl_click(GtkButton *btn, gpointer ud) {
    Studio *st = (Studio *)ud;
    CommItem *ci = (CommItem *)g_object_get_data(G_OBJECT(btn), "ci");
    if (!ci || !ci->media_url[0]) return;
    CommDlJob *j = g_new0(CommDlJob, 1);
    j->st = st;
    j->item = *ci;
    show_toast("Downloading wallpaper…", st);
    g_thread_unref(g_thread_new("cdl", comm_dl_thread, j));
}

static gboolean comm_wall_idle(gpointer d) {
    Studio *st = (Studio *)d;
    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(st->comm_grid)) != NULL)
        gtk_box_remove(GTK_BOX(st->comm_grid), child);
    GtkWidget *flow = gtk_flow_box_new();
    gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(flow), GTK_SELECTION_NONE);
    gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(flow), 12);
    gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(flow), 12);
    for (guint i = 0; i < st->comm_items->len; i++) {
        CommItem *ci = (CommItem *)st->comm_items->pdata[i];
        GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        gtk_widget_add_css_class(card, "purr-card");
        gtk_widget_set_size_request(card, 230, -1);
        GtkWidget *in = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        gtk_widget_set_margin_top(in, 12);
        gtk_widget_set_margin_bottom(in, 12);
        gtk_widget_set_margin_start(in, 12);
        gtk_widget_set_margin_end(in, 12);
        GtkWidget *tl = gtk_label_new(ci->title);
        gtk_label_set_xalign(GTK_LABEL(tl), 0);
        gtk_label_set_ellipsize(GTK_LABEL(tl), PANGO_ELLIPSIZE_END);
        gtk_widget_add_css_class(tl, "purr-item-title");
        GtkWidget *au = gtk_label_new(ci->author);
        gtk_label_set_xalign(GTK_LABEL(au), 0);
        gtk_widget_add_css_class(au, "purr-muted");
        GtkWidget *dl = gtk_button_new_with_label("Download");
        gtk_widget_add_css_class(dl, "purr-secondary");
        g_object_set_data(G_OBJECT(dl), "ci", ci);
        g_signal_connect(dl, "clicked", G_CALLBACK(on_comm_dl_click), st);
        gtk_box_append(GTK_BOX(in), tl);
        gtk_box_append(GTK_BOX(in), au);
        gtk_box_append(GTK_BOX(in), dl);
        gtk_box_append(GTK_BOX(card), in);
        gtk_flow_box_append(GTK_FLOW_BOX(flow), card);
    }
    gtk_box_append(GTK_BOX(st->comm_grid), flow);
    return G_SOURCE_REMOVE;
}

static gpointer comm_wall_thread(gpointer d) {
    Studio *st = (Studio *)d;
    GByteArray *buf = g_byte_array_new();
    char err[256];
    if (purr_http_get_to_mem(st->cfg.community_url, buf, 15, err, sizeof(err)) && buf->len > 0) {
        JsonParser *p = json_parser_new();
        if (json_parser_load_from_data(p, (const char *)buf->data, (gssize)buf->len, NULL)) {
            JsonNode *root = json_parser_get_root(p);
            JsonArray *arr = NULL;
            if (root && JSON_NODE_HOLDS_OBJECT(root)) {
                JsonObject *o = json_node_get_object(root);
                if (json_object_has_member(o, "items")) arr = json_object_get_array_member(o, "items");
                else if (json_object_has_member(o, "wallpapers")) arr = json_object_get_array_member(o, "wallpapers");
            } else if (root && JSON_NODE_HOLDS_ARRAY(root)) {
                arr = json_node_get_array(root);
            }
            if (arr) {
                g_ptr_array_set_size(st->comm_items, 0);
                guint n = json_array_get_length(arr);
                for (guint i = 0; i < n; i++) {
                    JsonObject *wo = json_array_get_object_element(arr, i);
                    if (!wo) continue;
                    CommItem *ci = g_new0(CommItem, 1);
                    if (json_object_has_member(wo, "id")) g_strlcpy(ci->id, json_object_get_string_member(wo, "id"), sizeof(ci->id));
                    if (json_object_has_member(wo, "title")) g_strlcpy(ci->title, json_object_get_string_member(wo, "title"), sizeof(ci->title));
                    if (json_object_has_member(wo, "author")) g_strlcpy(ci->author, json_object_get_string_member(wo, "author"), sizeof(ci->author));
                    if (json_object_has_member(wo, "media_url")) g_strlcpy(ci->media_url, json_object_get_string_member(wo, "media_url"), sizeof(ci->media_url));
                    if (json_object_has_member(wo, "media_filename")) g_strlcpy(ci->filename, json_object_get_string_member(wo, "media_filename"), sizeof(ci->filename));
                    if (json_object_has_member(wo, "sha256")) g_strlcpy(ci->sha256, json_object_get_string_member(wo, "sha256"), sizeof(ci->sha256));
                    if (!ci->filename[0] && ci->id[0]) snprintf(ci->filename, sizeof(ci->filename), "%s.mp4", ci->id);
                    if (ci->title[0] && ci->media_url[0]) g_ptr_array_add(st->comm_items, ci);
                    else g_free(ci);
                }
            }
        }
        g_object_unref(p);
    }
    g_byte_array_free(buf, TRUE);
    g_idle_add(comm_wall_idle, st);
    return NULL;
}

/* ---------------- Settings callbacks ---------------- */

static void on_fit_seg(const char *val, void *ud) {
    Studio *st = (Studio *)ud;
    g_strlcpy(st->cfg.fit, val, sizeof(st->cfg.fit));
    purr_cfg_save(&st->cfg);
    char *lo = g_ascii_strdown(val, -1);
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "config fit %s", lo);
    purr_ipc_broadcast(cmd, NULL, 0);
    g_free(lo);
    show_toast("Updated fit mode", st);
}

static void on_arr_seg(const char *val, void *ud) {
    Studio *st = (Studio *)ud;
    g_strlcpy(st->cfg.arrangement, val, sizeof(st->cfg.arrangement));
    purr_cfg_save(&st->cfg);
    purr_cfg_write_display_conf(&st->cfg);
    show_toast("Updated arrangement", st);
}

static void on_fps_seg(const char *val, void *ud) {
    Studio *st = (Studio *)ud;
    g_strlcpy(st->cfg.fps_cap, val, sizeof(st->cfg.fps_cap));
    purr_cfg_save(&st->cfg);
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "config fps %s", strcmp(val, "Auto") == 0 ? "0" : val);
    purr_ipc_broadcast(cmd, NULL, 0);
    show_toast("Updated frame rate cap", st);
}

static void on_display_dd(GObject *obj, GParamSpec *ps, gpointer ud) {
    (void)ps;
    Studio *st = (Studio *)ud;
    guint sel = gtk_drop_down_get_selected(GTK_DROP_DOWN(obj));
    if (sel == 0 || (int)sel - 1 >= st->num_displays) {
        st->cfg.display_idx = -1;
        st->cfg.display_connector[0] = '\0';
    } else {
        st->cfg.display_idx = (int)sel - 1;
        g_strlcpy(st->cfg.display_connector, st->displays[sel - 1].connector, sizeof(st->cfg.display_connector));
    }
    purr_cfg_save(&st->cfg);
    purr_cfg_write_display_conf(&st->cfg);
    sync_apply_btn(st);
}

static void sync_blur_sensitivity(Studio *st) {
    bool trans = st->cfg.translucent_bars;
    gtk_widget_set_sensitive(st->blur_switch, trans);
    gtk_widget_set_opacity(st->blur_row, trans ? 1.0 : 0.45);
    if (!trans && gtk_switch_get_active(GTK_SWITCH(st->blur_switch))) {
        st->syncing_ap = true;
        gtk_switch_set_active(GTK_SWITCH(st->blur_switch), FALSE);
        st->syncing_ap = false;
    }
}

static gboolean on_setting_toggle(GtkSwitch *sw, gboolean state, gpointer ud) {
    Studio *st = (Studio *)ud;
    if (st->syncing_ap) return FALSE;
    const char *key = (const char *)g_object_get_data(G_OBJECT(sw), "key");
    if (!key) return FALSE;
    bool b = state ? true : false;
    if (strcmp(key, "pause_fullscreen") == 0) { st->cfg.pause_fullscreen = b; purr_ipc_broadcast(b ? "policy fullscreen on" : "policy fullscreen off", NULL, 0); }
    else if (strcmp(key, "pause_covered") == 0) { st->cfg.pause_covered = b; purr_ipc_broadcast(b ? "policy occluded on" : "policy occluded off", NULL, 0); }
    else if (strcmp(key, "pause_battery") == 0) { st->cfg.pause_battery = b; purr_ipc_broadcast(b ? "policy battery on" : "policy battery off", NULL, 0); }
    else if (strcmp(key, "pause_locked") == 0) { st->cfg.pause_locked = b; purr_ipc_broadcast(b ? "policy locked on" : "policy locked off", NULL, 0); }
    else if (strcmp(key, "static_fallback") == 0) {
        st->cfg.static_fallback = b;
        if (!b) purr_restore_orig_gnome_bg(&st->cfg);
        else purr_apply_multi_static_bg(&st->cfg);
    } else if (strcmp(key, "downscale_1080p") == 0) {
        st->cfg.downscale_1080p = b;
    } else if (strcmp(key, "autostart") == 0) {
        st->cfg.autostart = b;
        purr_cfg_sync_autostart(b);
    } else if (strcmp(key, "translucent_bars") == 0) {
        st->cfg.translucent_bars = b;
        if (!b) st->cfg.dynamic_blur = false;
        sync_blur_sensitivity(st);
        purr_push_bars_ipc(&st->cfg);
    } else if (strcmp(key, "dynamic_blur") == 0) {
        st->cfg.dynamic_blur = b && st->cfg.translucent_bars;
        purr_push_bars_ipc(&st->cfg);
    }
    purr_cfg_save(&st->cfg);
    return FALSE;
}

static void on_folder_done(GObject *src, GAsyncResult *res, gpointer ud) {
    Studio *st = (Studio *)ud;
    GFile *gf = gtk_file_dialog_select_folder_finish(GTK_FILE_DIALOG(src), res, NULL);
    if (!gf) return;
    char *p = g_file_get_path(gf);
    if (p) {
        g_strlcpy(st->cfg.wallpaper_dir, p, sizeof(st->cfg.wallpaper_dir));
        purr_cfg_save(&st->cfg);
        gtk_label_set_text(GTK_LABEL(st->folder_lbl), p);
        refresh_library(st);
        g_free(p);
    }
    g_object_unref(gf);
}

static void on_change_folder(GtkButton *btn, gpointer ud) {
    (void)btn;
    Studio *st = (Studio *)ud;
    GtkFileDialog *dlg = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dlg, "Select wallpaper folder");
    gtk_file_dialog_select_folder(dlg, st->win, NULL, on_folder_done, st);
    g_object_unref(dlg);
}

static void switch_page(Studio *st, const char *page) {
    gtk_stack_set_visible_child_name(GTK_STACK(st->stack), page);
    for (int i = 0; i < 4; i++) {
        bool act = (strcmp(NAV_KEYS[i], page) == 0);
        if (act) gtk_widget_add_css_class(st->nav_btns[i], "active");
        else gtk_widget_remove_css_class(st->nav_btns[i], "active");
        purr_svg_icon_update(GTK_IMAGE(st->nav_icos[i]), NAV_KEYS[i], act ? "#ffffff" : "#8e9193", 16);
    }
    if (strcmp(page, "community") == 0 && !st->comm_loaded) {
        st->comm_loaded = true;
        g_thread_unref(g_thread_new("cwall", comm_wall_thread, st));
    } else if (strcmp(page, "widgets") == 0) {
        purr_widgets_page_refresh(st->widgets_page);
    }
}

static void on_nav_click(GtkButton *btn, gpointer ud) {
    Studio *st = (Studio *)ud;
    const char *k = (const char *)g_object_get_data(G_OBJECT(btn), "nav");
    if (k) switch_page(st, k);
}

static GtkWidget *settings_row_switch(Studio *st, const char *label, const char *key, bool val, GtkWidget **out_sw) {
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_set_margin_top(row, 12);
    gtk_widget_set_margin_bottom(row, 12);
    gtk_widget_set_margin_start(row, 16);
    gtk_widget_set_margin_end(row, 16);
    GtkWidget *lb = gtk_label_new(label);
    gtk_label_set_xalign(GTK_LABEL(lb), 0);
    gtk_widget_set_hexpand(lb, TRUE);
    GtkWidget *sw = gtk_switch_new();
    gtk_widget_add_css_class(sw, "purr-switch");
    gtk_switch_set_active(GTK_SWITCH(sw), val);
    gtk_widget_set_valign(sw, GTK_ALIGN_CENTER);
    g_object_set_data(G_OBJECT(sw), "key", (gpointer)key);
    g_signal_connect(sw, "state-set", G_CALLBACK(on_setting_toggle), st);
    gtk_box_append(GTK_BOX(row), lb);
    gtk_box_append(GTK_BOX(row), sw);
    if (out_sw) *out_sw = sw;
    return row;
}

static GtkWidget *build_settings_page(Studio *st) {
    GtkWidget *sc = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sc), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 18);
    gtk_widget_set_margin_top(box, 6);
    gtk_widget_set_margin_bottom(box, 28);
    gtk_widget_set_margin_start(box, 28);
    gtk_widget_set_margin_end(box, 28);

    GtkWidget *title = gtk_label_new("Settings");
    gtk_label_set_xalign(GTK_LABEL(title), 0);
    gtk_widget_add_css_class(title, "purr-page-title");
    gtk_box_append(GTK_BOX(box), title);

    GtkWidget *dcard = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(dcard, "purr-card");

    /* Display dropdown */
    st->num_displays = purr_displays_list(st->displays, PURR_MAX_DISPLAYS);
    const char *dstrs[PURR_MAX_DISPLAYS + 2];
    char dlabels[PURR_MAX_DISPLAYS][160];
    dstrs[0] = "All displays";
    guint sel_idx = 0;
    for (int i = 0; i < st->num_displays; i++) {
        snprintf(dlabels[i], sizeof(dlabels[i]), "Display %d (%s%s · %dx%d)",
                 i + 1, st->displays[i].primary ? "Primary · " : "",
                 st->displays[i].connector, st->displays[i].w, st->displays[i].h);
        dstrs[i + 1] = dlabels[i];
        if (st->cfg.display_connector[0] && strcmp(st->cfg.display_connector, st->displays[i].connector) == 0)
            sel_idx = (guint)(i + 1);
    }
    dstrs[st->num_displays + 1] = NULL;
    GtkWidget *drow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_set_margin_top(drow, 12); gtk_widget_set_margin_bottom(drow, 12);
    gtk_widget_set_margin_start(drow, 16); gtk_widget_set_margin_end(drow, 16);
    GtkWidget *dlb = gtk_label_new("Display");
    gtk_label_set_xalign(GTK_LABEL(dlb), 0);
    gtk_widget_set_hexpand(dlb, TRUE);
    GtkWidget *dd = gtk_drop_down_new_from_strings(dstrs);
    gtk_widget_add_css_class(dd, "purr-dropdown");
    gtk_drop_down_set_selected(GTK_DROP_DOWN(dd), sel_idx);
    g_signal_connect(dd, "notify::selected", G_CALLBACK(on_display_dd), st);
    gtk_box_append(GTK_BOX(drow), dlb);
    gtk_box_append(GTK_BOX(drow), dd);
    gtk_box_append(GTK_BOX(dcard), drow);

    const char *fits[] = { "Fill", "Fit", "Stretch", "Center" };
    GtkWidget *frow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_set_margin_top(frow, 12); gtk_widget_set_margin_bottom(frow, 12);
    gtk_widget_set_margin_start(frow, 16); gtk_widget_set_margin_end(frow, 16);
    GtkWidget *flb = gtk_label_new("Fit"); gtk_label_set_xalign(GTK_LABEL(flb), 0); gtk_widget_set_hexpand(flb, TRUE);
    gtk_box_append(GTK_BOX(frow), flb);
    gtk_box_append(GTK_BOX(frow), purr_seg_new(fits, 4, st->cfg.fit, on_fit_seg, st));
    gtk_box_append(GTK_BOX(dcard), frow);

    const char *arrs[] = { "Per display", "Duplicate", "Span" };
    GtkWidget *arow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_set_margin_top(arow, 12); gtk_widget_set_margin_bottom(arow, 12);
    gtk_widget_set_margin_start(arow, 16); gtk_widget_set_margin_end(arow, 16);
    GtkWidget *alb = gtk_label_new("Arrangement"); gtk_label_set_xalign(GTK_LABEL(alb), 0); gtk_widget_set_hexpand(alb, TRUE);
    gtk_box_append(GTK_BOX(arow), alb);
    gtk_box_append(GTK_BOX(arow), purr_seg_new(arrs, 3, st->cfg.arrangement, on_arr_seg, st));
    gtk_box_append(GTK_BOX(dcard), arow);

    const char *fps[] = { "24", "30", "60", "Auto" };
    GtkWidget *fpsrow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_set_margin_top(fpsrow, 12); gtk_widget_set_margin_bottom(fpsrow, 12);
    gtk_widget_set_margin_start(fpsrow, 16); gtk_widget_set_margin_end(fpsrow, 16);
    GtkWidget *fpslb = gtk_label_new("Frame rate cap"); gtk_label_set_xalign(GTK_LABEL(fpslb), 0); gtk_widget_set_hexpand(fpslb, TRUE);
    gtk_box_append(GTK_BOX(fpsrow), fpslb);
    gtk_box_append(GTK_BOX(fpsrow), purr_seg_new(fps, 4, st->cfg.fps_cap, on_fps_seg, st));
    gtk_box_append(GTK_BOX(dcard), fpsrow);
    gtk_box_append(GTK_BOX(box), dcard);

    /* Power & behavior card */
    GtkWidget *pcard = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(pcard, "purr-card");
    gtk_box_append(GTK_BOX(pcard), settings_row_switch(st, "Pause on fullscreen", "pause_fullscreen", st->cfg.pause_fullscreen, NULL));
    gtk_box_append(GTK_BOX(pcard), settings_row_switch(st, "Pause when covered", "pause_covered", st->cfg.pause_covered, NULL));
    gtk_box_append(GTK_BOX(pcard), settings_row_switch(st, "Pause on battery", "pause_battery", st->cfg.pause_battery, NULL));
    gtk_box_append(GTK_BOX(pcard), settings_row_switch(st, "Pause when locked", "pause_locked", st->cfg.pause_locked, NULL));
    gtk_box_append(GTK_BOX(pcard), settings_row_switch(st, "Static wallpaper fallback", "static_fallback", st->cfg.static_fallback, NULL));
    gtk_box_append(GTK_BOX(pcard), settings_row_switch(st, "Optimize 4K video to 1080p", "downscale_1080p", st->cfg.downscale_1080p, NULL));
    gtk_box_append(GTK_BOX(pcard), settings_row_switch(st, "Start on login", "autostart", st->cfg.autostart, NULL));
    gtk_box_append(GTK_BOX(box), pcard);

    /* Appearance card */
    GtkWidget *acard = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(acard, "purr-card");
    gtk_box_append(GTK_BOX(acard), settings_row_switch(st, "Translucent top bar and dock", "translucent_bars", st->cfg.translucent_bars, NULL));
    st->blur_row = settings_row_switch(st, "Dynamic bar blur", "dynamic_blur", st->cfg.translucent_bars && st->cfg.dynamic_blur, &st->blur_switch);
    gtk_box_append(GTK_BOX(acard), st->blur_row);
    sync_blur_sensitivity(st);
    gtk_box_append(GTK_BOX(box), acard);

    /* Storage card */
    GtkWidget *scard = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(scard, "purr-card");
    GtkWidget *wrow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_set_margin_top(wrow, 12); gtk_widget_set_margin_bottom(wrow, 12);
    gtk_widget_set_margin_start(wrow, 16); gtk_widget_set_margin_end(wrow, 16);
    GtkWidget *wm = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_hexpand(wm, TRUE);
    GtkWidget *wt = gtk_label_new("Wallpaper folder"); gtk_label_set_xalign(GTK_LABEL(wt), 0);
    st->folder_lbl = gtk_label_new(st->cfg.wallpaper_dir);
    gtk_label_set_xalign(GTK_LABEL(st->folder_lbl), 0);
    gtk_label_set_ellipsize(GTK_LABEL(st->folder_lbl), PANGO_ELLIPSIZE_END);
    gtk_widget_add_css_class(st->folder_lbl, "purr-muted");
    gtk_box_append(GTK_BOX(wm), wt);
    gtk_box_append(GTK_BOX(wm), st->folder_lbl);
    GtkWidget *ch = gtk_button_new_with_label("Change");
    gtk_widget_add_css_class(ch, "purr-secondary");
    g_signal_connect(ch, "clicked", G_CALLBACK(on_change_folder), st);
    gtk_box_append(GTK_BOX(wrow), wm);
    gtk_box_append(GTK_BOX(wrow), ch);
    gtk_box_append(GTK_BOX(scard), wrow);
    gtk_box_append(GTK_BOX(box), scard);

    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sc), box);
    return sc;
}

static GtkWidget *build_library_page(Studio *st) {
    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    GtkWidget *center = gtk_box_new(GTK_ORIENTATION_VERTICAL, 16);
    gtk_widget_set_hexpand(center, TRUE);
    gtk_widget_set_margin_top(center, 6);
    gtk_widget_set_margin_bottom(center, 24);
    gtk_widget_set_margin_start(center, 28);
    gtk_widget_set_margin_end(center, 28);

    GtkWidget *hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *t = gtk_label_new("Library");
    gtk_label_set_xalign(GTK_LABEL(t), 0);
    gtk_widget_set_hexpand(t, TRUE);
    gtk_widget_add_css_class(t, "purr-page-title");
    st->lib_count = gtk_label_new("0 items");
    gtk_widget_add_css_class(st->lib_count, "purr-muted");
    gtk_box_append(GTK_BOX(hdr), t);
    gtk_box_append(GTK_BOX(hdr), st->lib_count);
    gtk_box_append(GTK_BOX(center), hdr);

    GtkWidget *sc = gtk_scrolled_window_new();
    gtk_widget_set_vexpand(sc, TRUE);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sc), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    st->lib_grid = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sc), st->lib_grid);
    gtk_box_append(GTK_BOX(center), sc);
    gtk_box_append(GTK_BOX(root), center);

    /* Right inspector */
    GtkWidget *insp = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_size_request(insp, 300, -1);
    gtk_widget_add_css_class(insp, "purr-inspector");
    GtkWidget *in = gtk_box_new(GTK_ORIENTATION_VERTICAL, 16);
    gtk_widget_set_margin_top(in, 18); gtk_widget_set_margin_bottom(in, 20);
    gtk_widget_set_margin_start(in, 20); gtk_widget_set_margin_end(in, 20);

    GtkWidget *pf = gtk_frame_new(NULL);
    gtk_widget_add_css_class(pf, "purr-thumb-frame");
    gtk_widget_set_size_request(pf, 260, 152);
    gtk_widget_set_overflow(pf, GTK_OVERFLOW_HIDDEN);
    st->insp_pic = gtk_picture_new();
    gtk_picture_set_content_fit(GTK_PICTURE(st->insp_pic), GTK_CONTENT_FIT_COVER);
    gtk_widget_set_size_request(st->insp_pic, 260, 152);
    gtk_frame_set_child(GTK_FRAME(pf), st->insp_pic);
    gtk_box_append(GTK_BOX(in), pf);

    GtkWidget *tr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    st->insp_title = gtk_label_new("Select a wallpaper");
    gtk_label_set_xalign(GTK_LABEL(st->insp_title), 0);
    gtk_label_set_ellipsize(GTK_LABEL(st->insp_title), PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand(st->insp_title, TRUE);
    gtk_widget_add_css_class(st->insp_title, "purr-brand");
    st->remove_btn = gtk_button_new_with_label("Remove");
    gtk_widget_add_css_class(st->remove_btn, "purr-danger");
    gtk_widget_set_sensitive(st->remove_btn, FALSE);
    g_signal_connect(st->remove_btn, "clicked", G_CALLBACK(on_remove_click), st);
    gtk_box_append(GTK_BOX(tr), st->insp_title);
    gtk_box_append(GTK_BOX(tr), st->remove_btn);
    gtk_box_append(GTK_BOX(in), tr);

    st->insp_kind = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(st->insp_kind), 0);
    gtk_widget_add_css_class(st->insp_kind, "purr-muted");
    gtk_box_append(GTK_BOX(in), st->insp_kind);

    /* Depth & Speed sliders */
    char dv[16], sv[16];
    snprintf(dv, sizeof(dv), "%d", st->cfg.depth);
    snprintf(sv, sizeof(sv), "%d", st->cfg.speed);
    GtkWidget *dt = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_append(GTK_BOX(dt), gtk_label_new("Depth"));
    st->depth_val = gtk_label_new(dv);
    gtk_widget_set_hexpand(st->depth_val, TRUE);
    gtk_label_set_xalign(GTK_LABEL(st->depth_val), 1);
    gtk_widget_add_css_class(st->depth_val, "purr-muted");
    gtk_box_append(GTK_BOX(dt), st->depth_val);
    gtk_box_append(GTK_BOX(in), dt);
    st->depth_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 100, 1);
    gtk_range_set_value(GTK_RANGE(st->depth_scale), st->cfg.depth);
    gtk_widget_add_css_class(st->depth_scale, "purr-slider");
    g_object_set_data(G_OBJECT(st->depth_scale), "key", (gpointer)"depth");
    g_signal_connect(st->depth_scale, "value-changed", G_CALLBACK(on_depth_speed), st);
    gtk_box_append(GTK_BOX(in), st->depth_scale);

    GtkWidget *sp = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_append(GTK_BOX(sp), gtk_label_new("Speed"));
    st->speed_val = gtk_label_new(sv);
    gtk_widget_set_hexpand(st->speed_val, TRUE);
    gtk_label_set_xalign(GTK_LABEL(st->speed_val), 1);
    gtk_widget_add_css_class(st->speed_val, "purr-muted");
    gtk_box_append(GTK_BOX(sp), st->speed_val);
    gtk_box_append(GTK_BOX(in), sp);
    st->speed_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 100, 1);
    gtk_range_set_value(GTK_RANGE(st->speed_scale), st->cfg.speed);
    gtk_widget_add_css_class(st->speed_scale, "purr-slider");
    g_object_set_data(G_OBJECT(st->speed_scale), "key", (gpointer)"speed");
    g_signal_connect(st->speed_scale, "value-changed", G_CALLBACK(on_depth_speed), st);
    gtk_box_append(GTK_BOX(in), st->speed_scale);

    GtkWidget *brow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    st->apply_btn = gtk_button_new_with_label("Apply");
    gtk_widget_set_hexpand(st->apply_btn, TRUE);
    gtk_widget_add_css_class(st->apply_btn, "purr-primary");
    g_signal_connect(st->apply_btn, "clicked", G_CALLBACK(on_apply_click), st);
    st->paused = purr_ipc_is_any_paused();
    st->pause_btn = gtk_button_new_with_label(st->paused ? "Resume" : "Pause");
    gtk_widget_add_css_class(st->pause_btn, "purr-secondary");
    g_signal_connect(st->pause_btn, "clicked", G_CALLBACK(on_pause_click), st);
    gtk_box_append(GTK_BOX(brow), st->apply_btn);
    gtk_box_append(GTK_BOX(brow), st->pause_btn);
    gtk_box_append(GTK_BOX(in), brow);

    gtk_box_append(GTK_BOX(insp), in);
    gtk_box_append(GTK_BOX(root), insp);
    return root;
}

static void on_activate(AdwApplication *app, gpointer ud) {
    Studio *st = (Studio *)ud;
    adw_style_manager_set_color_scheme(adw_style_manager_get_default(), ADW_COLOR_SCHEME_FORCE_DARK);
    purr_style_install();

    st->win = GTK_WINDOW(adw_application_window_new(GTK_APPLICATION(app)));
    gtk_window_set_title(st->win, "Purrallax");
    gtk_window_set_default_size(st->win, 1200, 760);
    gtk_widget_add_css_class(GTK_WIDGET(st->win), "purr-canvas");

    st->toasts = ADW_TOAST_OVERLAY(adw_toast_overlay_new());
    adw_application_window_set_content(ADW_APPLICATION_WINDOW(st->win), GTK_WIDGET(st->toasts));

    GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    adw_toast_overlay_set_child(st->toasts, outer);

    /* Sidebar */
    GtkWidget *sb = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_size_request(sb, 210, -1);
    gtk_widget_add_css_class(sb, "purr-sidebar");

    GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_margin_top(head, 16); gtk_widget_set_margin_bottom(head, 22);
    gtk_widget_set_margin_start(head, 16); gtk_widget_set_margin_end(head, 16);
    gtk_box_append(GTK_BOX(head), purr_brand_logo(30));
    GtkWidget *bcol = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
    GtkWidget *bl = gtk_label_new("Purrallax"); gtk_label_set_xalign(GTK_LABEL(bl), 0); gtk_widget_add_css_class(bl, "purr-brand");
    GtkWidget *bs = gtk_label_new("Wallpaper Studio"); gtk_label_set_xalign(GTK_LABEL(bs), 0); gtk_widget_add_css_class(bs, "purr-brand-sub");
    gtk_box_append(GTK_BOX(bcol), bl);
    gtk_box_append(GTK_BOX(bcol), bs);
    gtk_box_append(GTK_BOX(head), bcol);
    gtk_box_append(GTK_BOX(sb), head);

    GtkWidget *nav = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
    gtk_widget_set_margin_start(nav, 12); gtk_widget_set_margin_end(nav, 12);
    for (int i = 0; i < 4; i++) {
        GtkWidget *b = gtk_button_new();
        gtk_widget_add_css_class(b, "purr-nav");
        GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
        GtkWidget *ico = purr_svg_icon(NAV_KEYS[i], "#8e9193", 16);
        gtk_box_append(GTK_BOX(row), ico);
        gtk_box_append(GTK_BOX(row), gtk_label_new(NAV_LABELS[i]));
        gtk_button_set_child(GTK_BUTTON(b), row);
        g_object_set_data(G_OBJECT(b), "nav", (gpointer)NAV_KEYS[i]);
        g_signal_connect(b, "clicked", G_CALLBACK(on_nav_click), st);
        gtk_box_append(GTK_BOX(nav), b);
        st->nav_btns[i] = b;
        st->nav_icos[i] = ico;
    }
    gtk_box_append(GTK_BOX(sb), nav);

    GtkWidget *spacer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_vexpand(spacer, TRUE);
    gtk_box_append(GTK_BOX(sb), spacer);

    GtkWidget *foot = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_margin_start(foot, 12); gtk_widget_set_margin_end(foot, 12); gtk_widget_set_margin_bottom(foot, 14);
    GtkWidget *add_b = gtk_button_new();
    gtk_widget_add_css_class(add_b, "purr-add");
    GtkWidget *arow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_halign(arow, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(arow), purr_svg_icon("plus", "#c4c7c9", 15));
    gtk_box_append(GTK_BOX(arow), gtk_label_new("Add"));
    gtk_button_set_child(GTK_BUTTON(add_b), arow);
    g_signal_connect(add_b, "clicked", G_CALLBACK(on_add_click), st);
    gtk_box_append(GTK_BOX(foot), add_b);

    GtkWidget *stop_b = gtk_button_new();
    gtk_widget_add_css_class(stop_b, "purr-stop");
    GtkWidget *srow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_halign(srow, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(srow), purr_svg_icon("power", "#c4c7c9", 14));
    gtk_box_append(GTK_BOX(srow), gtk_label_new("Stop & Quit"));
    gtk_button_set_child(GTK_BUTTON(stop_b), srow);
    g_signal_connect(stop_b, "clicked", G_CALLBACK(on_stop_quit), st);
    gtk_box_append(GTK_BOX(foot), stop_b);
    gtk_box_append(GTK_BOX(sb), foot);
    gtk_box_append(GTK_BOX(outer), sb);

    /* Right content */
    GtkWidget *right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_hexpand(right, TRUE);
    gtk_widget_set_vexpand(right, TRUE);
    AdwHeaderBar *hb = ADW_HEADER_BAR(adw_header_bar_new());
    adw_header_bar_set_show_title(hb, FALSE);
    gtk_widget_add_css_class(GTK_WIDGET(hb), "purr-header");
    gtk_box_append(GTK_BOX(right), GTK_WIDGET(hb));

    st->stack = gtk_stack_new();
    gtk_stack_set_transition_type(GTK_STACK(st->stack), GTK_STACK_TRANSITION_TYPE_CROSSFADE);
    gtk_stack_set_transition_duration(GTK_STACK(st->stack), 160);
    gtk_widget_set_hexpand(st->stack, TRUE);
    gtk_widget_set_vexpand(st->stack, TRUE);

    gtk_stack_add_named(GTK_STACK(st->stack), build_library_page(st), "library");

    GtkWidget *csc = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(csc), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    GtkWidget *cwrap = gtk_box_new(GTK_ORIENTATION_VERTICAL, 16);
    gtk_widget_set_margin_top(cwrap, 6); gtk_widget_set_margin_bottom(cwrap, 24);
    gtk_widget_set_margin_start(cwrap, 28); gtk_widget_set_margin_end(cwrap, 28);
    GtkWidget *ct = gtk_label_new("Community"); gtk_label_set_xalign(GTK_LABEL(ct), 0); gtk_widget_add_css_class(ct, "purr-page-title");
    st->comm_grid = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_box_append(GTK_BOX(st->comm_grid), gtk_label_new("Loading community wallpapers…"));
    gtk_box_append(GTK_BOX(cwrap), ct);
    gtk_box_append(GTK_BOX(cwrap), st->comm_grid);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(csc), cwrap);
    gtk_stack_add_named(GTK_STACK(st->stack), csc, "community");

    st->widgets_page = purr_widgets_page_new(st->win, show_toast, st);
    gtk_stack_add_named(GTK_STACK(st->stack), purr_widgets_page_widget(st->widgets_page), "widgets");

    gtk_stack_add_named(GTK_STACK(st->stack), build_settings_page(st), "settings");

    gtk_box_append(GTK_BOX(right), st->stack);
    gtk_box_append(GTK_BOX(outer), right);

    refresh_library(st);
    switch_page(st, "library");
    gtk_window_present(st->win);
    purr_spawn_tray();
}

int main(int argc, char **argv) {
    curl_global_init(CURL_GLOBAL_DEFAULT);
    Studio st;
    memset(&st, 0, sizeof(st));
    purr_cfg_init_defaults(&st.cfg);
    purr_cfg_load(&st.cfg);
    st.items = g_ptr_array_new_with_free_func(g_free);
    st.comm_items = g_ptr_array_new_with_free_func(g_free);

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--restore") == 0) {
            purr_run_restore(&st.cfg);
            g_ptr_array_free(st.items, TRUE);
            g_ptr_array_free(st.comm_items, TRUE);
            purr_cfg_free(&st.cfg);
            curl_global_cleanup();
            return 0;
        }
    }

    st.app = adw_application_new("dev.purrallax.studio", G_APPLICATION_DEFAULT_FLAGS);
    g_signal_connect(st.app, "activate", G_CALLBACK(on_activate), &st);
    int rc = g_application_run(G_APPLICATION(st.app), argc, argv);

    if (st.widgets_page) purr_widgets_page_free(st.widgets_page);
    g_object_unref(st.app);
    g_ptr_array_free(st.items, TRUE);
    g_ptr_array_free(st.comm_items, TRUE);
    purr_cfg_free(&st.cfg);
    curl_global_cleanup();
    return rc;
}
