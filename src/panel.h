/* panel.h - the window of Manzolo Cooling. */
#ifndef MANZOLO_COOLING_PANEL_H
#define MANZOLO_COOLING_PANEL_H

#include <gtk/gtk.h>

GtkWidget *mc_panel_new (GtkApplication *app);

/* For the pictures of the manual: shows the page with that name (fans,
 * temperatures, curves, nvidia, more), saves the window as a PNG after a
 * few seconds and leaves. */
void mc_panel_snapshot (GtkWidget *window, const gchar *page, const gchar *file);

#endif
