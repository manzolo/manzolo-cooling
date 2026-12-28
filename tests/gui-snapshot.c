/* gui-snapshot.c - the real window talking to the real regulator, on a
 * machine made of files (tests/fake.h): driven as a person would, with a
 * picture at the steps worth looking at. Run by tests/gui-snapshot.sh,
 * which gives it a display nobody sees.
 *
 *   gui-snapshot OUTPUT_DIR      GUI_DAEMON names manzolo-coolingd
 */
#include <gtk/gtk.h>
#include <signal.h>
#include <string.h>

#include "fake.h"
#include "i18n.h"
#include "panel.h"

static GtkApplication *app;
static GtkWidget *window;
static const gchar *out_dir;
static gchar *root, *conf;
static GPid daemon_pid;
static gint failures;
static guint step, waited;

#define CHECK(cond) \
  G_STMT_START { \
    if (!(cond)) \
      { \
        g_printerr ("FAILED (step %u): %s\n", step, #cond); \
        failures++; \
      } \
  } G_STMT_END

typedef struct
{
  const gchar *name;
  GType type;
  GtkWidget *found;
} Search;

static void
look (GtkWidget *widget, gpointer data)
{
  Search *search = data;

  if (search->found != NULL)
    return;
  if ((search->name != NULL && strcmp (gtk_widget_get_name (widget), search->name) == 0)
      || (search->name == NULL && G_TYPE_CHECK_INSTANCE_TYPE (widget, search->type)))
    {
      search->found = widget;
      return;
    }
  if (GTK_IS_CONTAINER (widget))
    gtk_container_forall (GTK_CONTAINER (widget), look, search);
}

static GtkWidget *
named (const gchar *name)
{
  Search search = { name, 0, NULL };

  look (window, &search);
  return search.found;
}

static GtkWidget *
of_type (GtkWidget *inside, GType type)
{
  Search search = { NULL, type, NULL };

  if (inside != NULL)
    gtk_container_forall (GTK_CONTAINER (inside), look, &search);
  return search.found;
}

static const gchar *
name_of (GtkWidget *row)
{
  Search search = { "fan-name", 0, NULL };

  if (row != NULL)
    gtk_container_forall (GTK_CONTAINER (row), look, &search);
  return search.found != NULL ? gtk_label_get_text (GTK_LABEL (search.found)) : NULL;
}

static guint
children (GtkWidget *container)
{
  GList *list = gtk_container_get_children (GTK_CONTAINER (container));
  guint count = g_list_length (list);

  g_list_free (list);
  return count;
}

static void
snapshot (const gchar *name)
{
  gint width = gtk_widget_get_allocated_width (window), height = gtk_widget_get_allocated_height (window);
  cairo_surface_t *surface = cairo_image_surface_create (CAIRO_FORMAT_RGB24, width, height);
  cairo_t *cr = cairo_create (surface);
  gchar *path = g_build_filename (out_dir, name, NULL);

  gtk_widget_draw (window, cr);
  cairo_destroy (cr);
  CHECK (cairo_surface_write_to_png (surface, path) == CAIRO_STATUS_SUCCESS);
  cairo_surface_destroy (surface);
  g_free (path);
}

/* What the regulator wrote on the first fan, in percent. */
static gint
front (void)
{
  return (gint) (fake_get (root, "hwmon4", "pwm1") * 100 / 255);
}

static gboolean
in_file (const gchar *text)
{
  gchar *file = NULL;
  gboolean there;

  g_file_get_contents (conf, &file, NULL, NULL);
  there = file != NULL && strstr (file, text) != NULL;
  g_free (file);
  return there;
}

static gboolean
on_step (gpointer data)
{
  GtkWidget *row = named ("row-corsaircpro/pwm1"), *pump = named ("row-corsaircpro/pwm6");

  switch (step)
    {
    case 0:   /* the window has asked, the rows are there */
      if (row == NULL && waited++ < 20)
        return G_SOURCE_CONTINUE;
      CHECK (row != NULL);
      if (row == NULL)
        {
          g_application_quit (G_APPLICATION (app));
          return G_SOURCE_REMOVE;
        }
      CHECK (children (named ("fans")) == 3);
      CHECK (g_strcmp0 (name_of (row), "Front") == 0);
      /* in Italian, and the pump is told apart */
      CHECK (g_strcmp0 (name_of (pump), "Pump (pompa)") == 0);
      CHECK (g_strcmp0 (gtk_combo_box_get_active_id (GTK_COMBO_BOX (named ("profile"))), "balanced") == 0);
      CHECK (gtk_switch_get_active (GTK_SWITCH (of_type (row, GTK_TYPE_SWITCH))));
      CHECK (!gtk_widget_get_sensitive (of_type (row, GTK_TYPE_SCALE)));
      CHECK (front () == 20);
      snapshot ("01-fans.png");
      /* the profile: on the fan at once, and in the file */
      gtk_combo_box_set_active_id (GTK_COMBO_BOX (named ("profile")), "full");
      break;
    case 1:
      CHECK (front () == 100);
      CHECK (in_file ("profile=full"));
      gtk_combo_box_set_active_id (GTK_COMBO_BOX (named ("profile")), "balanced");
      /* by hand, then the speed */
      gtk_switch_set_active (GTK_SWITCH (of_type (row, GTK_TYPE_SWITCH)), FALSE);
      break;
    case 2:
      CHECK (in_file ("mode=manual"));
      CHECK (gtk_widget_get_sensitive (of_type (row, GTK_TYPE_SCALE)));
      gtk_range_set_value (GTK_RANGE (of_type (row, GTK_TYPE_SCALE)), 40);
      break;
    case 3:
      CHECK (front () == 40);
      snapshot ("02-by-hand.png");
      /* below its minimum the fan does not go, whatever the hand says */
      gtk_range_set_value (GTK_RANGE (of_type (row, GTK_TYPE_SCALE)), 20);
      break;
    case 4:
      CHECK (front () == 20);
      /* the pump has no curve: automatic is refused, and the window says so */
      CHECK (g_strcmp0 (gtk_label_get_text (GTK_LABEL (named ("message"))), "") == 0);
      gtk_switch_set_active (GTK_SWITCH (of_type (pump, GTK_TYPE_SWITCH)), TRUE);
      break;
    case 5:
      CHECK (strstr (gtk_label_get_text (GTK_LABEL (named ("message"))), "ha rifiutato") != NULL);
      CHECK (!gtk_switch_get_state (GTK_SWITCH (of_type (pump, GTK_TYPE_SWITCH))));
      snapshot ("03-refused.png");
      gtk_stack_set_visible_child_name (GTK_STACK (named ("pages")), "temperatures");
      break;
    case 6:
      CHECK (children (named ("sensors")) == 8);
      break;
    case 7:   /* the half hour has been asked by now */
      snapshot ("04-temperatures.png");
      gtk_stack_set_visible_child_name (GTK_STACK (named ("pages")), "nvidia");
      break;
    case 8:
      CHECK (children (named ("gpus")) == 1);
      snapshot ("05-nvidia.png");
      /* the regulator goes away: the window says what to do */
      kill (daemon_pid, SIGTERM);
      break;
    case 9:
    case 10:
      break;
    case 11:
      CHECK (g_strcmp0 (gtk_stack_get_visible_child_name (GTK_STACK (named ("outer"))), "offline") == 0);
      CHECK (front () == 60);   /* and it left the fans at the safe speed */
      snapshot ("06-offline.png");
      g_application_quit (G_APPLICATION (app));
      return G_SOURCE_REMOVE;
    }
  step++;
  return G_SOURCE_CONTINUE;
}

static void
on_activate (GtkApplication *application, gpointer data)
{
  window = mc_panel_new (application);
  g_timeout_add (700, on_step, NULL);
}

int
main (int argc, char **argv)
{
  const gchar *daemon = g_getenv ("GUI_DAEMON");
  gchar *socket_path, *args[9];
  guint i;

  if (argc != 2 || daemon == NULL)
    {
      g_printerr ("gui-snapshot OUTPUT_DIR, with GUI_DAEMON\n");
      return 2;
    }
  out_dir = argv[1];
  root = fake_machine ();
  conf = g_build_filename (root, "cooling.conf", NULL);
  socket_path = g_build_filename (root, "socket", NULL);
  g_assert_true (g_file_set_contents (conf,
      "[daemon]\nprofile=balanced\ninterval=1\n"
      "[curve cpu]\nsensors=coretemp/temp1\npoints=50:20 65:45 78:75 85:100\ncritical=90\n"
      "[channel corsaircpro/pwm1]\nname=Front\nmode=auto\ncurves=cpu\nmin=20\n"
      "[channel corsaircpro/pwm2]\nname=Rear\nmode=auto\ncurves=cpu\nmin=20\n"
      "[channel corsaircpro/pwm6]\nname=Pump\nmode=manual\nmanual=50\npump=true\n", -1, NULL));

  i = 0;
  args[i++] = (gchar *) daemon;
  args[i++] = "--hwmon-root";
  args[i++] = root;
  args[i++] = "--config";
  args[i++] = conf;
  args[i++] = "--socket";
  args[i++] = socket_path;
  args[i] = NULL;
  g_assert_true (g_spawn_async (NULL, args, NULL, G_SPAWN_STDOUT_TO_DEV_NULL, NULL, NULL, &daemon_pid, NULL));
  for (i = 0; i < 50 && !g_file_test (socket_path, G_FILE_TEST_EXISTS); i++)
    g_usleep (100000);

  g_setenv ("MANZOLO_COOLING_SOCKET", socket_path, TRUE);
  mc_language_set ("it");
  app = gtk_application_new ("it.manzolo.Cooling.Test", G_APPLICATION_NON_UNIQUE);
  g_signal_connect (app, "activate", G_CALLBACK (on_activate), NULL);
  g_application_run (G_APPLICATION (app), 1, argv);
  g_object_unref (app);

  kill (daemon_pid, SIGTERM);
  fake_remove (root);
  if (failures == 0)
    g_print ("the window: all the checks passed\n");
  return failures == 0 ? 0 : 1;
}
