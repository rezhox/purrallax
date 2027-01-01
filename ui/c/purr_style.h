/* SPDX-License-Identifier: MIT */
#ifndef PURR_STUDIO_STYLE_H
#define PURR_STUDIO_STYLE_H

#include <gtk/gtk.h>

void purr_style_install(void);
GtkWidget *purr_svg_icon(const char *name, const char *hex_color, int size);
void purr_svg_icon_update(GtkImage *img, const char *name, const char *hex_color, int size);
GtkWidget *purr_brand_logo(int size);
GdkTexture *purr_texture_from_file(const char *path, int max_w, int max_h);

typedef void (*PurrSegCb)(const char *value, void *ud);
GtkWidget *purr_seg_new(const char **options, int count, const char *active, PurrSegCb cb, void *ud);
void purr_seg_set_active(GtkWidget *seg, const char *value);

#endif /* PURR_STUDIO_STYLE_H */
