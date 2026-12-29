/* gui-snapshot.c - the real window talking to the real regulator, on a
 * machine made of files (tests/fake.h): driven as a person would, with a
 * picture at the steps worth looking at. Run by tests/gui-snapshot.sh,
 * which gives it a display nobody sees.
 *
 *   gui-snapshot OUTPUT_DIR      GUI_DAEMON names manzolo-coolingd
 */
#include <gtk/gtk.h>
#include <glib/gstdio.h>
#include <signal.h>
#include <sys/prctl.h>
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

/* A press, a move or a release on the drawing of the curve, at so many
 * degrees and percent: the same arithmetic as the panel's. */
static void
on_curve (GdkEventType type, gdouble degrees, gdouble percent)
{
  GtkWidget *area = named ("curve-area");
  gdouble left = 48, top = 14;
  gdouble width = gtk_widget_get_allocated_width (area) - left - 16;
  gdouble height = gtk_widget_get_allocated_height (area) - top - 30;
  GdkEvent *event = gdk_event_new (type);
  gdouble x = left + (degrees - 20) / 80 * width, y = top + height - percent / 100 * height;
  gboolean handled;

  if (type == GDK_MOTION_NOTIFY)
    {
      event->motion.window = g_object_ref (gtk_widget_get_window (area));
      event->motion.x = x;
      event->motion.y = y;
      g_signal_emit_by_name (area, "motion-notify-event", event, &handled);
    }
  else
    {
      event->button.window = g_object_ref (gtk_widget_get_window (area));
      event->button.x = x;
      event->button.y = y;
      event->button.button = 1;
      g_signal_emit_by_name (area, type == GDK_BUTTON_RELEASE ? "button-release-event" : "button-press-event",
                             event, &handled);
    }
  gdk_event_free (event);
}

/* Takes every fan away from the machine made of files: what is left is a computer with temperatures only. */
static void
no_fans (void)
{
  GDir *chips = g_dir_open (root, 0, NULL);
  const gchar *chip, *file;

  while (chips != NULL && (chip = g_dir_read_name (chips)) != NULL)
    {
      gchar *folder = g_build_filename (root, chip, NULL);
      GDir *files = g_dir_open (folder, 0, NULL);

      while (files != NULL && (file = g_dir_read_name (files)) != NULL)
        if (g_str_has_prefix (file, "fan") || g_str_has_prefix (file, "pwm"))
          {
            gchar *path = g_build_filename (folder, file, NULL);

            g_unlink (path);
            g_free (path);
          }
      if (files != NULL)
        g_dir_close (files);
      g_free (folder);
    }
  if (chips != NULL)
    g_dir_close (chips);
}

/* A computer with temperatures only, and no regulator: the window that opens there */
static gboolean
on_bare_step (gpointer data)
{
  GtkStack *pages;

  if (++step < 6)
    return G_SOURCE_CONTINUE;
  pages = GTK_STACK (named ("pages"));
  CHECK (g_strcmp0 (gtk_stack_get_visible_child_name (GTK_STACK (named ("outer"))), "content") == 0);
  CHECK (!gtk_widget_get_visible (gtk_stack_get_child_by_name (pages, "fans")));
  CHECK (!gtk_widget_get_visible (gtk_stack_get_child_by_name (pages, "nvidia")));
  CHECK (!gtk_widget_get_visible (gtk_stack_get_child_by_name (pages, "curves")));
  CHECK (g_strcmp0 (gtk_stack_get_visible_child_name (pages), "temperatures") == 0);
  CHECK (children (named ("sensors")) >= 1);
  CHECK (gtk_widget_get_visible (gtk_stack_get_child_by_name (pages, "more")));
  snapshot ("10-no-fans.png");
  g_application_quit (G_APPLICATION (app));
  return G_SOURCE_REMOVE;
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
      gtk_range_set_value (GTK_RANGE (of_type (row, GTK_TYPE_SCALE)), 5);
      break;
    case 4:
      CHECK (front () == 20);
      /* the bar is the whole of the speed: 20 is at a fifth of it, and the handle stopped there */
      CHECK (gtk_adjustment_get_lower (gtk_range_get_adjustment (GTK_RANGE (of_type (row, GTK_TYPE_SCALE)))) == 0);
      CHECK (gtk_range_get_value (GTK_RANGE (of_type (row, GTK_TYPE_SCALE))) == 20);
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
      /* a card for the disks, one for the controller, one for the processor;
       * the probe that is not plugged in is left out */
      CHECK (children (named ("sensors")) == 3);
      CHECK (named ("card-0") != NULL && named ("card-2") != NULL && named ("card-5") != NULL);
      CHECK (named ("card-1") == NULL);     /* no graphics card on this machine */
      CHECK (gtk_style_context_has_class (gtk_widget_get_style_context (named ("card-2")), "hot"));
      CHECK (!gtk_style_context_has_class (gtk_widget_get_style_context (named ("card-0")), "hot"));
      CHECK (!gtk_style_context_has_class (gtk_widget_get_style_context (named ("card-0")), "warm"));
      break;
    case 7:   /* the half hour has been asked by now */
      snapshot ("04-temperatures.png");
      break;
    case 8:
      /* no card of NVIDIA on this machine: its page is not offered; the fans are there, and theirs is */
      CHECK (!gtk_widget_get_visible (gtk_stack_get_child_by_name (GTK_STACK (named ("pages")), "nvidia")));
      CHECK (gtk_widget_get_visible (gtk_stack_get_child_by_name (GTK_STACK (named ("pages")), "fans")));
      gtk_stack_set_visible_child_name (GTK_STACK (named ("pages")), "curves");
      break;
    case 9:   /* the first point of the curve, from 50 degrees and 20% to 60 and 30 */
      CHECK (g_strcmp0 (gtk_combo_box_get_active_id (GTK_COMBO_BOX (named ("curve-pick"))), "cpu") == 0);
      CHECK (!gtk_widget_get_sensitive (named ("curve-apply")));
      on_curve (GDK_BUTTON_PRESS, 50, 20);
      on_curve (GDK_MOTION_NOTIFY, 60, 30);
      /* a point does not pass its neighbour: the second one stays below 78 */
      on_curve (GDK_BUTTON_RELEASE, 60, 30);
      on_curve (GDK_BUTTON_PRESS, 65, 45);
      on_curve (GDK_MOTION_NOTIFY, 95, 45);
      on_curve (GDK_BUTTON_RELEASE, 95, 45);
      break;
    case 10:
      CHECK (gtk_widget_get_sensitive (named ("curve-apply")));
      CHECK (!in_file ("points=60:30"));           /* nothing changes until Apply */
      snapshot ("07-curve-changed.png");
      gtk_button_clicked (GTK_BUTTON (named ("curve-apply")));
      break;
    case 11:
      gtk_stack_set_visible_child_name (GTK_STACK (named ("pages")), "more");
      CHECK (in_file ("points=60:30 77:45 78:75 85:100"));
      if (!in_file ("points=60:30 77:45 78:75 85:100"))
        {
          gchar *file = NULL;

          g_file_get_contents (conf, &file, NULL, NULL);
          g_printerr ("message: %s\n%s\n", gtk_label_get_text (GTK_LABEL (named ("message"))), file);
          g_free (file);
        }
      CHECK (!gtk_widget_get_sensitive (named ("curve-apply")));
      break;
    case 12:  /* the regulator, the fan of the board, the SATA disk nobody reads, the memory nobody has asked */
      CHECK (children (named ("more")) == 4);
      CHECK (named ("more-memory-on") != NULL);
      /* the two channels of the lights, as their device has them; one is given a colour */
      /* a tab for each of the two devices, two lights in each */
      CHECK (gtk_notebook_get_n_pages (GTK_NOTEBOOK (named ("lights-book"))) == 2);
      CHECK (children (gtk_notebook_get_nth_page (GTK_NOTEBOOK (named ("lights-book")), 0)) == 2);
      CHECK (children (gtk_notebook_get_nth_page (GTK_NOTEBOOK (named ("lights-book")), 1)) == 2);
      CHECK (!in_file ("[light "));
      snapshot ("08-other-hardware.png");
      gtk_combo_box_set_active_id (GTK_COMBO_BOX (named ("light-corsair-lnp@FAKE01/led2")), "rainbow");
      /* a button in the place of two commands: the module of the disks */
      gtk_button_clicked (GTK_BUTTON (named ("more-module-on-drivetemp")));
      break;
    case 13:
      break;
    case 14:  /* done as an administrator would: now, and at every start */
      {
        gchar *file = g_build_filename (root, "etc", "modules-load.d", "manzolo-cooling-drivetemp.conf", NULL);
        gchar *log = g_build_filename (root, "commands", NULL), *commands = NULL;

        CHECK (g_file_test (file, G_FILE_TEST_EXISTS));
        g_file_get_contents (log, &commands, NULL, NULL);
        CHECK (g_strcmp0 (commands, "modprobe drivetemp\n") == 0);
        g_free (commands);
        g_free (log);
        g_free (file);
      }
      /* and the fan of the board, which the BIOS drives, is taken */
      CHECK (fake_get (root, "hwmon7", "pwm3_enable") == 5);
      gtk_button_clicked (GTK_BUTTON (named ("more-adopt-nct6798/pwm3")));
      break;
    case 15:
      break;
    case 16:
      CHECK (in_file ("[channel nct6798/pwm3]"));
      CHECK (in_file ("[light corsair-lnp@FAKE01/led2]") && in_file ("mode=rainbow"));
      CHECK (!in_file ("led1]"));
      {
        gchar *device = g_build_filename (root, "dev", "hidraw4", NULL), *bytes = NULL;
        gsize length = 0;

        g_file_get_contents (device, &bytes, &length, NULL);
        CHECK (length == 6 * 65);       /* told to the device, once */
        g_free (bytes);
        g_free (device);
      }
      CHECK (fake_get (root, "hwmon7", "pwm3_enable") == 1);
      CHECK (children (named ("fans")) == 4);
      /* what was turned on from here can be turned off from here */
      CHECK (named ("more-module-off-drivetemp") != NULL);
      CHECK (named ("more-regulator-off") != NULL);
      snapshot ("09-taken.png");
      /* the regulator goes away: the window goes on looking by itself */
      gtk_stack_set_visible_child_name (GTK_STACK (named ("pages")), "fans");
      kill (daemon_pid, SIGTERM);
      break;
    case 17:
    case 18:
      break;
    case 19:
      CHECK (g_strcmp0 (gtk_stack_get_visible_child_name (GTK_STACK (named ("outer"))), "content") == 0);
      CHECK (gtk_widget_get_visible (named ("watching")));
      CHECK (!gtk_widget_get_visible (named ("profile")));
      /* the three of the controller and the one of the board, as they are */
      CHECK (children (named ("fans")) == 4);
      CHECK (front () == 60);   /* and the regulator left the fans at the safe speed */
      CHECK (fake_get (root, "hwmon7", "pwm3_enable") == 5);   /* the one of the board back to the BIOS */
      CHECK (named ("more-regulator-on") != NULL);
      snapshot ("06-only-looking.png");
      g_application_quit (G_APPLICATION (app));
      return G_SOURCE_REMOVE;
    }
  step++;
  return G_SOURCE_CONTINUE;
}

/* The regulator of the test does not outlive the test, however it ends. */
static void
die_with_parent (gpointer data)
{
  prctl (PR_SET_PDEATHSIG, SIGTERM);
}

static void
on_activate (GtkApplication *application, gpointer data)
{
  window = mc_panel_new (application);
  g_timeout_add (700, data != NULL ? on_bare_step : on_step, NULL);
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
  /* one disk too hot: its card must say so, the others not */
  fake_set (root, "hwmon2", "temp10_input", "80000");
  /* what the window looks at by itself when the regulator is gone */
  g_setenv ("MANZOLO_COOLING_HWMON", root, TRUE);
  /* what takes an administrator is only written down, in a folder of the test */
  {
    gchar *etc = g_build_filename (root, "etc", NULL);
    gchar *command = g_strdup_printf ("%s --hwmon-root %s", daemon, root);

    g_setenv ("MANZOLO_COOLING_SETUP_TEST", root, TRUE);
    g_setenv ("MANZOLO_COOLING_ETC", etc, TRUE);
    g_setenv ("MANZOLO_COOLING_SETUP_COMMAND", command, TRUE);
    g_free (command);
    g_free (etc);
  }
  if (g_getenv ("GUI_BARE") != NULL)
    {
      /* no fan and no regulator: nothing to start, the window looks by itself */
      no_fans ();
      socket_path = g_build_filename (root, "socket", NULL);
      g_setenv ("MANZOLO_COOLING_SOCKET", socket_path, TRUE);
      mc_language_set ("it");
      app = gtk_application_new ("it.manzolo.Cooling.Test", G_APPLICATION_NON_UNIQUE);
      g_signal_connect (app, "activate", G_CALLBACK (on_activate), GINT_TO_POINTER (1));
      g_application_run (G_APPLICATION (app), 1, argv);
      g_object_unref (app);
      fake_remove (root);
      if (failures == 0)
        g_print ("the window with no fans: all the checks passed\n");
      return failures == 0 ? 0 : 1;
    }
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
  g_assert_true (g_spawn_async (NULL, args, NULL, G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL | G_SPAWN_DO_NOT_REAP_CHILD,
                                die_with_parent, NULL, &daemon_pid, NULL));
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
