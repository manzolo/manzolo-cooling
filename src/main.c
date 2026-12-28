/* main.c - Manzolo Cooling, the panel: fans, pump and temperatures of this
 * computer, seen and driven through the regulator (manzolo-coolingd). */
#include <gtk/gtk.h>
#include <string.h>

#include "i18n.h"
#include "panel.h"

/* The language told in MANZOLO_COOLING_LANGUAGE, else the one of the
 * system when there is a translation for it, else English. */
static const gchar *
language (void)
{
  const gchar *told = g_getenv ("MANZOLO_COOLING_LANGUAGE");
  const gchar *const *names = g_get_language_names ();
  static gchar two[3];
  guint i;

  for (i = 0; told == NULL && names[i] != NULL; i++)
    if (strlen (names[i]) >= 2 && g_ascii_isalpha (names[i][0]))
      told = names[i];
  if (told == NULL || strlen (told) < 2)
    return "en";
  g_strlcpy (two, told, sizeof two);
  return mc_language_exists (two) ? two : "en";
}

static void
activate (GtkApplication *app, gpointer data)
{
  GList *windows = gtk_application_get_windows (app);

  gtk_window_present (GTK_WINDOW (windows != NULL ? windows->data : mc_panel_new (app)));
}

int
main (int argc, char **argv)
{
  GtkApplication *app;
  gint status;

  if (argc == 2 && g_strcmp0 (argv[1], "--version") == 0)
    {
      g_print ("manzolo-cooling %s\n", APP_VERSION);
      return 0;
    }
  mc_language_set (language ());
  app = gtk_application_new (APP_ID, G_APPLICATION_DEFAULT_FLAGS);
  g_signal_connect (app, "activate", G_CALLBACK (activate), NULL);
  status = g_application_run (G_APPLICATION (app), argc, argv);
  g_object_unref (app);
  return status;
}
