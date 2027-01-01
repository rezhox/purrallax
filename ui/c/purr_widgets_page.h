/* SPDX-License-Identifier: MIT */
#ifndef PURR_WIDGETS_PAGE_H
#define PURR_WIDGETS_PAGE_H

#include <adwaita.h>
#include <gtk/gtk.h>

typedef void (*PurrToastFn)(const char *msg, void *ud);

typedef struct PurrWidgetsPage PurrWidgetsPage;

PurrWidgetsPage *purr_widgets_page_new(GtkWindow *parent, PurrToastFn toast_cb, void *toast_ud);
void purr_widgets_page_free(PurrWidgetsPage *wp);
GtkWidget *purr_widgets_page_widget(PurrWidgetsPage *wp);
void purr_widgets_page_refresh(PurrWidgetsPage *wp);

#endif /* PURR_WIDGETS_PAGE_H */
