/* SPDX-License-Identifier: MIT */
#include "purr_style.h"

#include <gdk-pixbuf/gdk-pixbuf.h>
#include <string.h>

static const char *PURR_CSS =
    "window, .purr-canvas { background-color: #131315; color: #e5e1e4; font-family: Inter, 'Adwaita Sans', sans-serif; font-size: 13px; }\n"
    "headerbar.purr-header { background-color: #131315; border-bottom: none; box-shadow: none; min-height: 36px; }\n"
    ".purr-sidebar { background-color: #1b1b1d; border-right: 1px solid #2a2a2c; }\n"
    ".purr-inspector { background-color: #1b1b1d; border-left: 1px solid #2a2a2c; }\n"
    ".purr-brand { font-size: 16px; font-weight: 500; color: #e5e1e4; letter-spacing: -0.01em; }\n"
    ".purr-brand-sub { font-size: 11px; color: #8e9193; }\n"
    ".purr-page-title { font-size: 20px; font-weight: 500; color: #e5e1e4; letter-spacing: -0.015em; }\n"
    ".purr-section-title { font-size: 13px; font-weight: 500; color: #c4c7c9; }\n"
    ".purr-muted { font-size: 12px; color: #8e9193; }\n"
    ".purr-item-title { font-size: 13px; font-weight: 500; color: #e5e1e4; }\n"
    ".purr-item-meta { font-size: 12px; color: #8e9193; }\n"
    "button.purr-nav { all: unset; padding: 8px 10px; border-radius: 6px; color: #8e9193; font-size: 13px; font-weight: 400; }\n"
    "button.purr-nav:hover { background-color: #242427; color: #e5e1e4; }\n"
    "button.purr-nav.active { background-color: #2a2a2c; color: #ffffff; font-weight: 500; }\n"
    "button.purr-primary { all: unset; background-color: #ffffff; color: #2f3132; border-radius: 6px; padding: 8px 16px; font-size: 13px; font-weight: 500; }\n"
    "button.purr-primary:hover { background-color: #e2e2e3; }\n"
    "button.purr-primary:disabled { background-color: #2b2b2f; color: #9e9fa4; }\n"
    "button.purr-secondary { all: unset; background-color: #201f21; color: #e5e1e4; border: 1px solid #353437; border-radius: 6px; padding: 7px 14px; font-size: 12px; font-weight: 500; }\n"
    "button.purr-secondary:hover { background-color: #2a2a2c; border-color: #444749; }\n"
    "button.purr-secondary.active, button.purr-secondary:checked { background-color: #ffffff; color: #131315; border-color: #ffffff; font-weight: 600; }\n"
    "button.purr-danger { all: unset; background-color: transparent; color: #8e9193; border: 1px solid #353437; border-radius: 5px; padding: 3px 10px; font-size: 12px; font-weight: 500; }\n"
    "button.purr-danger:hover { background-color: #3b2326; border-color: #b45c63; color: #ffa6ab; }\n"
    "button.purr-stop { all: unset; padding: 8px 10px; border-radius: 6px; color: #8e9193; border: 1px solid #2a2a2c; background-color: transparent; font-size: 12px; font-weight: 500; }\n"
    "button.purr-stop:hover { background-color: #3b2326; border-color: #b45c63; color: #ffa6ab; }\n"
    "button.purr-add { all: unset; background-color: transparent; color: #c4c7c9; border: 1px solid #353437; border-radius: 6px; padding: 7px 12px; font-size: 13px; font-weight: 500; }\n"
    "button.purr-add:hover { background-color: #2a2a2c; color: #ffffff; border-color: #444749; }\n"
    ".purr-seg { background-color: #131315; border: 1px solid #2a2a2c; border-radius: 6px; padding: 2px; }\n"
    "button.purr-seg-btn { all: unset; padding: 5px 12px; border-radius: 4px; color: #8e9193; font-size: 12px; font-weight: 500; }\n"
    "button.purr-seg-btn:hover { color: #e5e1e4; }\n"
    "button.purr-seg-btn.active { background-color: #2a2a2c; color: #ffffff; }\n"
    "entry.purr-input { background-color: #1b1b1d; color: #e5e1e4; border: 1px solid #2a2a2c; border-radius: 6px; padding: 6px 10px; font-size: 13px; box-shadow: none; min-height: 20px; }\n"
    ".purr-thumb-frame { border-radius: 8px; background-color: #201f21; border: 1px solid #2a2a2c; }\n"
    ".purr-thumb-frame.selected { border: 1px solid #e5e1e4; }\n"
    ".purr-card { background-color: #1b1b1d; border: 1px solid #2a2a2c; border-radius: 8px; }\n"
    ".purr-card.selected { border-color: #e5e1e4; }\n"
    ".purr-checker { background-color: #131315; border-radius: 7px; border: 1px solid #26262b; }\n"
    ".purr-w-grid-card { background-color: #1b1b1d; border: 1px solid #2a2a2c; border-radius: 10px; }\n"
    ".purr-w-grid-card:hover { background-color: #222226; border-color: #444749; }\n"
    ".purr-w-grid-card.selected { border-color: #e5e1e4; background-color: #202024; }\n"
    ".purr-row-sep { border-bottom: 1px solid #2a2a2c; }\n"
    ".purr-dropdown { background-color: #131315; color: #e5e1e4; border: 1px solid #2a2a2c; border-radius: 6px; padding: 4px 8px; box-shadow: none; }\n"
    "button.purr-w-edit { all: unset; background-color: #201f21; color: #e5e1e4; border: 1px solid #353437; border-radius: 6px; padding: 7px 14px; font-size: 12px; font-weight: 500; }\n"
    "button.purr-w-edit:checked, button.purr-w-edit.active { background-color: #7ab8ff; color: #0e1116; border-color: #7ab8ff; }\n"
    "button.purr-w-anchor { all: unset; min-width: 28px; min-height: 22px; border-radius: 4px; background-color: #1d1d21; border: 1px solid #2d2d33; color: #8e9193; font-size: 10px; font-weight: 600; }\n"
    "button.purr-w-anchor.active { background-color: #ffffff; border-color: #ffffff; color: #131315; }\n"
    "button.purr-row-hit { all: unset; background-color: transparent; box-shadow: none; border: none; }\n"
    "switch.purr-switch { min-width: 36px; min-height: 20px; border-radius: 9999px; background-color: #353437; border: none; padding: 0; }\n"
    "switch.purr-switch:checked { background-color: #e5e1e4; }\n"
    "switch.purr-switch slider { min-width: 14px; min-height: 14px; margin: 3px; border-radius: 9999px; background-color: #ffffff; }\n"
    "switch.purr-switch:checked slider { background-color: #131315; }\n"
    "scale.purr-slider trough { background-color: #444749; min-height: 2px; border-radius: 9999px; }\n"
    "scale.purr-slider highlight { background-color: #e5e1e4; min-height: 2px; border-radius: 9999px; }\n"
    "scale.purr-slider slider { min-width: 12px; min-height: 12px; margin: -5px; border-radius: 9999px; background-color: #ffffff; }\n";

void purr_style_install(void) {
    GtkCssProvider *p = gtk_css_provider_new();
    gtk_css_provider_load_from_string(p, PURR_CSS);
    gtk_style_context_add_provider_for_display(
        gdk_display_get_default(), GTK_STYLE_PROVIDER(p), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(p);
}

static const char *icon_body(const char *name) {
    if (strcmp(name, "library") == 0)
        return "<path d=\"M4 5a2 2 0 0 1 2-2h12a2 2 0 0 1 2 2v14a2 2 0 0 1-2 2H6a2 2 0 0 1-2-2V5Z\" stroke=\"currentColor\" stroke-width=\"1.6\" fill=\"none\"/><circle cx=\"9\" cy=\"9\" r=\"1.5\" fill=\"currentColor\"/><path d=\"m20 15-4.5-4.5L7 19\" stroke=\"currentColor\" stroke-width=\"1.6\" stroke-linecap=\"round\" stroke-linejoin=\"round\" fill=\"none\"/>";
    if (strcmp(name, "community") == 0)
        return "<circle cx=\"12\" cy=\"12\" r=\"9\" stroke=\"currentColor\" stroke-width=\"1.6\" fill=\"none\"/><path d=\"M3 12h18M12 3a14 14 0 0 1 0 18M12 3a14 14 0 0 0 0 18\" stroke=\"currentColor\" stroke-width=\"1.5\" fill=\"none\"/>";
    if (strcmp(name, "widgets") == 0)
        return "<rect x=\"3\" y=\"3\" width=\"8\" height=\"8\" rx=\"2\" stroke=\"currentColor\" stroke-width=\"1.6\" fill=\"none\"/><rect x=\"13\" y=\"3\" width=\"8\" height=\"5\" rx=\"1.5\" stroke=\"currentColor\" stroke-width=\"1.6\" fill=\"none\"/><rect x=\"13\" y=\"10\" width=\"8\" height=\"11\" rx=\"2\" stroke=\"currentColor\" stroke-width=\"1.6\" fill=\"none\"/><rect x=\"3\" y=\"13\" width=\"8\" height=\"8\" rx=\"2\" stroke=\"currentColor\" stroke-width=\"1.6\" fill=\"none\"/>";
    if (strcmp(name, "settings") == 0)
        return "<circle cx=\"12\" cy=\"12\" r=\"3\" stroke=\"currentColor\" stroke-width=\"1.6\" fill=\"none\"/><path d=\"M19.4 15a1.65 1.65 0 0 0 .33 1.82l.06.06a2 2 0 1 1-2.83 2.83l-.06-.06a1.65 1.65 0 0 0-1.82-.33 1.65 1.65 0 0 0-1 1.51V21a2 2 0 1 1-4 0v-.09a1.65 1.65 0 0 0-1-1.51 1.65 1.65 0 0 0-1.82.33l-.06.06a2 2 0 1 1-2.83-2.83l.06-.06a1.65 1.65 0 0 0 .33-1.82 1.65 1.65 0 0 0-1.51-1H3a2 2 0 1 1 0-4h.09a1.65 1.65 0 0 0 1.51-1 1.65 1.65 0 0 0-.33-1.82l-.06-.06a2 2 0 1 1 2.83-2.83l.06.06a1.65 1.65 0 0 0 1.82.33h.01a1.65 1.65 0 0 0 1-1.51V3a2 2 0 1 1 4 0v.09a1.65 1.65 0 0 0 1 1.51 1.65 1.65 0 0 0 1.82-.33l.06-.06a2 2 0 1 1 2.83 2.83l-.06.06a1.65 1.65 0 0 0-.33 1.82v.01a1.65 1.65 0 0 0 1.51 1H21a2 2 0 1 1 0 4h-.09a1.65 1.65 0 0 0-1.51 1Z\" stroke=\"currentColor\" stroke-width=\"1.4\" fill=\"none\"/>";
    if (strcmp(name, "plus") == 0)
        return "<path d=\"M12 5v14M5 12h14\" stroke=\"currentColor\" stroke-width=\"1.7\" stroke-linecap=\"round\" fill=\"none\"/>";
    if (strcmp(name, "power") == 0)
        return "<path d=\"M12 3v9M6.34 6.34a8 8 0 1 0 11.32 0\" stroke=\"currentColor\" stroke-width=\"1.7\" stroke-linecap=\"round\" fill=\"none\"/>";
    return "<circle cx=\"11\" cy=\"11\" r=\"7\" stroke=\"currentColor\" stroke-width=\"1.6\" fill=\"none\"/><path d=\"m20 20-3.5-3.5\" stroke=\"currentColor\" stroke-width=\"1.6\" stroke-linecap=\"round\" fill=\"none\"/>";
}

static GdkTexture *svg_tex(const char *name, const char *hex_color, int size) {
    char *svg = g_strdup_printf(
        "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"%d\" height=\"%d\" viewBox=\"0 0 24 24\" color=\"%s\">%s</svg>",
        size, size, hex_color, icon_body(name));
    GInputStream *is = g_memory_input_stream_new_from_data(svg, (gssize)strlen(svg), g_free);
    GdkPixbuf *pb = gdk_pixbuf_new_from_stream_at_scale(is, size, size, TRUE, NULL, NULL);
    g_object_unref(is);
    if (!pb) return NULL;
    GBytes *bytes = gdk_pixbuf_read_pixel_bytes(pb);
    GdkMemoryFormat fmt = gdk_pixbuf_get_has_alpha(pb) ? GDK_MEMORY_R8G8B8A8 : GDK_MEMORY_R8G8B8;
    GdkTexture *tex = gdk_memory_texture_new(
        gdk_pixbuf_get_width(pb), gdk_pixbuf_get_height(pb), fmt, bytes, (gsize)gdk_pixbuf_get_rowstride(pb));
    g_bytes_unref(bytes);
    g_object_unref(pb);
    return tex;
}

GtkWidget *purr_svg_icon(const char *name, const char *hex_color, int size) {
    GdkTexture *tex = svg_tex(name, hex_color, size);
    GtkWidget *img = gtk_image_new_from_paintable(GDK_PAINTABLE(tex));
    gtk_image_set_pixel_size(GTK_IMAGE(img), size);
    if (tex) g_object_unref(tex);
    return img;
}

void purr_svg_icon_update(GtkImage *img, const char *name, const char *hex_color, int size) {
    GdkTexture *tex = svg_tex(name, hex_color, size);
    gtk_image_set_from_paintable(img, GDK_PAINTABLE(tex));
    if (tex) g_object_unref(tex);
}

GdkTexture *purr_texture_from_file(const char *path, int max_w, int max_h) {
    if (!path || !g_file_test(path, G_FILE_TEST_IS_REGULAR)) return NULL;
    GdkPixbuf *pb = (max_w > 0 && max_h > 0)
        ? gdk_pixbuf_new_from_file_at_scale(path, max_w, max_h, TRUE, NULL)
        : gdk_pixbuf_new_from_file(path, NULL);
    if (!pb) return NULL;
    GBytes *bytes = gdk_pixbuf_read_pixel_bytes(pb);
    GdkMemoryFormat fmt = gdk_pixbuf_get_has_alpha(pb) ? GDK_MEMORY_R8G8B8A8 : GDK_MEMORY_R8G8B8;
    GdkTexture *tex = gdk_memory_texture_new(
        gdk_pixbuf_get_width(pb), gdk_pixbuf_get_height(pb), fmt, bytes, (gsize)gdk_pixbuf_get_rowstride(pb));
    g_bytes_unref(bytes);
    g_object_unref(pb);
    return tex;
}

GtkWidget *purr_brand_logo(int size) {
    const char *cands[] = {
        "/usr/share/icons/hicolor/scalable/apps/dev.purrallax.studio.svg",
        "packaging/linux/dev.purrallax.studio.svg",
        "assets/icon.svg",
        NULL
    };
    for (int i = 0; cands[i]; i++) {
        GdkTexture *t = purr_texture_from_file(cands[i], size, size);
        if (t) {
            GtkWidget *pic = gtk_picture_new_for_paintable(GDK_PAINTABLE(t));
            gtk_widget_set_size_request(pic, size, size);
            gtk_picture_set_can_shrink(GTK_PICTURE(pic), TRUE);
            g_object_unref(t);
            return pic;
        }
    }
    return gtk_image_new_from_icon_name("dev.purrallax.studio");
}

typedef struct {
    GtkWidget *box;
    PurrSegCb cb;
    void *ud;
    GPtrArray *btns;
    GPtrArray *vals;
} SegData;

static void seg_free(gpointer d) {
    SegData *sd = (SegData *)d;
    g_ptr_array_free(sd->btns, TRUE);
    g_ptr_array_free(sd->vals, TRUE);
    g_free(sd);
}

static void on_seg_click(GtkButton *btn, gpointer ud) {
    SegData *sd = (SegData *)ud;
    const char *val = (const char *)g_object_get_data(G_OBJECT(btn), "purr-val");
    if (!val) return;
    purr_seg_set_active(sd->box, val);
    if (sd->cb) sd->cb(val, sd->ud);
}

GtkWidget *purr_seg_new(const char **options, int count, const char *active, PurrSegCb cb, void *ud) {
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    gtk_widget_add_css_class(box, "purr-seg");
    SegData *sd = g_new0(SegData, 1);
    sd->box = box;
    sd->cb = cb;
    sd->ud = ud;
    sd->btns = g_ptr_array_new();
    sd->vals = g_ptr_array_new_with_free_func(g_free);
    for (int i = 0; i < count; i++) {
        GtkWidget *b = gtk_button_new_with_label(options[i]);
        gtk_widget_add_css_class(b, "purr-seg-btn");
        if (active && strcmp(options[i], active) == 0) gtk_widget_add_css_class(b, "active");
        char *copy = g_strdup(options[i]);
        g_ptr_array_add(sd->vals, copy);
        g_ptr_array_add(sd->btns, b);
        g_object_set_data(G_OBJECT(b), "purr-val", copy);
        g_signal_connect(b, "clicked", G_CALLBACK(on_seg_click), sd);
        gtk_box_append(GTK_BOX(box), b);
    }
    g_object_set_data_full(G_OBJECT(box), "purr-seg", sd, seg_free);
    return box;
}

void purr_seg_set_active(GtkWidget *seg, const char *value) {
    SegData *sd = (SegData *)g_object_get_data(G_OBJECT(seg), "purr-seg");
    if (!sd || !value) return;
    for (guint i = 0; i < sd->btns->len; i++) {
        GtkWidget *b = (GtkWidget *)sd->btns->pdata[i];
        const char *v = (const char *)sd->vals->pdata[i];
        if (strcmp(v, value) == 0) gtk_widget_add_css_class(b, "active");
        else gtk_widget_remove_css_class(b, "active");
    }
}
