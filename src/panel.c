/* panel.c - the window: fans and pump, temperatures, the NVIDIA cards. It
 * asks the regulator every two seconds and shows what it answers; what the
 * person changes is told to the regulator, which keeps it. */
#include "panel.h"

#include <math.h>
#include <string.h>

#include "client.h"
#include "i18n.h"

typedef struct _Panel Panel;

typedef struct
{
  Panel     *panel;
  gchar     *id;
  GtkWidget *row, *name, *detail, *rpm, *percent, *toggle, *scale, *calibrate;
  gint min;     /* by hand, the slowest speed of the fan: the handle stops there */
  GtkWidget *automatic, *menu, *pump_item, *drop_item;
  gchar     *shown_name;
  GtkWidget *picture;
  gboolean   pump;
  guint      send_source;   /* the speed by hand, told when the hand stops */
  gint64     touched;       /* when the person last moved something here */
} Row;

struct _Panel
{
  GtkWidget *window, *header, *outer, *stack, *profile, *fans, *sensors, *chart;
  GtkWidget *message, *message_bar, *offline, *read_only, *gpus, *more;
  GtkWidget *fans_note;
  GtkWidget *watching;     /* said when there is no regulator and the window only looks */
  gboolean   only_looking;
  GtkWidget *lights, *lights_note, *lights_all, *lights_dark;
  gboolean   lights_off;
  gchar     *lights_key;
  GtkWidget *cards[8];     /* of each kind of thing, its card */
  GHashTable *bars;        /* sensor id -> the little bar beside its temperature */
  guint      columns;      /* how many the cards are laid in, with the width there is */
  GtkWidget *hottest[8];   /* of each kind of thing, the label with its hottest sensor */
  gchar     *more_key;
  gboolean   working;       /* something asked to the administrator is being done */
  McClient  *client;
  GHashTable *rows;      /* channel id -> Row */
  GHashTable *values;    /* sensor id -> the label with its temperature */
  gchar     *rows_key, *values_key, *gpus_key;
  GKeyFile  *history, *status;
  GtkWidget *curve_pick, *curve_about, *curve_area, *curve_apply, *curve_revert;
  GArray    *points;     /* Dot: the curve being looked at, or changed */
  gchar     *curve;      /* its name */
  gboolean   dirty;      /* changed here and not told yet */
  gint       dragged;    /* the point under the hand, -1: none */
  gboolean   updating;   /* the window is being filled: not the person's doing */
  gboolean   may_write;
  guint      timer, ticks, said_source;
};

static const gchar *const profile_ids[] = { "quiet", "balanced", "performance", "full" };
static const gchar *const profile_names[] = { N_("Quiet"), N_("Balanced"), N_("Performance"), N_("Full speed") };

typedef struct
{
  gint temp, duty;
} Dot;

static void refresh (Panel *panel);

/* ---- the little drawings ---- */

typedef enum
{
  KIND_CPU,
  KIND_GPU,
  KIND_DISK,
  KIND_MEMORY,
  KIND_BOARD,
  KIND_CONTROLLER,
  KIND_OTHER,
  KIND_PUMP,      /* only a drawing: no sensor is of this kind */
  KIND_LIGHT,
  KIND_STRIP,
} Kind;

static const gchar *const kind_names[] = {
  N_("Processor"), N_("Graphics card"), N_("Disks"), N_("Memory"), N_("Motherboard"), N_("Fan controller"), N_("Other"),
};

static Kind
kind_of (const gchar *id)
{
  static const struct { const gchar *prefix; Kind kind; } known[] = {
    { "coretemp", KIND_CPU }, { "k10temp", KIND_CPU }, { "zenpower", KIND_CPU }, { "cpu_thermal", KIND_CPU },
    { "nvidia", KIND_GPU }, { "amdgpu", KIND_GPU }, { "radeon", KIND_GPU }, { "nouveau", KIND_GPU },
    { "nvme", KIND_DISK }, { "drivetemp", KIND_DISK },
    { "jc42", KIND_MEMORY }, { "spd5118", KIND_MEMORY },
    { "asusec", KIND_BOARD }, { "nct", KIND_BOARD }, { "it87", KIND_BOARD }, { "acpitz", KIND_BOARD },
    { "pch_", KIND_BOARD }, { "asus", KIND_BOARD }, { "gigabyte", KIND_BOARD },
    { "corsaircpro", KIND_CONTROLLER }, { "corsair", KIND_CONTROLLER }, { "nzxt", KIND_CONTROLLER },
    { "aquacomputer", KIND_CONTROLLER },
  };
  guint i;

  for (i = 0; i < G_N_ELEMENTS (known); i++)
    if (g_str_has_prefix (id, known[i].prefix))
      return known[i].kind;
  return KIND_OTHER;
}

static void
rounded (cairo_t *cr, gdouble x, gdouble y, gdouble w, gdouble h, gdouble r)
{
  cairo_new_sub_path (cr);
  cairo_arc (cr, x + w - r, y + r, r, -G_PI / 2, 0);
  cairo_arc (cr, x + w - r, y + h - r, r, 0, G_PI / 2);
  cairo_arc (cr, x + r, y + h - r, r, G_PI / 2, G_PI);
  cairo_arc (cr, x + r, y + r, r, G_PI, 3 * G_PI / 2);
  cairo_close_path (cr);
}

static void
blades (cairo_t *cr, gdouble cx, gdouble cy, gdouble r, guint count)
{
  guint i;

  for (i = 0; i < count; i++)
    {
      gdouble a = i * 2 * G_PI / count;

      cairo_new_sub_path (cr);
      cairo_move_to (cr, cx + cos (a) * r * 0.22, cy + sin (a) * r * 0.22);
      cairo_curve_to (cr, cx + cos (a + 0.9) * r * 0.55, cy + sin (a + 0.9) * r * 0.55,
                      cx + cos (a + 0.9) * r * 0.95, cy + sin (a + 0.9) * r * 0.95,
                      cx + cos (a + 0.25) * r * 0.86, cy + sin (a + 0.25) * r * 0.86);
      cairo_curve_to (cr, cx + cos (a + 0.1) * r * 0.6, cy + sin (a + 0.1) * r * 0.6,
                      cx + cos (a) * r * 0.4, cy + sin (a) * r * 0.4,
                      cx + cos (a) * r * 0.22, cy + sin (a) * r * 0.22);
      cairo_fill (cr);
    }
}

/* One of the drawings, in a square of 44 that is scaled to `size`. */
static void
draw_kind (cairo_t *cr, Kind kind, gdouble size)
{
  guint i;

  cairo_save (cr);
  cairo_scale (cr, size / 44.0, size / 44.0);
  cairo_set_line_width (cr, 2);
  cairo_set_line_cap (cr, CAIRO_LINE_CAP_ROUND);
  cairo_set_line_join (cr, CAIRO_LINE_JOIN_ROUND);
  switch (kind)
    {
    case KIND_CPU:
      rounded (cr, 10, 10, 24, 24, 3);
      cairo_stroke (cr);
      rounded (cr, 16, 16, 12, 12, 1.5);
      cairo_fill (cr);
      for (i = 0; i < 4; i++)
        {
          gdouble at = 13.5 + i * 5.7;

          cairo_move_to (cr, at, 4); cairo_line_to (cr, at, 10);
          cairo_move_to (cr, at, 34); cairo_line_to (cr, at, 40);
          cairo_move_to (cr, 4, at); cairo_line_to (cr, 10, at);
          cairo_move_to (cr, 34, at); cairo_line_to (cr, 40, at);
        }
      cairo_stroke (cr);
      break;
    case KIND_GPU:
      cairo_move_to (cr, 4, 8); cairo_line_to (cr, 4, 38);
      cairo_stroke (cr);
      rounded (cr, 4, 12, 37, 19, 3);
      cairo_stroke (cr);
      cairo_arc (cr, 16, 21.5, 6, 0, 2 * G_PI);
      cairo_stroke (cr);
      cairo_arc (cr, 31, 21.5, 6, 0, 2 * G_PI);
      cairo_stroke (cr);
      blades (cr, 16, 21.5, 6, 4);
      blades (cr, 31, 21.5, 6, 4);
      cairo_move_to (cr, 10, 31); cairo_line_to (cr, 10, 35); cairo_line_to (cr, 24, 35); cairo_line_to (cr, 24, 31);
      cairo_stroke (cr);
      break;
    case KIND_DISK:
      rounded (cr, 8, 5, 28, 34, 4);
      cairo_stroke (cr);
      cairo_arc (cr, 22, 19, 9, 0, 2 * G_PI);
      cairo_stroke (cr);
      cairo_arc (cr, 22, 19, 2, 0, 2 * G_PI);
      cairo_fill (cr);
      cairo_move_to (cr, 14, 33); cairo_line_to (cr, 22, 33);
      cairo_stroke (cr);
      cairo_arc (cr, 29, 33, 1.5, 0, 2 * G_PI);
      cairo_fill (cr);
      break;
    case KIND_MEMORY:
      rounded (cr, 3, 13, 38, 16, 2);
      cairo_stroke (cr);
      for (i = 0; i < 4; i++)
        {
          rounded (cr, 7 + i * 8.5, 17, 5.5, 7, 1);
          cairo_fill (cr);
        }
      for (i = 0; i < 9; i++)
        {
          if (i == 4)
            continue;
          cairo_move_to (cr, 7 + i * 3.75, 29); cairo_line_to (cr, 7 + i * 3.75, 33);
        }
      cairo_stroke (cr);
      break;
    case KIND_BOARD:
      rounded (cr, 6, 5, 32, 34, 3);
      cairo_stroke (cr);
      rounded (cr, 11, 10, 11, 11, 1.5);
      cairo_stroke (cr);
      cairo_move_to (cr, 27, 10); cairo_line_to (cr, 27, 21);
      cairo_move_to (cr, 31, 10); cairo_line_to (cr, 31, 21);
      cairo_move_to (cr, 11, 27); cairo_line_to (cr, 33, 27);
      cairo_move_to (cr, 11, 32); cairo_line_to (cr, 26, 32);
      cairo_stroke (cr);
      cairo_arc (cr, 32, 33, 1.8, 0, 2 * G_PI);
      cairo_fill (cr);
      break;
    case KIND_CONTROLLER:
      cairo_arc (cr, 22, 22, 17, 0, 2 * G_PI);
      cairo_stroke (cr);
      blades (cr, 22, 22, 16, 5);
      break;
    case KIND_PUMP:
      cairo_arc (cr, 20, 24, 13, 0, 2 * G_PI);
      cairo_stroke (cr);
      cairo_arc (cr, 20, 24, 4, 0, 2 * G_PI);
      cairo_fill (cr);
      /* the way out, upwards, and a drop */
      cairo_move_to (cr, 20, 11); cairo_line_to (cr, 20, 5); cairo_line_to (cr, 38, 5);
      cairo_stroke (cr);
      cairo_move_to (cr, 38, 12);
      cairo_curve_to (cr, 34, 18, 34, 22, 38, 22);
      cairo_curve_to (cr, 42, 22, 42, 18, 38, 12);
      cairo_fill (cr);
      break;
    case KIND_STRIP:
      cairo_rectangle (cr, 4, 16, 36, 12);
      cairo_stroke (cr);
      for (i = 0; i < 4; i++)
        {
          cairo_arc (cr, 9.5 + i * 8.3, 22, 2.4, 0, 2 * G_PI);
          cairo_fill (cr);
        }
      break;
    case KIND_LIGHT:
      cairo_arc (cr, 22, 22, 8, 0, 2 * G_PI);
      cairo_fill (cr);
      for (i = 0; i < 8; i++)
        {
          gdouble a = i * G_PI / 4;

          cairo_move_to (cr, 22 + cos (a) * 13, 22 + sin (a) * 13);
          cairo_line_to (cr, 22 + cos (a) * 18, 22 + sin (a) * 18);
        }
      cairo_stroke (cr);
      break;
    default:   /* a thermometer */
      rounded (cr, 18, 5, 8, 24, 4);
      cairo_stroke (cr);
      cairo_arc (cr, 22, 32, 7, 0, 2 * G_PI);
      cairo_fill (cr);
      cairo_move_to (cr, 22, 14); cairo_line_to (cr, 22, 30);
      cairo_stroke (cr);
      break;
    }
  cairo_restore (cr);
}

static gboolean
on_draw_kind (GtkWidget *widget, cairo_t *cr, gpointer data)
{
  cairo_set_source_rgb (cr, 0.20, 0.56, 0.90);
  draw_kind (cr, (Kind) GPOINTER_TO_INT (data), gtk_widget_get_allocated_width (widget));
  return FALSE;
}

static GtkWidget *
picture_of (Kind kind, gint size)
{
  GtkWidget *area = gtk_drawing_area_new ();

  gtk_widget_set_size_request (area, size, size);
  gtk_widget_set_valign (area, GTK_ALIGN_CENTER);
  g_signal_connect (area, "draw", G_CALLBACK (on_draw_kind), GINT_TO_POINTER (kind));
  return area;
}

/* ---- telling the regulator ---- */

static gboolean
on_said (gpointer data)
{
  Panel *panel = data;

  panel->said_source = 0;
  gtk_revealer_set_reveal_child (GTK_REVEALER (panel->message_bar), FALSE);
  return G_SOURCE_REMOVE;
}

/* A line above the pages, which goes away by itself after a while. */
static void
say (Panel *panel, const gchar *text)
{
  if (panel->said_source != 0)
    g_source_remove (panel->said_source);
  panel->said_source = 0;
  gtk_label_set_text (GTK_LABEL (panel->message), text != NULL ? text : "");
  gtk_revealer_set_reveal_child (GTK_REVEALER (panel->message_bar), text != NULL);
  if (text != NULL)
    panel->said_source = g_timeout_add_seconds (12, on_said, panel);
}

static void
tell (Panel *panel, const gchar *line)
{
  GError *error = NULL;
  gchar *answer = mc_client_ask (panel->client, line, &error);

  if (answer == NULL)
    {
      say (panel, _("The regulator does not answer."));
      g_clear_error (&error);
    }
  else if (g_str_has_prefix (answer, "error "))
    {
      gchar *text = g_strdup_printf (_("The regulator refused: %s"), g_strstrip (answer + strlen ("error ")));

      say (panel, text);
      g_free (text);
    }
  else
    say (panel, NULL);
  g_free (answer);
  refresh (panel);
}

/* ---- asking first, and what takes an administrator ---- */

static gboolean
confirm (Panel *panel, const gchar *question, const gchar *detail, const gchar *yes)
{
  GtkWidget *dialog = gtk_message_dialog_new (GTK_WINDOW (panel->window), GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION,
                                              GTK_BUTTONS_NONE, "%s", question);
  gboolean answer;

  gtk_widget_set_name (dialog, "confirm");
  if (detail != NULL)
    gtk_message_dialog_format_secondary_text (GTK_MESSAGE_DIALOG (dialog), "%s", detail);
  gtk_dialog_add_buttons (GTK_DIALOG (dialog), _("_Cancel"), GTK_RESPONSE_CANCEL, yes, GTK_RESPONSE_ACCEPT, NULL);
  gtk_dialog_set_default_response (GTK_DIALOG (dialog), GTK_RESPONSE_CANCEL);
  answer = gtk_dialog_run (GTK_DIALOG (dialog)) == GTK_RESPONSE_ACCEPT;
  gtk_widget_destroy (dialog);
  return answer;
}

static void
on_setup_done (GObject *source, GAsyncResult *result, gpointer data)
{
  Panel *panel = data;
  GSubprocess *process = G_SUBPROCESS (source);
  gchar *errors = NULL;

  g_subprocess_communicate_utf8_finish (process, result, NULL, &errors, NULL);
  panel->working = FALSE;
  g_clear_pointer (&panel->more_key, g_free);
  if (g_subprocess_get_if_exited (process) && g_subprocess_get_exit_status (process) == 0)
    say (panel, NULL);
  else if (g_subprocess_get_if_exited (process) && g_subprocess_get_exit_status (process) == 126)
    say (panel, NULL);   /* the person closed the box of the password */
  else if (g_subprocess_get_if_exited (process) && g_subprocess_get_exit_status (process) == 127)
    say (panel, _("Not done: the password of an administrator was not given."));
  else
    {
      gchar *text = g_strdup_printf (_("It did not work: %s"),
                                     errors != NULL && *g_strstrip (errors) != '\0' ? errors : "?");

      say (panel, text);
      g_free (text);
    }
  g_free (errors);
  refresh (panel);
}

/* One of the things of setup.h, through pkexec: it asks for the password
 * by itself. MANZOLO_COOLING_SETUP_COMMAND, for the tests, is the command
 * that takes the place of "pkexec manzolo-coolingd". */
static void
setup (Panel *panel, const gchar *action, const gchar *argument)
{
  const gchar *told = g_getenv ("MANZOLO_COOLING_SETUP_COMMAND");
  GPtrArray *argv = g_ptr_array_new_with_free_func (g_free);
  gchar **words = NULL;
  GSubprocess *process;
  GError *error = NULL;
  guint i;

  if (panel->working)
    return;
  if (told != NULL && g_shell_parse_argv (told, NULL, &words, NULL))
    for (i = 0; words[i] != NULL; i++)
      g_ptr_array_add (argv, g_strdup (words[i]));
  else
    {
      g_ptr_array_add (argv, g_strdup ("pkexec"));
      g_ptr_array_add (argv, g_strdup (SBINDIR "/manzolo-coolingd"));
    }
  g_strfreev (words);
  g_ptr_array_add (argv, g_strdup ("--setup"));
  g_ptr_array_add (argv, g_strdup (action));
  if (argument != NULL)
    g_ptr_array_add (argv, g_strdup (argument));
  g_ptr_array_add (argv, NULL);

  process = g_subprocess_newv ((const gchar *const *) argv->pdata,
                               G_SUBPROCESS_FLAGS_STDOUT_SILENCE | G_SUBPROCESS_FLAGS_STDERR_PIPE, &error);
  g_ptr_array_free (argv, TRUE);
  if (process == NULL)
    {
      say (panel, _("The password of an administrator cannot be asked for: pkexec is missing (package pkexec, or policykit-1)."));
      g_clear_error (&error);
      return;
    }
  panel->working = TRUE;
  g_clear_pointer (&panel->more_key, g_free);
  g_subprocess_communicate_utf8_async (process, NULL, NULL, on_setup_done, panel);
  g_object_unref (process);
  refresh (panel);
}

/* ---- a row of the fans ---- */

static void
row_free (gpointer data)
{
  Row *row = data;

  if (row->send_source != 0)
    g_source_remove (row->send_source);
  g_free (row->id);
  g_free (row->shown_name);
  g_free (row);
}

static gboolean
on_send_speed (gpointer data)
{
  Row *row = data;
  gchar *line = g_strdup_printf ("manual %s %d", row->id,
                                 (gint) gtk_range_get_value (GTK_RANGE (row->scale)));

  row->send_source = 0;
  tell (row->panel, line);
  g_free (line);
  return G_SOURCE_REMOVE;
}

static void
on_scale (GtkRange *range, gpointer data)
{
  Row *row = data;

  if (gtk_range_get_value (range) < row->min)
    {
      gtk_range_set_value (range, row->min);     /* comes back here with the right value */
      return;
    }
  if (row->panel->updating)
    return;
  row->touched = g_get_monotonic_time ();
  if (row->send_source != 0)
    g_source_remove (row->send_source);
  row->send_source = g_timeout_add (300, on_send_speed, row);
}

static gboolean
on_toggle (GtkSwitch *toggle, gboolean automatic, gpointer data)
{
  Row *row = data;
  gchar *line;

  if (row->panel->updating)
    return FALSE;
  row->touched = g_get_monotonic_time ();
  line = g_strdup_printf ("mode %s %s", row->id, automatic ? "auto" : "manual");
  tell (row->panel, line);
  g_free (line);
  return TRUE;    /* the switch moves when the regulator says it did */
}

static void
on_rename (GtkMenuItem *item, gpointer data)
{
  Row *row = data;
  GtkWidget *dialog = gtk_dialog_new_with_buttons (_("Rename"), GTK_WINDOW (row->panel->window),
                                                   GTK_DIALOG_MODAL | GTK_DIALOG_USE_HEADER_BAR,
                                                   _("_Cancel"), GTK_RESPONSE_CANCEL,
                                                   _("_Rename"), GTK_RESPONSE_OK, NULL);
  GtkWidget *entry = gtk_entry_new ();

  gtk_widget_set_name (dialog, "rename");
  gtk_entry_set_text (GTK_ENTRY (entry), row->shown_name != NULL ? row->shown_name : "");
  gtk_entry_set_max_length (GTK_ENTRY (entry), 60);
  gtk_entry_set_activates_default (GTK_ENTRY (entry), TRUE);
  g_object_set (entry, "margin", 14, NULL);
  gtk_container_add (GTK_CONTAINER (gtk_dialog_get_content_area (GTK_DIALOG (dialog))), entry);
  gtk_dialog_set_default_response (GTK_DIALOG (dialog), GTK_RESPONSE_OK);
  gtk_widget_show_all (dialog);
  if (gtk_dialog_run (GTK_DIALOG (dialog)) == GTK_RESPONSE_OK)
    {
      gchar *line = g_strdup_printf ("name %s %s", row->id, gtk_entry_get_text (GTK_ENTRY (entry)));

      tell (row->panel, line);
      g_free (line);
    }
  gtk_widget_destroy (dialog);
}

static void
on_identify (GtkMenuItem *item, gpointer data)
{
  Row *row = data;
  gchar *line = g_strconcat ("identify ", row->id, NULL);

  tell (row->panel, line);
  g_free (line);
}

static void
on_move (GtkMenuItem *item, gpointer data)
{
  Row *row = data;
  gchar *line = g_strdup_printf ("move %s %s", row->id, (const gchar *) g_object_get_data (G_OBJECT (item), "where"));

  tell (row->panel, line);
  g_free (line);
}

static void
on_calibrate (GtkMenuItem *item, gpointer data)
{
  Row *row = data;
  GtkWidget *dialog = gtk_message_dialog_new (GTK_WINDOW (row->panel->window), GTK_DIALOG_MODAL,
                                              GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE,
                                              _("Look for the slowest speed of \"%s\"?"),
                                              row->shown_name != NULL ? row->shown_name : row->id);

  gtk_widget_set_name (dialog, "calibrate");
  gtk_message_dialog_format_secondary_text (GTK_MESSAGE_DIALOG (dialog), "%s",
      _("The fan slows down five points every ten seconds until it stops, for a minute or so; "
        "then it goes back to its speed, and its minimum becomes the slowest speed at which it still turned, "
        "with a margin. If something gets hot in the meantime the search is given up."));
  gtk_dialog_add_buttons (GTK_DIALOG (dialog), _("_Cancel"), GTK_RESPONSE_CANCEL, _("_Look for it"), GTK_RESPONSE_OK, NULL);
  if (gtk_dialog_run (GTK_DIALOG (dialog)) == GTK_RESPONSE_OK)
    {
      gchar *line = g_strconcat ("calibrate ", row->id, NULL);

      tell (row->panel, line);
      g_free (line);
    }
  gtk_widget_destroy (dialog);
}

static void
on_pump (GtkCheckMenuItem *item, gpointer data)
{
  Row *row = data;
  gchar *line;

  if (row->panel->updating)
    return;
  line = g_strdup_printf ("pump %s %s", row->id, gtk_check_menu_item_get_active (item) ? "true" : "false");
  tell (row->panel, line);
  g_free (line);
}

static void
on_drop (GtkMenuItem *item, gpointer data)
{
  Row *row = data;
  gchar *question = g_strdup_printf (_("Stop driving \"%s\"?"), row->shown_name != NULL ? row->shown_name : row->id);

  if (confirm (row->panel, question,
               _("The regulator leaves it at the safe speed and gives it back to who drove it before (the BIOS, "
                 "or the controller by itself). You can take it again from \"Other hardware\"."),
               _("_Stop driving it")))
    {
      gchar *line = g_strconcat ("drop ", row->id, NULL);

      tell (row->panel, line);
      g_free (line);
    }
  g_free (question);
}

static void no_wheel (GtkWidget *widget);

static GtkWidget *
row_menu (Row *row)
{
  GtkWidget *button = gtk_menu_button_new (), *menu = gtk_menu_new (), *item;

  gtk_button_set_image (GTK_BUTTON (button), gtk_image_new_from_icon_name ("view-more-symbolic", GTK_ICON_SIZE_BUTTON));
  gtk_button_set_relief (GTK_BUTTON (button), GTK_RELIEF_NONE);
  gtk_widget_set_valign (button, GTK_ALIGN_CENTER);
  item = gtk_menu_item_new_with_mnemonic (_("_Rename…"));
  g_signal_connect (item, "activate", G_CALLBACK (on_rename), row);
  gtk_menu_shell_append (GTK_MENU_SHELL (menu), item);
  item = gtk_menu_item_new_with_mnemonic (_("_Which one is it? Full speed for ten seconds"));
  g_signal_connect (item, "activate", G_CALLBACK (on_identify), row);
  gtk_menu_shell_append (GTK_MENU_SHELL (menu), item);
  row->calibrate = gtk_menu_item_new_with_mnemonic (_("_Look for its slowest speed…"));
  g_signal_connect (row->calibrate, "activate", G_CALLBACK (on_calibrate), row);
  gtk_menu_shell_append (GTK_MENU_SHELL (menu), row->calibrate);
  gtk_menu_shell_append (GTK_MENU_SHELL (menu), gtk_separator_menu_item_new ());
  item = gtk_menu_item_new_with_mnemonic (_("Move _up in this list"));
  g_object_set_data (G_OBJECT (item), "where", "up");
  g_signal_connect (item, "activate", G_CALLBACK (on_move), row);
  gtk_menu_shell_append (GTK_MENU_SHELL (menu), item);
  item = gtk_menu_item_new_with_mnemonic (_("Move _down in this list"));
  g_object_set_data (G_OBJECT (item), "where", "down");
  g_signal_connect (item, "activate", G_CALLBACK (on_move), row);
  gtk_menu_shell_append (GTK_MENU_SHELL (menu), item);
  gtk_menu_shell_append (GTK_MENU_SHELL (menu), gtk_separator_menu_item_new ());
  row->pump_item = gtk_check_menu_item_new_with_mnemonic (_("It is a _pump: never stopped, never below 30%"));
  g_signal_connect (row->pump_item, "toggled", G_CALLBACK (on_pump), row);
  gtk_menu_shell_append (GTK_MENU_SHELL (menu), row->pump_item);
  row->drop_item = gtk_menu_item_new_with_mnemonic (_("_Stop driving it…"));
  g_signal_connect (row->drop_item, "activate", G_CALLBACK (on_drop), row);
  gtk_menu_shell_append (GTK_MENU_SHELL (menu), row->drop_item);
  gtk_widget_show_all (menu);
  gtk_menu_button_set_popup (GTK_MENU_BUTTON (button), menu);
  return button;
}

static GtkWidget *
dim_label (const gchar *text)
{
  GtkWidget *label = gtk_label_new (text);

  gtk_style_context_add_class (gtk_widget_get_style_context (label), "dim-label");
  gtk_label_set_xalign (GTK_LABEL (label), 0);
  return label;
}

static gboolean
on_draw_row (GtkWidget *widget, cairo_t *cr, gpointer data)
{
  Row *row = data;

  cairo_set_source_rgb (cr, 0.20, 0.56, 0.90);
  draw_kind (cr, row->pump ? KIND_PUMP : KIND_CONTROLLER, gtk_widget_get_allocated_width (widget));
  return FALSE;
}

static Row *
row_new (Panel *panel, const gchar *id)
{
  Row *row = g_new0 (Row, 1);
  GtkWidget *grid = gtk_grid_new (), *names = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 10);
  GtkWidget *automatic = gtk_label_new (_("Automatic"));
  PangoAttrList *bold = pango_attr_list_new ();
  gchar *name;

  row->panel = panel;
  row->id = g_strdup (id);
  row->row = gtk_list_box_row_new ();
  gtk_list_box_row_set_activatable (GTK_LIST_BOX_ROW (row->row), FALSE);
  gtk_list_box_row_set_selectable (GTK_LIST_BOX_ROW (row->row), FALSE);
  name = g_strconcat ("row-", id, NULL);
  gtk_widget_set_name (row->row, name);
  g_free (name);

  gtk_grid_set_column_spacing (GTK_GRID (grid), 12);
  gtk_container_set_border_width (GTK_CONTAINER (grid), 4);
  g_object_set (grid, "margin-start", 8, "margin-end", 4, NULL);
  row->picture = gtk_drawing_area_new ();
  gtk_widget_set_size_request (row->picture, 26, 26);
  gtk_widget_set_valign (row->picture, GTK_ALIGN_CENTER);
  g_signal_connect (row->picture, "draw", G_CALLBACK (on_draw_row), row);
  gtk_grid_attach (GTK_GRID (grid), row->picture, -1, 0, 1, 1);

  row->name = gtk_label_new (NULL);
  gtk_widget_set_name (row->name, "fan-name");
  gtk_label_set_xalign (GTK_LABEL (row->name), 0);
  pango_attr_list_insert (bold, pango_attr_weight_new (PANGO_WEIGHT_BOLD));
  gtk_label_set_attributes (GTK_LABEL (row->name), bold);
  pango_attr_list_unref (bold);
  row->detail = dim_label (NULL);
  gtk_label_set_ellipsize (GTK_LABEL (row->detail), PANGO_ELLIPSIZE_END);
  gtk_box_pack_start (GTK_BOX (names), row->name, FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (names), row->detail, FALSE, FALSE, 0);
  gtk_widget_set_hexpand (names, TRUE);
  gtk_widget_set_size_request (names, 260, -1);
  gtk_grid_attach (GTK_GRID (grid), names, 0, 0, 1, 1);

  row->rpm = gtk_label_new (NULL);
  gtk_label_set_xalign (GTK_LABEL (row->rpm), 1);
  gtk_label_set_width_chars (GTK_LABEL (row->rpm), 13);
  gtk_grid_attach (GTK_GRID (grid), row->rpm, 1, 0, 1, 1);

  /* one bar says the speed and takes it: filled to where the fan is, with a
   * handle only when the speed is given by hand */
  row->percent = gtk_label_new (NULL);
  gtk_label_set_xalign (GTK_LABEL (row->percent), 1);
  gtk_label_set_width_chars (GTK_LABEL (row->percent), 5);

  row->automatic = automatic;
  gtk_grid_attach (GTK_GRID (grid), automatic, 4, 0, 1, 1);
  row->toggle = gtk_switch_new ();
  gtk_widget_set_valign (row->toggle, GTK_ALIGN_CENTER);
  g_signal_connect (row->toggle, "state-set", G_CALLBACK (on_toggle), row);
  gtk_grid_attach (GTK_GRID (grid), row->toggle, 5, 0, 1, 1);

  row->scale = gtk_scale_new_with_range (GTK_ORIENTATION_HORIZONTAL, 0, 100, 1);
  no_wheel (row->scale);
  gtk_scale_set_draw_value (GTK_SCALE (row->scale), FALSE);
  gtk_style_context_add_class (gtk_widget_get_style_context (row->scale), "mc-bar");
  gtk_widget_set_size_request (row->scale, 240, -1);
  gtk_widget_set_valign (row->scale, GTK_ALIGN_CENTER);
  g_signal_connect (row->scale, "value-changed", G_CALLBACK (on_scale), row);
  gtk_grid_attach (GTK_GRID (grid), row->scale, 2, 0, 1, 1);
  gtk_grid_attach (GTK_GRID (grid), row->percent, 3, 0, 1, 1);
  row->menu = row_menu (row);
  gtk_grid_attach (GTK_GRID (grid), row->menu, 7, 0, 1, 1);

  gtk_container_add (GTK_CONTAINER (row->row), grid);
  gtk_widget_show_all (row->row);
  return row;
}

/* What the regulator says decided the speed, in the words of the person. */
static gchar *
why_text (const gchar *why)
{
  if (why == NULL || *why == '\0')
    return g_strdup ("");
  if (strcmp (why, "by hand") == 0)
    return g_strdup (_("by hand"));
  if (g_str_has_prefix (why, "safe speed"))
    return g_strdup (_("safe speed: a sensor cannot be read"));
  if (g_str_has_prefix (why, "critical"))
    return g_strdup (_("critical temperature"));
  if (g_str_has_prefix (why, "looking for"))
    return g_strdup (_("looking for its slowest speed…"));
  if (g_str_has_prefix (why, "full speed"))
    return g_strdup (_("full speed for ten seconds: this is the one"));
  if (g_str_has_suffix (why, ", busy"))
    {
      /* "cpu 58°C, busy": the curve looks ahead */
      gchar *curve = g_strndup (why, strlen (why) - strlen (", busy"));
      gchar *text = g_strdup_printf (_("%s, under load"), curve);

      g_free (curve);
      return text;
    }
  return g_strdup (why);
}

static void
row_fill (Row *row, GKeyFile *status, const gchar *group)
{
  gchar *name = g_key_file_get_string (status, group, "name", NULL);
  gchar *mode = g_key_file_get_string (status, group, "mode", NULL);
  gchar *why = g_key_file_get_string (status, group, "why", NULL);
  gchar *reason = why_text (why), *text;
  gboolean pump = g_key_file_get_boolean (status, group, "pump", NULL);
  gboolean present = g_key_file_get_boolean (status, group, "present", NULL);
  gboolean manual = g_strcmp0 (mode, "manual") == 0;
  gboolean busy = g_get_monotonic_time () - row->touched < 3 * G_USEC_PER_SEC || row->send_source != 0;
  gint duty = g_key_file_get_integer (status, group, "duty", NULL);
  gint min = g_key_file_get_integer (status, group, "min", NULL);
  /* a fan nobody here drives: what it is doing, and nothing to touch */
  gboolean driven = g_str_has_prefix (group, "channel ");

  if (!driven)
    {
      g_free (name);
      name = g_key_file_get_string (status, group, "label", NULL);
      if (name == NULL || *name == '\0')
        {
          g_free (name);
          name = g_strdup (row->id);
        }
      present = TRUE;
      g_free (reason);
      reason = g_strdup (g_key_file_get_boolean (status, group, "firmware", NULL) ? _("driven by the BIOS") : "");
    }
  gtk_widget_set_visible (row->automatic, driven);
  gtk_widget_set_visible (row->toggle, driven);
  gtk_widget_set_visible (row->scale, driven);
  gtk_widget_set_visible (row->menu, driven);

  g_free (row->shown_name);
  row->shown_name = g_strdup (name);
  if (row->pump != pump)
    {
      row->pump = pump;
      gtk_widget_queue_draw (row->picture);
    }
  gtk_widget_set_sensitive (row->calibrate, row->panel->may_write && !pump
                                            && g_key_file_has_key (status, group, "rpm", NULL)
                                            && !g_key_file_get_boolean (status, group, "calibrating", NULL));
  text = pump ? g_strdup_printf (_("%s (pump)"), name) : g_strdup (name);
  gtk_label_set_text (GTK_LABEL (row->name), text);
  g_free (text);

  /* why it turns as it does; what the system calls it is said when the pointer stops on the name */
  if (!present)
    text = g_strdup (_("not found: is it plugged in?"));
  else
    text = g_strdup (reason);
  gtk_label_set_text (GTK_LABEL (row->detail), text);
  gtk_widget_set_tooltip_text (row->name, row->id);
  g_free (text);

  if (g_key_file_has_key (status, group, "rpm", NULL))
    text = g_strdup_printf (_("%d rpm"), g_key_file_get_integer (status, group, "rpm", NULL));
  else
    text = g_strdup ("");
  gtk_label_set_text (GTK_LABEL (row->rpm), text);
  g_free (text);

  text = duty >= 0 ? g_strdup_printf ("%d%%", duty) : g_strdup ("–");
  gtk_label_set_text (GTK_LABEL (row->percent), text);
  g_free (text);

  /* the bar is always the whole of the speed, so that half is in the middle;
   * by hand the handle does not go below the slowest speed of the fan */
  row->min = manual ? min : 0;
  if (!busy)
    {
      gtk_switch_set_state (GTK_SWITCH (row->toggle), !manual);
      gtk_range_set_value (GTK_RANGE (row->scale),
                           manual ? g_key_file_get_integer (status, group, "manual", NULL) : CLAMP (duty, 0, 100));
    }
  gtk_check_menu_item_set_active (GTK_CHECK_MENU_ITEM (row->pump_item), pump);
  gtk_widget_set_sensitive (row->pump_item, row->panel->may_write);
  gtk_widget_set_sensitive (row->drop_item, row->panel->may_write);
  gtk_widget_set_sensitive (row->toggle, row->panel->may_write);
  gtk_widget_set_sensitive (row->scale, row->panel->may_write && manual);

  g_free (reason);
  g_free (why);
  g_free (mode);
  g_free (name);
}

/* ---- the lists ---- */

static void
empty (GtkWidget *container)
{
  GList *children = gtk_container_get_children (GTK_CONTAINER (container)), *l;

  for (l = children; l != NULL; l = l->next)
    gtk_widget_destroy (l->data);
  g_list_free (children);
}

/* The groups that begin with `prefix`, in the order of the answer. */
static gchar **
groups_of (GKeyFile *status, const gchar *prefix)
{
  gchar **groups = g_key_file_get_groups (status, NULL);
  GPtrArray *found = g_ptr_array_new ();
  guint i;

  for (i = 0; groups[i] != NULL; i++)
    if (g_str_has_prefix (groups[i], prefix))
      g_ptr_array_add (found, g_strdup (groups[i]));
  g_ptr_array_add (found, NULL);
  g_strfreev (groups);
  return (gchar **) g_ptr_array_free (found, FALSE);
}

/* A page for hardware this computer does not have is not shown; if it was the one in front, the first that is left comes forward */
static void
page_shown (Panel *panel, const gchar *name, gboolean shown)
{
  GtkStack *stack = GTK_STACK (panel->stack);
  GtkWidget *page = gtk_stack_get_child_by_name (stack, name);
  GList *pages, *l;

  gtk_widget_set_visible (page, shown);
  if (shown || gtk_stack_get_visible_child (stack) != page)
    return;
  pages = gtk_container_get_children (GTK_CONTAINER (stack));
  for (l = pages; l != NULL; l = l->next)
    if (gtk_widget_get_visible (l->data))
      {
        gtk_stack_set_visible_child (stack, l->data);
        break;
      }
  g_list_free (pages);
}

static void
fill_fans (Panel *panel, GKeyFile *status)
{
  /* with a regulator its channels; without, the fans as they are */
  const gchar *prefix = panel->only_looking ? "fan " : "channel ";
  gchar **groups = groups_of (status, prefix);
  gchar *key = g_strjoinv ("|", groups);
  guint i;

  if (g_strcmp0 (key, panel->rows_key) != 0)
    {
      /* other channels than before: the list is made again */
      g_hash_table_remove_all (panel->rows);
      empty (panel->fans);
      for (i = 0; groups[i] != NULL; i++)
        {
          Row *row = row_new (panel, groups[i] + strlen (prefix));

          g_hash_table_insert (panel->rows, row->id, row);
          gtk_container_add (GTK_CONTAINER (panel->fans), row->row);
        }
      g_free (panel->rows_key);
      panel->rows_key = g_strdup (key);
    }
  for (i = 0; groups[i] != NULL; i++)
    row_fill (g_hash_table_lookup (panel->rows, groups[i] + strlen (prefix)), status, groups[i]);
  g_free (key);
  page_shown (panel, "fans", groups[0] != NULL);
  g_strfreev (groups);
}

static gchar *
degrees (GKeyFile *status, const gchar *group)
{
  gchar *text = g_key_file_get_string (status, group, "celsius", NULL);
  gchar *shown;

  if (text == NULL)
    return g_strdup (_("not plugged in"));
  shown = g_strdup_printf ("%.1f °C", g_ascii_strtod (text, NULL));
  g_free (text);
  return shown;
}

/* From which temperature a thing is warm, and from which it is too hot:
 * what is usual for that kind of thing, not what its maker promises. */
static void
limits_of (const gchar *id, gdouble *warm, gdouble *hot)
{
  switch (kind_of (id))
    {
    case KIND_CPU:        *warm = 70; *hot = 85; break;
    case KIND_GPU:        *warm = 75; *hot = 88; break;
    case KIND_DISK:
      if (g_str_has_prefix (id, "nvme"))
        { *warm = 60; *hot = 75; }
      else
        { *warm = 45; *hot = 55; }
      break;
    case KIND_MEMORY:     *warm = 55; *hot = 70; break;
    case KIND_BOARD:      *warm = 65; *hot = 85; break;
    case KIND_CONTROLLER: *warm = 45; *hot = 55; break;
    default:              *warm = 60; *hot = 80; break;
    }
}

/* 0 as it should be, 1 warm, 2 too hot. */
static gint
heat_of (const gchar *id, gdouble celsius)
{
  gdouble warm, hot;

  limits_of (id, &warm, &hot);
  return celsius >= hot ? 2 : celsius >= warm ? 1 : 0;
}

static const gchar *const heat_colours[] = { NULL, "#e5a50a", "#ed333b" };
static const gdouble heat_rgb[][3] = { { 0.38, 0.63, 0.92 }, { 0.90, 0.65, 0.04 }, { 0.93, 0.20, 0.23 } };

static gboolean
on_draw_bar (GtkWidget *widget, cairo_t *cr, gpointer data)
{
  gdouble width = gtk_widget_get_allocated_width (widget), height = gtk_widget_get_allocated_height (widget);
  gdouble celsius = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (widget), "tenths")) / 10.0;
  const gchar *id = g_object_get_data (G_OBJECT (widget), "id");
  gdouble warm, hot, part, y = (height - 6) / 2;
  gint heat = heat_of (id, celsius);
  GdkRGBA ink;

  limits_of (id, &warm, &hot);
  /* full a little after "too hot", empty at the temperature of a room */
  part = CLAMP ((celsius - 20) / (hot + 10 - 20), 0.04, 1);
  gtk_style_context_get_color (gtk_widget_get_style_context (widget), GTK_STATE_FLAG_NORMAL, &ink);
  cairo_set_source_rgba (cr, ink.red, ink.green, ink.blue, 0.13);
  rounded (cr, 0, y, width, 6, 3);
  cairo_fill (cr);
  cairo_set_source_rgba (cr, heat_rgb[heat][0], heat_rgb[heat][1], heat_rgb[heat][2], heat == 0 ? 0.75 : 1);
  rounded (cr, 0, y, MAX (6, width * part), 6, 3);
  cairo_fill (cr);
  return FALSE;
}

/* The card of one kind of thing, with its sensors: NULL when it has none. */
static GtkWidget *
card_new (Panel *panel, GKeyFile *status, gchar **groups, guint kind, guint *lines)
{
  GtkWidget *card = NULL, *rows = NULL;
  gint line = 0;
  guint i;

  for (i = 0; groups[i] != NULL; i++)
    {
      const gchar *id = groups[i] + strlen ("sensor ");
      gchar *label, *device, *text;
      GtkWidget *name, *value, *bar;

      if (kind_of (id) != kind || !g_key_file_has_key (status, groups[i], "celsius", NULL))
        continue;
      if (card == NULL)
        {
          GtkWidget *head = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 12), *title = gtk_label_new (NULL);
          gchar *markup = g_markup_printf_escaped ("<span size=\"large\" weight=\"bold\">%s</span>", _(kind_names[kind]));
          gchar *name_of_card = g_strdup_printf ("card-%u", kind);

          card = gtk_box_new (GTK_ORIENTATION_VERTICAL, 10);
          gtk_widget_set_name (card, name_of_card);
          g_free (name_of_card);
          gtk_style_context_add_class (gtk_widget_get_style_context (card), "mc-card");
          gtk_label_set_markup (GTK_LABEL (title), markup);
          g_free (markup);
          gtk_label_set_xalign (GTK_LABEL (title), 0);
          gtk_label_set_ellipsize (GTK_LABEL (title), PANGO_ELLIPSIZE_END);
          panel->hottest[kind] = gtk_label_new (NULL);
          gtk_box_pack_start (GTK_BOX (head), picture_of (kind, 40), FALSE, FALSE, 0);
          gtk_box_pack_start (GTK_BOX (head), title, TRUE, TRUE, 0);
          gtk_box_pack_end (GTK_BOX (head), panel->hottest[kind], FALSE, FALSE, 0);
          gtk_box_pack_start (GTK_BOX (card), head, FALSE, FALSE, 0);
          rows = gtk_grid_new ();
          gtk_grid_set_column_spacing (GTK_GRID (rows), 12);
          gtk_grid_set_row_spacing (GTK_GRID (rows), 5);
          gtk_box_pack_start (GTK_BOX (card), rows, FALSE, FALSE, 0);
        }
      label = g_key_file_get_string (status, groups[i], "label", NULL);
      device = g_key_file_get_string (status, groups[i], "device", NULL);
      if (device != NULL && label != NULL && *label != '\0')
        text = g_strdup_printf ("%s · %s", device, label);
      else if (device != NULL)
        text = g_strdup (device);
      else if (label != NULL && *label != '\0')
        text = g_strdup (label);
      else if (kind == KIND_MEMORY)
        text = g_strdup_printf (_("Module %d"), line + 1);
      else
        text = g_strdup (id);
      name = gtk_label_new (text);
      gtk_label_set_xalign (GTK_LABEL (name), 0);
      gtk_label_set_ellipsize (GTK_LABEL (name), PANGO_ELLIPSIZE_END);
      gtk_widget_set_hexpand (name, TRUE);
      gtk_widget_set_tooltip_text (name, id);
      bar = gtk_drawing_area_new ();
      gtk_widget_set_size_request (bar, 70, 10);
      gtk_widget_set_valign (bar, GTK_ALIGN_CENTER);
      g_object_set_data_full (G_OBJECT (bar), "id", g_strdup (id), g_free);
      g_signal_connect (bar, "draw", G_CALLBACK (on_draw_bar), NULL);
      value = gtk_label_new (NULL);
      gtk_label_set_xalign (GTK_LABEL (value), 1);
      gtk_label_set_width_chars (GTK_LABEL (value), 8);
      gtk_grid_attach (GTK_GRID (rows), name, 0, line, 1, 1);
      gtk_grid_attach (GTK_GRID (rows), bar, 1, line, 1, 1);
      gtk_grid_attach (GTK_GRID (rows), value, 2, line++, 1, 1);
      g_hash_table_insert (panel->values, g_strdup (id), value);
      g_hash_table_insert (panel->bars, g_strdup (id), bar);
      g_free (text);
      g_free (device);
      g_free (label);
    }
  *lines = line;
  return card;
}

/* The temperatures, a card for each kind of thing, laid in columns each
 * under the shortest. A probe that is not plugged in is left out. What is
 * warm is amber, what is too hot is red: the card says it too. */
static void
fill_sensors (Panel *panel, GKeyFile *status)
{
  gchar **groups = groups_of (status, "sensor ");
  GString *key = g_string_new (NULL);
  gdouble hottest[G_N_ELEMENTS (kind_names)];
  gint worst[G_N_ELEMENTS (kind_names)];
  guint i, kind;

  g_string_append_printf (key, "%u|", panel->columns);
  for (i = 0; groups[i] != NULL; i++)
    if (g_key_file_has_key (status, groups[i], "celsius", NULL))
      g_string_append_printf (key, "%s|", groups[i]);

  if (g_strcmp0 (key->str, panel->values_key) != 0)
    {
      GtkWidget *columns[3];
      guint height[3] = { 0, 0, 0 }, count = CLAMP (panel->columns, 1, 3);

      g_hash_table_remove_all (panel->values);
      g_hash_table_remove_all (panel->bars);
      empty (panel->sensors);
      for (i = 0; i < count; i++)
        {
          columns[i] = gtk_box_new (GTK_ORIENTATION_VERTICAL, 12);
          gtk_box_pack_start (GTK_BOX (panel->sensors), columns[i], TRUE, TRUE, 0);
        }
      for (kind = 0; kind < G_N_ELEMENTS (kind_names); kind++)
        {
          guint lines = 0, shortest = 0;

          panel->hottest[kind] = NULL;
          panel->cards[kind] = card_new (panel, status, groups, kind, &lines);
          if (panel->cards[kind] == NULL)
            continue;
          for (i = 1; i < count; i++)
            if (height[i] < height[shortest])
              shortest = i;
          /* a card is its head, worth three lines, and its lines */
          height[shortest] += lines + 3;
          gtk_box_pack_start (GTK_BOX (columns[shortest]), panel->cards[kind], FALSE, FALSE, 0);
        }
      gtk_widget_show_all (panel->sensors);
      g_free (panel->values_key);
      panel->values_key = g_strdup (key->str);
    }

  for (kind = 0; kind < G_N_ELEMENTS (kind_names); kind++)
    {
      hottest[kind] = -1000;
      worst[kind] = 0;
    }
  for (i = 0; groups[i] != NULL; i++)
    {
      const gchar *id = groups[i] + strlen ("sensor ");
      GtkWidget *value = g_hash_table_lookup (panel->values, id), *bar = g_hash_table_lookup (panel->bars, id);
      gchar *number = g_key_file_get_string (status, groups[i], "celsius", NULL);

      if (value != NULL && number != NULL)
        {
          gdouble celsius = g_ascii_strtod (number, NULL);
          gint heat = heat_of (id, celsius);
          gchar *markup = heat == 0 ? g_strdup_printf ("%.1f °C", celsius)
                                    : g_strdup_printf ("<span foreground=\"%s\" weight=\"bold\">%.1f °C</span>",
                                                       heat_colours[heat], celsius);

          gtk_label_set_markup (GTK_LABEL (value), markup);
          g_free (markup);
          g_object_set_data (G_OBJECT (bar), "tenths", GINT_TO_POINTER ((gint) (celsius * 10)));
          gtk_widget_queue_draw (bar);
          kind = kind_of (id);
          hottest[kind] = MAX (hottest[kind], celsius);
          worst[kind] = MAX (worst[kind], heat);
        }
      g_free (number);
    }
  for (kind = 0; kind < G_N_ELEMENTS (kind_names); kind++)
    if (panel->hottest[kind] != NULL && hottest[kind] > -1000)
      {
        GtkStyleContext *style = gtk_widget_get_style_context (panel->cards[kind]);
        gchar *markup = worst[kind] == 0
          ? g_strdup_printf ("<span size=\"xx-large\" weight=\"bold\">%.0f °C</span>", hottest[kind])
          : g_strdup_printf ("<span size=\"xx-large\" weight=\"bold\" foreground=\"%s\">%.0f °C</span>",
                             heat_colours[worst[kind]], hottest[kind]);

        gtk_label_set_markup (GTK_LABEL (panel->hottest[kind]), markup);
        g_free (markup);
        /* the card itself tells, from far away */
        if (worst[kind] == 1) gtk_style_context_add_class (style, "warm"); else gtk_style_context_remove_class (style, "warm");
        if (worst[kind] == 2) gtk_style_context_add_class (style, "hot"); else gtk_style_context_remove_class (style, "hot");
      }
  g_string_free (key, TRUE);
  g_strfreev (groups);
}

/* The cards are laid again when the window gets wide or narrow enough for
 * one column more or less. */
static gboolean
on_relay (gpointer data)
{
  refresh (data);
  return G_SOURCE_REMOVE;
}

static void
on_sensors_width (GtkWidget *widget, GdkRectangle *allocation, gpointer data)
{
  Panel *panel = data;
  guint columns = allocation->width >= 1000 ? 3 : allocation->width >= 620 ? 2 : 1;

  if (columns != panel->columns)
    {
      panel->columns = columns;
      g_idle_add (on_relay, panel);
    }
}

/* ---- the lights ---- */

static const gchar *const light_ids[] = { "off", "fixed", "rainbow", "shift", "pulse", "wave", "visor", "marquee", "blink", "sequential" };
static const gchar *const light_names[] = {
  N_("Off"), N_("One colour"), N_("Rainbow"), N_("From one colour to the other"), N_("Breathing"), N_("Wave"),
  N_("Visor"), N_("Running lights"), N_("Blinking"), N_("One after the other"),
};
static const guint8 light_colours[] = { 0, 1, 0, 2, 2, 2, 2, 1, 2, 1 };
static const gchar *const speed_ids[] = { "slow", "medium", "fast" };
static const gchar *const speed_names[] = { N_("Slow"), N_("Medium"), N_("Fast") };

typedef struct
{
  Panel     *panel;
  gchar     *id;
  gchar     *shown;
  GtkWidget *mode, *first, *second, *speed, *brightness, *leds;
  guint      soon;     /* the brightness is told when the hand has stopped */
  guint      counted;  /* and so is the number of lights */
} Light;

static void
light_free (gpointer data)
{
  Light *light = data;

  if (light->soon != 0)
    g_source_remove (light->soon);
  g_free (light->id);
  g_free (light->shown);
  g_free (light);
}

/* What can be chosen for the effect that is chosen. */
static void
light_sensitive (Light *light)
{
  const gchar *chosen = gtk_combo_box_get_active_id (GTK_COMBO_BOX (light->mode));
  gint mode = -1;   /* "as it is" */
  guint each;
  gboolean may = light->panel->may_write && !light->panel->only_looking;

  /* by its name: not every light has every effect in its list */
  for (each = 0; chosen != NULL && each < G_N_ELEMENTS (light_ids); each++)
    if (strcmp (chosen, light_ids[each]) == 0)
      mode = each;
  gtk_widget_set_sensitive (light->mode, may);
  gtk_widget_set_sensitive (light->first, may && mode >= 0 && light_colours[mode] >= 1);
  gtk_widget_set_sensitive (light->second, may && mode >= 0 && light_colours[mode] >= 2);
  gtk_widget_set_sensitive (light->speed, may && mode >= 2);
  /* an effect with no colours of ours has no brightness either: these
   * devices are dimmed by dimming the colours, and it has none to dim */
  gtk_widget_set_sensitive (light->brightness, may && mode >= 1 && light_colours[mode] >= 1);
  gtk_widget_set_tooltip_text (light->brightness, mode >= 1 && light_colours[mode] == 0
                               ? _("This effect has its own colours, and they cannot be dimmed")
                               : _("Brightness"));
}

static gchar *
colour_of (GtkWidget *button)
{
  GdkRGBA colour;

  gtk_color_chooser_get_rgba (GTK_COLOR_CHOOSER (button), &colour);
  return g_strdup_printf ("#%02x%02x%02x", (guint) (colour.red * 255 + 0.5), (guint) (colour.green * 255 + 0.5),
                          (guint) (colour.blue * 255 + 0.5));
}

typedef struct
{
  Panel *panel;
  gchar *line;
} Later;

static gboolean
on_later (gpointer data)
{
  Later *later = data;

  tell (later->panel, later->line);
  g_free (later->line);
  g_free (later);
  return G_SOURCE_REMOVE;
}

static void
on_light (GtkWidget *widget, gpointer data)
{
  Light *light = data;
  const gchar *mode = gtk_combo_box_get_active_id (GTK_COMBO_BOX (light->mode));
  const gchar *speed = gtk_combo_box_get_active_id (GTK_COMBO_BOX (light->speed));
  gchar *first, *second, *line;

  if (light->panel->updating || mode == NULL || strcmp (mode, "unset") == 0)
    return;
  first = colour_of (light->first);
  second = colour_of (light->second);
  line = g_strdup_printf ("light %s %s %s %s %s %d", light->id, mode, first, second, speed != NULL ? speed : "medium",
                          (gint) gtk_range_get_value (GTK_RANGE (light->brightness)));
  light_sensitive (light);
  /* told a moment later: the answer makes this page again, and the widget
   * that is speaking now must have finished */
  {
    Later *later = g_new0 (Later, 1);

    later->panel = light->panel;
    later->line = line;
    g_idle_add (on_later, later);
  }
  g_free (second);
  g_free (first);
}

static const gchar *const icon_ids[] = { "light", "fan", "strip", "pump", "memory", "board", "gpu", "cpu" };
static const Kind icon_kinds[] = { KIND_LIGHT, KIND_CONTROLLER, KIND_STRIP, KIND_PUMP, KIND_MEMORY, KIND_BOARD, KIND_GPU, KIND_CPU };
static const gchar *const icon_names[] = {
  N_("Lights"), N_("Fans"), N_("Strip of lights"), N_("Pump or reservoir"), N_("Memory"), N_("Motherboard"),
  N_("Video card"), N_("Processor"),
};

static void
on_light_icon (GtkButton *button, gpointer data)
{
  Light *light = data;
  Panel *panel = light->panel;
  gchar *line = g_strdup_printf ("light-icon %s %s", light->id, (const gchar *) g_object_get_data (G_OBJECT (button), "icon"));

  /* the answer makes the page again, and this light with it */
  tell (panel, line);
  g_free (line);
}

static void
on_light_rename (GtkButton *button, gpointer data)
{
  Light *light = data;
  GtkWidget *dialog = gtk_dialog_new_with_buttons (_("Rename"), GTK_WINDOW (light->panel->window),
                                                   GTK_DIALOG_MODAL | GTK_DIALOG_USE_HEADER_BAR,
                                                   _("_Cancel"), GTK_RESPONSE_CANCEL,
                                                   _("_Rename"), GTK_RESPONSE_OK, NULL);
  GtkWidget *entry = gtk_entry_new ();
  gchar *line = NULL;

  gtk_widget_set_name (dialog, "rename");
  gtk_entry_set_text (GTK_ENTRY (entry), light->shown);
  gtk_entry_set_max_length (GTK_ENTRY (entry), 60);
  gtk_entry_set_activates_default (GTK_ENTRY (entry), TRUE);
  g_object_set (entry, "margin", 14, NULL);
  gtk_container_add (GTK_CONTAINER (gtk_dialog_get_content_area (GTK_DIALOG (dialog))), entry);
  gtk_dialog_set_default_response (GTK_DIALOG (dialog), GTK_RESPONSE_OK);
  gtk_widget_show_all (dialog);
  if (gtk_dialog_run (GTK_DIALOG (dialog)) == GTK_RESPONSE_OK)
    line = g_strdup_printf ("light-name %s %s", light->id, gtk_entry_get_text (GTK_ENTRY (entry)));
  gtk_widget_destroy (dialog);
  /* the answer makes the page again, and this light with it: nothing of it is touched after */
  if (line != NULL)
    {
      Panel *panel = light->panel;

      tell (panel, line);
      g_free (line);
    }
}

static gchar *
on_brightness_shown (GtkScale *scale, gdouble value, gpointer data)
{
  return g_strdup_printf ("%d%%", (gint) value);
}

static gboolean
on_brightness_soon (gpointer data)
{
  Light *light = data;

  light->soon = 0;
  on_light (light->brightness, light);
  return G_SOURCE_REMOVE;
}

static void
on_brightness (GtkRange *range, gpointer data)
{
  Light *light = data;

  if (light->panel->updating)
    return;
  if (light->soon != 0)
    g_source_remove (light->soon);
  light->soon = g_timeout_add (350, on_brightness_soon, light);
}

static gboolean
on_leds_soon (gpointer data)
{
  Light *light = data;
  Later *later = g_new0 (Later, 1);

  light->counted = 0;
  later->panel = light->panel;
  later->line = g_strdup_printf ("light-leds %s %d", light->id, gtk_spin_button_get_value_as_int (GTK_SPIN_BUTTON (light->leds)));
  g_idle_add (on_later, later);
  return G_SOURCE_REMOVE;
}

static void
on_leds (GtkSpinButton *spin, gpointer data)
{
  Light *light = data;

  if (light->panel->updating)
    return;
  if (light->counted != 0)
    g_source_remove (light->counted);
  light->counted = g_timeout_add (700, on_leds_soon, light);
}

/* The wheel moves the page, not the thing the pointer happens to be over:
 * a slider, a list or a number changed in passing is a light changed by
 * mistake. The widget does not take the turn, and it goes on to the page. */
static gboolean
on_wheel (GtkWidget *widget, GdkEvent *event, gpointer data)
{
  g_signal_stop_emission_by_name (widget, "scroll-event");
  return FALSE;
}

static void
no_wheel (GtkWidget *widget)
{
  g_signal_connect (widget, "scroll-event", G_CALLBACK (on_wheel), NULL);
}

static void
on_lights_all (GtkButton *button, gpointer data)
{
  Panel *panel = data;

  tell (panel, panel->lights_off ? "lights on" : "lights off");
}

static void
fill_lights (Panel *panel, GKeyFile *status)
{
  gchar **groups = groups_of (status, "light ");
  GString *key = g_string_new (panel->only_looking ? "looking|" : panel->may_write ? "may|" : "|");
  guint i, j;

  gtk_widget_set_visible (gtk_stack_get_child_by_name (GTK_STACK (panel->stack), "lights"), groups[0] != NULL);
  gtk_widget_set_visible (panel->lights_note, panel->only_looking);
  panel->lights_off = g_key_file_get_boolean (status, "daemon", "lights-off", NULL);
  gtk_button_set_label (GTK_BUTTON (panel->lights_all), panel->lights_off ? _("Turn the lights on _again") : _("Turn _all the lights off"));
  gtk_widget_set_sensitive (panel->lights_all, panel->may_write && !panel->only_looking);
  gtk_widget_set_visible (panel->lights_dark, panel->lights_off);
  for (i = 0; groups[i] != NULL; i++)
    {
      gchar *mode = g_key_file_get_string (status, groups[i], "mode", NULL);
      gchar *first = g_key_file_get_string (status, groups[i], "color", NULL);
      gchar *second = g_key_file_get_string (status, groups[i], "color2", NULL);
      gchar *speed = g_key_file_get_string (status, groups[i], "speed", NULL);

      {
        gchar *name = g_key_file_get_string (status, groups[i], "name", NULL);

        g_string_append_printf (key, "%s %s %s %s %s %d %s|", groups[i], mode != NULL ? mode : "", first != NULL ? first : "",
                                second != NULL ? second : "", speed != NULL ? speed : "",
                                g_key_file_get_integer (status, groups[i], "brightness", NULL), name != NULL ? name : "");
        g_free (name);
        name = g_key_file_get_string (status, groups[i], "icon", NULL);
        g_string_append_printf (key, "%s|", name != NULL ? name : "");
        g_free (name);
      }
      g_free (speed);
      g_free (second);
      g_free (first);
      g_free (mode);
    }
  if (g_strcmp0 (key->str, panel->lights_key) != 0)
    {
      GHashTable *pages = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
      GtkWidget *book = gtk_notebook_new ();
      gint shown_page = 0;
      {
        GList *old = gtk_container_get_children (GTK_CONTAINER (panel->lights));

        /* the tab that was open stays open when the page is made again */
        if (old != NULL && GTK_IS_NOTEBOOK (old->data))
          shown_page = gtk_notebook_get_current_page (GTK_NOTEBOOK (old->data));
        g_list_free (old);
      }

      empty (panel->lights);
      gtk_widget_set_name (book, "lights-book");
      for (i = 0; groups[i] != NULL; i++)
        {
          Light *light = g_new0 (Light, 1);
          /* one line for each light: the page is a list, not a pile of cards */
          GtkWidget *card = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8), *title = gtk_label_new (NULL);
          GtkWidget *row = card, *dimmer = card;
          gchar *icon = g_key_file_get_string (status, groups[i], "icon", NULL);
          gchar *what = g_key_file_get_string (status, groups[i], "kind", NULL);
          gboolean memory = g_strcmp0 (what, "memory") == 0;
          Kind kind = memory ? KIND_MEMORY : KIND_LIGHT;
          GtkWidget *picture, *chooser = gtk_menu_button_new (), *popover, *icons = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 2);
          gchar *chooser_name = g_strconcat ("light-icon-", groups[i] + strlen ("light "), NULL);
          gchar *label = g_key_file_get_string (status, groups[i], "label", NULL);
          gchar *mode = g_key_file_get_string (status, groups[i], "mode", NULL);
          gchar *first = g_key_file_get_string (status, groups[i], "color", NULL);
          gchar *second = g_key_file_get_string (status, groups[i], "color2", NULL);
          gchar *speed = g_key_file_get_string (status, groups[i], "speed", NULL);
          gchar *given = g_key_file_get_string (status, groups[i], "name", NULL);
          gchar *module = memory ? g_strdup_printf (_("Memory %s"), strrchr (groups[i], '/') != NULL ? strrchr (groups[i], '/') + 1 : "") : NULL;
          const gchar *shown = given != NULL ? given : memory ? module : label != NULL ? label : groups[i] + strlen ("light ");
          gchar *markup = g_markup_printf_escaped ("<b>%s</b>", shown);
          GtkWidget *heading = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 2);
          GtkWidget *rename = gtk_button_new_from_icon_name ("document-edit-symbolic", GTK_ICON_SIZE_BUTTON);
          gchar *where = g_strdup_printf ("%s\n%s", label != NULL ? label : "", groups[i] + strlen ("light "));
          gchar *rename_name = g_strconcat ("light-rename-", groups[i] + strlen ("light "), NULL);
          gchar *name = g_strconcat ("light-", groups[i] + strlen ("light "), NULL);
          GdkRGBA colour;

          light->panel = panel;
          light->id = g_strdup (groups[i] + strlen ("light "));
          light->shown = g_strdup (shown);
          gtk_style_context_add_class (gtk_widget_get_style_context (card), "mc-card");
          gtk_style_context_add_class (gtk_widget_get_style_context (card), "mc-line");
          g_object_set_data_full (G_OBJECT (card), "light", light, light_free);
          for (j = 0; icon != NULL && j < G_N_ELEMENTS (icon_ids); j++)
            if (strcmp (icon, icon_ids[j]) == 0)
              kind = icon_kinds[j];
          picture = picture_of (kind, 28);
          gtk_container_add (GTK_CONTAINER (chooser), picture);
          gtk_button_set_relief (GTK_BUTTON (chooser), GTK_RELIEF_NONE);
          gtk_widget_set_name (chooser, chooser_name);
          gtk_widget_set_tooltip_text (chooser, _("Choose the drawing"));
          gtk_widget_set_sensitive (chooser, panel->may_write && !panel->only_looking);
          popover = gtk_popover_new (chooser);
          g_object_set (icons, "margin", 8, NULL);
          for (j = 0; j < G_N_ELEMENTS (icon_ids); j++)
            {
              GtkWidget *one = gtk_button_new ();

              gtk_container_add (GTK_CONTAINER (one), picture_of (icon_kinds[j], 36));
              gtk_button_set_relief (GTK_BUTTON (one), GTK_RELIEF_NONE);
              gtk_widget_set_tooltip_text (one, _(icon_names[j]));
              g_object_set_data (G_OBJECT (one), "icon", (gpointer) icon_ids[j]);
              g_signal_connect (one, "clicked", G_CALLBACK (on_light_icon), light);
              gtk_box_pack_start (GTK_BOX (icons), one, FALSE, FALSE, 0);
            }
          gtk_container_add (GTK_CONTAINER (popover), icons);
          gtk_widget_show_all (icons);
          gtk_menu_button_set_popover (GTK_MENU_BUTTON (chooser), popover);
          gtk_widget_set_valign (chooser, GTK_ALIGN_CENTER);
          gtk_box_pack_start (GTK_BOX (card), chooser, FALSE, FALSE, 0);
          g_free (chooser_name);
          g_free (icon);
          gtk_label_set_markup (GTK_LABEL (title), markup);
          gtk_label_set_xalign (GTK_LABEL (title), 0);
          gtk_label_set_ellipsize (GTK_LABEL (title), PANGO_ELLIPSIZE_END);
          gtk_widget_set_tooltip_text (title, where);     /* the device and the channel: said when asked */
          gtk_widget_set_size_request (heading, 230, -1);
          gtk_box_pack_start (GTK_BOX (heading), title, TRUE, TRUE, 0);
          gtk_widget_set_name (rename, rename_name);
          gtk_button_set_relief (GTK_BUTTON (rename), GTK_RELIEF_NONE);
          gtk_widget_set_tooltip_text (rename, _("Rename"));
          gtk_widget_set_sensitive (rename, panel->may_write && !panel->only_looking);
          g_signal_connect (rename, "clicked", G_CALLBACK (on_light_rename), light);
          gtk_box_pack_start (GTK_BOX (heading), rename, FALSE, FALSE, 0);
          gtk_box_pack_start (GTK_BOX (card), heading, FALSE, FALSE, 0);

          light->mode = gtk_combo_box_text_new ();
          gtk_widget_set_name (light->mode, name);
          gtk_combo_box_text_append (GTK_COMBO_BOX_TEXT (light->mode), "unset", _("As the device has it"));
          for (j = 0; j < G_N_ELEMENTS (light_ids); j++)
            if (!memory || strcmp (light_ids[j], "blink") != 0)     /* the memory has no such effect */
            gtk_combo_box_text_append (GTK_COMBO_BOX_TEXT (light->mode), light_ids[j], _(light_names[j]));
          gtk_combo_box_set_active_id (GTK_COMBO_BOX (light->mode), mode != NULL ? mode : "unset");
          light->first = gtk_color_button_new ();
          light->second = gtk_color_button_new ();
          gtk_widget_set_tooltip_text (light->first, _("The colour"));
          gtk_widget_set_tooltip_text (light->second, _("The second colour"));
          if (gdk_rgba_parse (&colour, first != NULL ? first : "#ffffff"))
            gtk_color_chooser_set_rgba (GTK_COLOR_CHOOSER (light->first), &colour);
          if (gdk_rgba_parse (&colour, second != NULL ? second : "#000000"))
            gtk_color_chooser_set_rgba (GTK_COLOR_CHOOSER (light->second), &colour);
          light->speed = gtk_combo_box_text_new ();
          for (j = 0; j < G_N_ELEMENTS (speed_ids); j++)
            gtk_combo_box_text_append (GTK_COMBO_BOX_TEXT (light->speed), speed_ids[j], _(speed_names[j]));
          gtk_combo_box_set_active_id (GTK_COMBO_BOX (light->speed), speed != NULL ? speed : "medium");
          light->brightness = gtk_scale_new_with_range (GTK_ORIENTATION_HORIZONTAL, 0, 100, 5);
          gtk_scale_set_value_pos (GTK_SCALE (light->brightness), GTK_POS_RIGHT);
          g_signal_connect (light->brightness, "format-value", G_CALLBACK (on_brightness_shown), NULL);
          gtk_widget_set_size_request (light->brightness, 170, -1);
          gtk_style_context_add_class (gtk_widget_get_style_context (light->brightness), "mc-bar");
          no_wheel (light->brightness);
          no_wheel (light->mode);
          no_wheel (light->speed);
          gtk_widget_set_tooltip_text (light->brightness, _("Brightness"));
          gtk_range_set_value (GTK_RANGE (light->brightness), mode != NULL
                               ? g_key_file_get_integer (status, groups[i], "brightness", NULL) : 100);
          g_signal_connect (light->brightness, "value-changed", G_CALLBACK (on_brightness), light);
          light_sensitive (light);
          g_signal_connect (light->mode, "changed", G_CALLBACK (on_light), light);
          g_signal_connect (light->first, "color-set", G_CALLBACK (on_light), light);
          g_signal_connect (light->second, "color-set", G_CALLBACK (on_light), light);
          g_signal_connect (light->speed, "changed", G_CALLBACK (on_light), light);
          gtk_box_pack_start (GTK_BOX (row), light->mode, FALSE, FALSE, 0);
          gtk_box_pack_start (GTK_BOX (row), light->first, FALSE, FALSE, 0);
          gtk_box_pack_start (GTK_BOX (row), light->second, FALSE, FALSE, 0);
          gtk_box_pack_start (GTK_BOX (row), light->speed, FALSE, FALSE, 0);
          g_free (what);
          {
            GtkWidget *sun = gtk_image_new_from_icon_name ("display-brightness-symbolic", GTK_ICON_SIZE_MENU);

            gtk_widget_set_tooltip_text (sun, _("Brightness"));
            gtk_widget_set_margin_start (sun, 6);
            gtk_box_pack_start (GTK_BOX (dimmer), sun, FALSE, FALSE, 0);
          }
          gtk_box_pack_start (GTK_BOX (dimmer), light->brightness, FALSE, FALSE, 0);
          {
            GtkWidget *count = dim_label (_("LEDs"));
            gchar *leds_name = g_strconcat ("light-leds-", light->id, NULL);

            light->leds = gtk_spin_button_new_with_range (1, 204, 1);
            gtk_widget_set_name (light->leds, leds_name);
            g_free (leds_name);
            gtk_spin_button_set_value (GTK_SPIN_BUTTON (light->leds),
                                       g_key_file_has_key (status, groups[i], "leds", NULL)
                                       ? g_key_file_get_integer (status, groups[i], "leds", NULL) : 40);
            gtk_widget_set_tooltip_text (light->leds, _("How many LEDs this channel has. Count them: with too many a part of the strip does not follow the others, with too few its end stays as it was."));
            gtk_widget_set_sensitive (light->leds, panel->may_write);
            gtk_entry_set_width_chars (GTK_ENTRY (light->leds), 3);
            gtk_widget_set_tooltip_text (count, gtk_widget_get_tooltip_text (light->leds));
            no_wheel (light->leds);
            gtk_widget_set_margin_start (count, 6);
            g_signal_connect (light->leds, "value-changed", G_CALLBACK (on_leds), light);
            if (!memory)
              {
                gtk_box_pack_start (GTK_BOX (dimmer), count, FALSE, FALSE, 0);
                gtk_box_pack_start (GTK_BOX (dimmer), light->leds, FALSE, FALSE, 0);
              }
            else
              {
                g_object_ref_sink (count);
                g_object_unref (count);
                g_object_ref_sink (light->leds);
                g_object_set_data_full (G_OBJECT (card), "leds", light->leds, g_object_unref);
              }
          }
          g_free (rename_name);
          g_free (module);
          g_free (where);
          g_free (given);
          /* a tab for each device: its lights together, and no long page to go down */
          {
            const gchar *id = groups[i] + strlen ("light ");
            gsize length = strcspn (id, "@/");
            gchar *device = g_strndup (id, length);
            GtkWidget *page = g_hash_table_lookup (pages, device);

            if (page == NULL)
              {
                gchar *said = memory ? g_strdup (_("Memory"))
                              : label != NULL ? g_strndup (label, strcspn (label, ",")) : g_strdup (device);

                page = gtk_box_new (GTK_ORIENTATION_VERTICAL, 6);
                g_object_set (page, "margin", 10, NULL);
                gtk_notebook_append_page (GTK_NOTEBOOK (book), page, gtk_label_new (said));
                g_hash_table_insert (pages, g_strdup (device), page);
                g_free (said);
              }
            gtk_box_pack_start (GTK_BOX (page), card, FALSE, FALSE, 0);
            g_free (device);
          }
          g_free (name);
          g_free (markup);
          g_free (speed);
          g_free (second);
          g_free (first);
          g_free (mode);
          g_free (label);
        }
      gtk_notebook_set_show_tabs (GTK_NOTEBOOK (book), gtk_notebook_get_n_pages (GTK_NOTEBOOK (book)) > 1);
      gtk_notebook_set_show_border (GTK_NOTEBOOK (book), FALSE);
      gtk_box_pack_start (GTK_BOX (panel->lights), book, TRUE, TRUE, 0);
      gtk_widget_show_all (panel->lights);
      gtk_notebook_set_current_page (GTK_NOTEBOOK (book), shown_page);
      g_hash_table_destroy (pages);
      g_free (panel->lights_key);
      panel->lights_key = g_strdup (key->str);
    }
  g_string_free (key, TRUE);
  g_strfreev (groups);
}

/* ---- what else the machine has ---- */

/* A button of that page: what it does is written on it, as a line for the
 * regulator ("line"), or as a thing for an administrator ("action", with
 * its "argument"); "question" and "detail" are asked first. */
static void
on_more_button (GtkButton *button, gpointer data)
{
  Panel *panel = data;
  const gchar *line = g_object_get_data (G_OBJECT (button), "line");
  const gchar *action = g_object_get_data (G_OBJECT (button), "action");
  const gchar *question = g_object_get_data (G_OBJECT (button), "question");
  gchar *argument = g_strdup (g_object_get_data (G_OBJECT (button), "argument"));
  gchar *mine = g_strdup (line), *what = g_strdup (action);

  /* the page may be made again, and the button with it, while we ask */
  if (question == NULL
      || confirm (panel, question, g_object_get_data (G_OBJECT (button), "detail"), gtk_button_get_label (button)))
    {
      if (mine != NULL)
        {
          g_clear_pointer (&panel->more_key, g_free);
          tell (panel, mine);
        }
      else
        setup (panel, what, argument);
    }
  g_free (argument);
  g_free (mine);
  g_free (what);
}

static GtkWidget *
more_button (Panel *panel, GtkWidget *box, const gchar *name, const gchar *label)
{
  GtkWidget *button = gtk_button_new_with_mnemonic (label);

  gtk_widget_set_name (button, name);
  gtk_widget_set_halign (button, GTK_ALIGN_START);
  gtk_widget_set_sensitive (button, !panel->working);
  g_object_set (button, "margin-top", 4, NULL);
  g_signal_connect (button, "clicked", G_CALLBACK (on_more_button), panel);
  gtk_box_pack_start (GTK_BOX (box), button, FALSE, FALSE, 0);
  return button;
}

static void
button_set (GtkWidget *button, const gchar *key, const gchar *value)
{
  g_object_set_data_full (G_OBJECT (button), key, g_strdup (value), g_free);
}

/* One thing of that page: a drawing, a title, what it is. The box where
 * its buttons and its small print go is given back. */
static GtkWidget *
more_entry (Panel *panel, Kind kind, const gchar *title, const gchar *text)
{
  GtkWidget *frame = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0), *across = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 14);
  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 6), *label, *picture = picture_of (kind, 40);
  gchar *markup = g_markup_printf_escaped ("<span size=\"large\" weight=\"bold\">%s</span>", title);

  gtk_style_context_add_class (gtk_widget_get_style_context (frame), "mc-card");
  gtk_widget_set_valign (picture, GTK_ALIGN_START);
  gtk_box_pack_start (GTK_BOX (across), picture, FALSE, FALSE, 0);
  label = gtk_label_new (NULL);
  gtk_label_set_markup (GTK_LABEL (label), markup);
  g_free (markup);
  gtk_label_set_xalign (GTK_LABEL (label), 0);
  gtk_box_pack_start (GTK_BOX (box), label, FALSE, FALSE, 0);
  label = gtk_label_new (text);
  gtk_label_set_xalign (GTK_LABEL (label), 0);
  gtk_label_set_line_wrap (GTK_LABEL (label), TRUE);
  gtk_box_pack_start (GTK_BOX (box), label, FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (across), box, TRUE, TRUE, 0);
  gtk_container_add (GTK_CONTAINER (frame), across);
  gtk_box_pack_start (GTK_BOX (panel->more), frame, FALSE, FALSE, 0);
  return box;
}

/* The small print under the buttons: what happens, and the same thing as
 * commands for who prefers a terminal. */
static void
more_note (GtkWidget *box, const gchar *note, const gchar *commands)
{
  GtkWidget *label;

  if (note != NULL)
    {
      label = dim_label (note);
      gtk_label_set_line_wrap (GTK_LABEL (label), TRUE);
      gtk_box_pack_start (GTK_BOX (box), label, FALSE, FALSE, 0);
    }
  if (commands != NULL)
    {
      GtkWidget *expander = gtk_expander_new (_("The same from a terminal"));
      PangoAttrList *mono = pango_attr_list_new ();

      gtk_style_context_add_class (gtk_widget_get_style_context (expander), "dim-label");
      label = gtk_label_new (commands);
      pango_attr_list_insert (mono, pango_attr_family_new ("monospace"));
      gtk_label_set_attributes (GTK_LABEL (label), mono);
      pango_attr_list_unref (mono);
      gtk_label_set_xalign (GTK_LABEL (label), 0);
      gtk_label_set_selectable (GTK_LABEL (label), TRUE);
      /* to be copied with the mouse, not to be found all selected */
      gtk_widget_set_can_focus (label, FALSE);
      g_object_set (label, "margin-top", 4, "margin-start", 12, NULL);
      gtk_container_add (GTK_CONTAINER (expander), label);
      gtk_box_pack_start (GTK_BOX (box), expander, FALSE, FALSE, 0);
    }
}

/* What is there and is not used, and the regulator itself: what each is,
 * and a button that does what it takes. */
static void
fill_more (Panel *panel, GKeyFile *status)
{
  gchar **fans = groups_of (status, panel->only_looking ? "no such group " : "fan ");
  gchar *disks = g_key_file_get_string (status, "hint drivetemp", "disks", NULL);
  gchar *vendor = g_key_file_get_string (status, "hint board", "vendor", NULL);
  gchar *modules = g_key_file_get_string (status, "hint modules", "on", NULL);
  gboolean memory = g_key_file_has_group (status, "hint memory") && !panel->only_looking;
  gboolean memory_on = g_key_file_get_boolean (status, "hint memory", "on", NULL);
  gint memory_modules = g_key_file_get_integer (status, "hint memory", "modules", NULL);
  gchar *listed = g_strjoinv ("|", fans);
  gchar *key = g_strconcat (disks != NULL ? disks : "", "#", vendor != NULL ? vendor : "", "#", listed, "#",
                            modules != NULL ? modules : "", panel->only_looking ? "#looking" : "",
                            panel->working ? "#working" : "", panel->may_write ? "#may" : "",
                            memory ? (memory_on ? (memory_modules > 0 ? "#memory-found" : "#memory-none") : "#memory-off") : "", NULL);
  GtkWidget *box, *button;
  guint i;

  if (g_strcmp0 (key, panel->more_key) != 0)
    {
      empty (panel->more);

      /* the regulator itself */
      if (panel->only_looking)
        {
          box = more_entry (panel, KIND_CONTROLLER, _("The regulator is off"),
                            _("The fans are driven by whoever drove them before: the BIOS, or the controller by itself. "
                              "This program can take them and give each its speed from the temperatures."));
          button = more_button (panel, box, "more-regulator-on", _("_Turn the regulator on"));
          button_set (button, "action", "regulator-on");
          button_set (button, "question", _("Let this program drive the fans of this computer?"));
          button_set (button, "detail",
                      _("Every fan that can be driven will follow the temperature of the processor, and none will go "
                        "below 30%: that is safe for a pump too. Afterwards, under \"Fans and pump\", say which one "
                        "is a pump and give them a name. You can turn the regulator off again from here: the fans "
                        "go back to who drove them."));
          more_note (box, _("If the regulator was already set up on this computer, its configuration is kept as it is."),
                     "manzolo-coolingd --print-config | sudo tee /etc/manzolo-cooling.conf\n"
                     "sudo systemctl enable --now manzolo-cooling");
        }
      else
        {
          box = more_entry (panel, KIND_CONTROLLER, _("The regulator is on"),
                            _("It drives the fans listed under \"Fans and pump\", with or without this window open, "
                              "from the start of the computer."));
          button = more_button (panel, box, "more-regulator-off", _("_Turn the regulator off"));
          button_set (button, "action", "regulator-off");
          button_set (button, "question", _("Turn the regulator off?"));
          button_set (button, "detail",
                      _("The fans are left at the safe speed (60%) and given back to who drove them before: the BIOS, "
                        "or the controller by itself. The configuration is kept for the next time."));
          more_note (box, NULL, "sudo systemctl disable --now manzolo-cooling");
        }

      /* fans it could drive */
      if (fans[0] != NULL)
        {
          box = more_entry (panel, KIND_CONTROLLER, _("Fans the regulator leaves alone"),
                            _("These can be driven and are not among its fans. One that is taken follows the first "
                              "curve and stays at 30% or more, until you say more under \"Fans and pump\"."));
          for (i = 0; fans[i] != NULL; i++)
            {
              const gchar *id = fans[i] + strlen ("fan ");
              GString *text = g_string_new (NULL);
              gchar *name = g_strconcat ("more-adopt-", id, NULL), *line = g_strconcat ("adopt ", id, NULL);

              g_string_append_printf (text, _("Let the regulator drive %s"), id);
              if (g_key_file_has_key (status, fans[i], "rpm", NULL))
                {
                  g_string_append (text, " (");
                  g_string_append_printf (text, _("%d rpm"), g_key_file_get_integer (status, fans[i], "rpm", NULL));
                  if (g_key_file_get_boolean (status, fans[i], "firmware", NULL))
                    g_string_append_printf (text, ", %s", _("driven by the BIOS"));
                  g_string_append (text, ")");
                }
              button = more_button (panel, box, name, text->str);
              gtk_button_set_use_underline (GTK_BUTTON (button), FALSE);
              gtk_widget_set_sensitive (button, panel->may_write && !panel->working);
              button_set (button, "line", line);
              g_string_free (text, TRUE);
              g_free (name);
              g_free (line);
            }
          more_note (box, _("A fan the BIOS drives is given back to it when the regulator stops, or when you stop driving it."), NULL);
        }

      /* disks nobody reads */
      if (disks != NULL)
        {
          gchar *text = g_strdup_printf (_("The disks on the SATA ports (%s) tell their temperature only through a module "
                                           "of the kernel that is not loaded. It only reads: nothing is written on the disks."), disks);

          box = more_entry (panel, KIND_DISK, _("SATA disks without a temperature"), text);
          button = more_button (panel, box, "more-module-on-drivetemp", _("_Read the temperature of these disks"));
          button_set (button, "action", "module-on");
          button_set (button, "argument", "drivetemp");
          more_note (box, _("They appear among the temperatures within half a minute, now and at every start."),
                     "sudo modprobe drivetemp\necho drivetemp | sudo tee /etc/modules-load.d/manzolo-cooling-drivetemp.conf");
          g_free (text);
        }

      /* the fan chip of the board */
      if (vendor != NULL)
        {
          gchar *lower = g_ascii_strdown (vendor, -1);
          const gchar *module = strstr (lower, "gigabyte") != NULL ? "it87" : "nct6775";
          gchar *text = g_strdup_printf (_("The fan connectors of the motherboard (%s) are not shown by the kernel. "
                                           "On most desktop boards they belong to a chip that a module of the kernel "
                                           "knows (%s here)."), vendor, module);
          gchar *commands = g_strdup_printf ("sudo modprobe %s", module);

          box = more_entry (panel, KIND_BOARD, _("The fans of the motherboard are not visible"), text);
          button = more_button (panel, box, "more-module-on-board", _("_Look for the fans of the motherboard"));
          button_set (button, "action", "module-on");
          button_set (button, "argument", module);
          more_note (box, _("Looking changes nothing: the BIOS keeps driving those fans until you let the regulator take "
                            "them. If the answer is that the resource is busy, the BIOS keeps that chip for itself: "
                            "leave it so."), commands);
          g_free (commands);
          g_free (text);
          g_free (lower);
        }

      /* the lights of the memory: looked for only when asked */
      if (memory && !memory_on)
        {
          box = more_entry (panel, KIND_MEMORY, _("Lights of the memory"),
                            _("Some memory has lights that can be given an effect (Corsair Vengeance RGB Pro). To find "
                              "out, the regulator must ask on the line the memory itself talks on, so it does it only "
                              "if you say so."));
          button = more_button (panel, box, "more-memory-on", _("_Look for the lights of the memory"));
          gtk_widget_set_sensitive (button, panel->may_write && !panel->working);
          button_set (button, "line", "memory-lights on");
          button_set (button, "question", _("Look for the lights of the memory?"));
          button_set (button, "detail",
                      _("The regulator asks each module of memory whether it is one of those it knows: two readings, "
                        "nothing written. If some answer, each appears under \"Lights\", and an effect is written only "
                        "when you choose one there. It is saved in the module, which then runs it by itself."));
          more_note (box, _("If the lights stay dark with an effect chosen, another program left their brightness at "
                            "nothing: that can be raised only from the program of who made the memory."), NULL);
        }
      else if (memory)
        {
          gchar *text = memory_modules > 0
                        ? g_strdup_printf (_("%d modules answered: each is under \"Lights\", as \"Memory 1\", \"Memory 2\"..."), memory_modules)
                        : g_strdup (_("No module of memory answered as one with lights the regulator knows."));

          box = more_entry (panel, KIND_MEMORY, _("Lights of the memory"), text);
          button = more_button (panel, box, "more-memory-off", _("_Stop looking for the lights of the memory"));
          gtk_widget_set_sensitive (button, panel->may_write && !panel->working);
          button_set (button, "line", "memory-lights off");
          more_note (box, _("What the memory shows now stays as it is."), NULL);
          g_free (text);
        }

      /* what was turned on from here */
      if (modules != NULL)
        {
          gchar **names = g_strsplit (modules, " ", -1);

          box = more_entry (panel, KIND_OTHER, _("Turned on from here"),
                            _("Modules of the kernel that this program loads at every start, to read more sensors."));
          for (i = 0; names[i] != NULL; i++)
            {
              gchar *name = g_strconcat ("more-module-off-", names[i], NULL);
              gchar *label = g_strdup_printf (_("Stop loading %s"), names[i]);

              button = more_button (panel, box, name, label);
              gtk_button_set_use_underline (GTK_BUTTON (button), FALSE);
              button_set (button, "action", "module-off");
              button_set (button, "argument", names[i]);
              g_free (label);
              g_free (name);
            }
          more_note (box, _("A module whose fans the regulator drives is better left loaded: stop driving them first."), NULL);
          g_strfreev (names);
        }

      gtk_widget_show_all (panel->more);
      g_free (panel->more_key);
      panel->more_key = g_strdup (key);
    }
  g_free (key);
  g_free (listed);
  g_free (modules);
  g_free (vendor);
  g_free (disks);
  g_strfreev (fans);
}

static void
gpu_line (GtkWidget *grid, gint line, const gchar *what, gchar *value)
{
  GtkWidget *label = dim_label (what), *shown = gtk_label_new (value);

  gtk_label_set_xalign (GTK_LABEL (shown), 0);
  gtk_grid_attach (GTK_GRID (grid), label, 0, line, 1, 1);
  gtk_grid_attach (GTK_GRID (grid), shown, 1, line, 1, 1);
  g_free (value);
}

/* The cards are few and say little: the page is made again every time. */
static void
fill_gpus (Panel *panel, GKeyFile *status)
{
  gchar **groups = groups_of (status, "sensor ");
  gboolean any = FALSE;
  guint i;

  empty (panel->gpus);
  for (i = 0; groups[i] != NULL; i++)
    {
      GtkWidget *grid, *title;
      gchar *label, *text, *watts;
      gint fan, load;

      if (!g_key_file_has_key (status, groups[i], "gpu-fan", NULL))
        continue;
      any = TRUE;
      label = g_key_file_get_string (status, groups[i], "label", NULL);
      title = gtk_label_new (NULL);
      text = g_markup_printf_escaped ("<b>%s</b>", label != NULL && *label != '\0' ? label : groups[i]);
      gtk_label_set_markup (GTK_LABEL (title), text);
      gtk_label_set_xalign (GTK_LABEL (title), 0);
      g_free (text);
      g_free (label);
      {
        GtkWidget *head = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 12);

        gtk_box_pack_start (GTK_BOX (head), picture_of (KIND_GPU, 56), FALSE, FALSE, 0);
        gtk_box_pack_start (GTK_BOX (head), title, FALSE, FALSE, 0);
        gtk_box_pack_start (GTK_BOX (panel->gpus), head, FALSE, FALSE, 0);
      }

      grid = gtk_grid_new ();
      gtk_grid_set_column_spacing (GTK_GRID (grid), 24);
      gtk_grid_set_row_spacing (GTK_GRID (grid), 6);
      gpu_line (grid, 0, _("Temperature"), degrees (status, groups[i]));
      fan = g_key_file_get_integer (status, groups[i], "gpu-fan", NULL);
      gpu_line (grid, 1, _("Its own fan"),
                fan < 0 ? g_strdup ("–") : fan == 0 ? g_strdup (_("stopped (the card is cool)")) : g_strdup_printf ("%d%%", fan));
      watts = g_key_file_get_string (status, groups[i], "gpu-watts", NULL);
      gpu_line (grid, 2, _("Power drawn"),
                watts == NULL || g_ascii_strtod (watts, NULL) < 0 ? g_strdup ("–")
                                                                 : g_strdup_printf ("%.0f W", g_ascii_strtod (watts, NULL)));
      g_free (watts);
      load = g_key_file_get_integer (status, groups[i], "gpu-load", NULL);
      gpu_line (grid, 3, _("Load"), load < 0 ? g_strdup ("–") : g_strdup_printf ("%d%%", load));
      gtk_box_pack_start (GTK_BOX (panel->gpus), grid, FALSE, FALSE, 0);
      gtk_box_pack_start (GTK_BOX (panel->gpus),
                          dim_label (_("The card drives its own fan. The fans of the case follow its temperature when a curve looks at it.")),
                          FALSE, FALSE, 0);
    }
  gtk_widget_show_all (panel->gpus);
  page_shown (panel, "nvidia", any);
  g_strfreev (groups);
}

/* ---- the last half hour ---- */

static const gdouble colours[][3] = {
  { 0.31, 0.70, 1.00 }, { 1.00, 0.60, 0.20 }, { 0.45, 0.85, 0.45 }, { 0.90, 0.40, 0.70 }, { 0.80, 0.80, 0.30 },
};

static gboolean
on_draw_chart (GtkWidget *widget, cairo_t *cr, gpointer data)
{
  Panel *panel = data;
  gint width = gtk_widget_get_allocated_width (widget), height = gtk_widget_get_allocated_height (widget);
  gdouble left = 44, right = 12, top = 10, bottom = 22;
  gdouble low = 20, high = 60, plot_w = width - left - right, plot_h = height - top - bottom;
  gchar **groups;
  GdkRGBA ink;
  guint i, j;

  gtk_style_context_get_color (gtk_widget_get_style_context (widget), GTK_STATE_FLAG_NORMAL, &ink);
  if (panel->history == NULL || plot_w < 50 || plot_h < 30)
    return FALSE;
  groups = groups_of (panel->history, "curve ");

  /* the scale: from 20 to what was seen, in tens */
  for (i = 0; groups[i] != NULL; i++)
    {
      gchar *samples = g_key_file_get_string (panel->history, groups[i], "samples", NULL);
      gchar **each = g_strsplit (samples != NULL ? samples : "", " ", -1);

      for (j = 0; each[j] != NULL; j++)
        {
          const gchar *colon = strchr (each[j], ':');

          if (colon != NULL)
            high = MAX (high, g_ascii_strtod (colon + 1, NULL));
        }
      g_strfreev (each);
      g_free (samples);
    }
  high = ceil (high / 10.0) * 10.0;

  cairo_set_line_width (cr, 1);
  cairo_select_font_face (cr, "sans-serif", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
  cairo_set_font_size (cr, 11);
  for (i = 0; i <= (guint) ((high - low) / 10); i++)
    {
      gdouble y = top + plot_h - (i * 10.0) / (high - low) * plot_h;
      gchar text[16];

      cairo_set_source_rgba (cr, ink.red, ink.green, ink.blue, 0.15);
      cairo_move_to (cr, left, floor (y) + 0.5);
      cairo_line_to (cr, left + plot_w, floor (y) + 0.5);
      cairo_stroke (cr);
      cairo_set_source_rgba (cr, ink.red, ink.green, ink.blue, 0.7);
      g_snprintf (text, sizeof text, "%.0f °C", low + i * 10.0);
      cairo_move_to (cr, 4, y + 4);
      cairo_show_text (cr, text);
    }
  cairo_move_to (cr, left, height - 6);
  cairo_show_text (cr, _("30 minutes ago"));
  {
    cairo_text_extents_t extents;

    cairo_text_extents (cr, _("now"), &extents);
    cairo_move_to (cr, left + plot_w - extents.width, height - 6);
    cairo_show_text (cr, _("now"));
  }

  cairo_set_line_width (cr, 2);
  for (i = 0; groups[i] != NULL; i++)
    {
      gchar *samples = g_key_file_get_string (panel->history, groups[i], "samples", NULL);
      gchar **each = g_strsplit (samples != NULL ? samples : "", " ", -1);
      const gdouble *colour = colours[i % G_N_ELEMENTS (colours)];
      gdouble last = 0;
      gboolean started = FALSE;
      gchar *legend;

      cairo_set_source_rgb (cr, colour[0], colour[1], colour[2]);
      for (j = 0; each[j] != NULL; j++)
        {
          const gchar *colon = strchr (each[j], ':');
          gdouble ago, x, y;

          if (colon == NULL)
            continue;
          ago = g_ascii_strtod (each[j], NULL);
          last = g_ascii_strtod (colon + 1, NULL);
          x = left + plot_w - CLAMP (ago, 0, 1800) / 1800.0 * plot_w;
          y = top + plot_h - (CLAMP (last, low, high) - low) / (high - low) * plot_h;
          if (started)
            cairo_line_to (cr, x, y);
          else
            cairo_move_to (cr, x, y);
          started = TRUE;
        }
      cairo_stroke (cr);
      if (started)
        {
          legend = g_strdup_printf ("%s %.0f °C", groups[i] + strlen ("curve "), last);
          cairo_move_to (cr, left + 8 + i * 110.0, top + 12);
          cairo_show_text (cr, legend);
          g_free (legend);
        }
      g_strfreev (each);
      g_free (samples);
    }
  g_strfreev (groups);
  return FALSE;
}

/* ---- the curves ---- */

#define CURVE_LOW  20.0     /* degrees at the left edge */
#define CURVE_HIGH 100.0

static void
curve_box (GtkWidget *area, gdouble *left, gdouble *top, gdouble *width, gdouble *height)
{
  *left = 48;
  *top = 14;
  *width = gtk_widget_get_allocated_width (area) - *left - 16;
  *height = gtk_widget_get_allocated_height (area) - *top - 30;
}

static void
dot_place (GtkWidget *area, const Dot *dot, gdouble *x, gdouble *y)
{
  gdouble left, top, width, height;

  curve_box (area, &left, &top, &width, &height);
  *x = left + (CLAMP (dot->temp, CURVE_LOW, CURVE_HIGH) - CURVE_LOW) / (CURVE_HIGH - CURVE_LOW) * width;
  *y = top + height - dot->duty / 100.0 * height;
}

/* The points of the curve that is picked, as the regulator has them. */
static void
curve_load (Panel *panel)
{
  gchar *group, *text;
  gchar **words;
  guint i;

  g_array_set_size (panel->points, 0);
  panel->dirty = FALSE;
  panel->dragged = -1;
  if (panel->curve == NULL || panel->status == NULL)
    return;
  group = g_strconcat ("curve ", panel->curve, NULL);
  text = g_key_file_get_string (panel->status, group, "points", NULL);
  words = g_strsplit (text != NULL ? text : "", " ", -1);
  for (i = 0; words[i] != NULL; i++)
    {
      Dot dot;

      if (sscanf (words[i], "%d:%d", &dot.temp, &dot.duty) == 2)
        g_array_append_val (panel->points, dot);
    }
  g_strfreev (words);
  g_free (text);
  g_free (group);
}

static void
curve_show (Panel *panel)
{
  gchar *group, *sensors, *load, *text;

  gtk_widget_set_sensitive (panel->curve_apply, panel->dirty && panel->may_write);
  gtk_widget_set_sensitive (panel->curve_revert, panel->dirty);
  gtk_widget_queue_draw (panel->curve_area);
  if (panel->curve == NULL || panel->status == NULL)
    {
      gtk_label_set_text (GTK_LABEL (panel->curve_about), "");
      return;
    }
  group = g_strconcat ("curve ", panel->curve, NULL);
  sensors = g_key_file_get_string (panel->status, group, "sensors", NULL);
  load = g_key_file_get_string (panel->status, group, "load", NULL);
  if (sensors != NULL && g_str_has_suffix (sensors, ";"))
    sensors[strlen (sensors) - 1] = '\0';
  if (g_strcmp0 (load, "cpu") == 0)
    text = g_strdup_printf (_("It looks at: %s. It looks ahead when the processor is busy."), sensors);
  else if (g_strcmp0 (load, "gpu") == 0)
    text = g_strdup_printf (_("It looks at: %s. It looks ahead when the card is busy."), sensors);
  else
    text = g_strdup_printf (_("It looks at: %s."), sensors);
  gtk_label_set_text (GTK_LABEL (panel->curve_about), text);
  g_free (text);
  g_free (load);
  g_free (sensors);
  g_free (group);
}

static void
on_curve_picked (GtkComboBox *combo, gpointer data)
{
  Panel *panel = data;

  if (panel->updating)
    return;
  g_free (panel->curve);
  panel->curve = g_strdup (gtk_combo_box_get_active_id (combo));
  curve_load (panel);
  curve_show (panel);
}

static void
fill_curves (Panel *panel, GKeyFile *status)
{
  gchar **groups = groups_of (status, "curve ");
  gchar *key = g_strjoinv ("|", groups);
  guint i;

  if (g_strcmp0 (key, panel->gpus_key) != 0)
    {
      gtk_combo_box_text_remove_all (GTK_COMBO_BOX_TEXT (panel->curve_pick));
      for (i = 0; groups[i] != NULL; i++)
        gtk_combo_box_text_append (GTK_COMBO_BOX_TEXT (panel->curve_pick),
                                   groups[i] + strlen ("curve "), groups[i] + strlen ("curve "));
      g_free (panel->gpus_key);
      panel->gpus_key = g_strdup (key);
      if (panel->curve == NULL || !gtk_combo_box_set_active_id (GTK_COMBO_BOX (panel->curve_pick), panel->curve))
        {
          g_free (panel->curve);
          panel->curve = groups[0] != NULL ? g_strdup (groups[0] + strlen ("curve ")) : NULL;
          gtk_combo_box_set_active_id (GTK_COMBO_BOX (panel->curve_pick), panel->curve);
          panel->dirty = FALSE;
        }
    }
  /* what the hand is changing is not taken away from under it */
  if (!panel->dirty)
    curve_load (panel);
  curve_show (panel);
  g_free (key);
  g_strfreev (groups);
}

static gboolean
on_draw_curve (GtkWidget *widget, cairo_t *cr, gpointer data)
{
  Panel *panel = data;
  gdouble left, top, width, height, x, y;
  GdkRGBA ink;
  guint i;

  curve_box (widget, &left, &top, &width, &height);
  if (width < 60 || height < 40)
    return FALSE;
  gtk_style_context_get_color (gtk_widget_get_style_context (widget), GTK_STATE_FLAG_NORMAL, &ink);
  cairo_select_font_face (cr, "sans-serif", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
  cairo_set_font_size (cr, 11);
  cairo_set_line_width (cr, 1);
  for (i = 0; i <= 4; i++)
    {
      gchar text[16];

      y = floor (top + height - i * height / 4) + 0.5;
      cairo_set_source_rgba (cr, ink.red, ink.green, ink.blue, 0.15);
      cairo_move_to (cr, left, y);
      cairo_line_to (cr, left + width, y);
      cairo_stroke (cr);
      cairo_set_source_rgba (cr, ink.red, ink.green, ink.blue, 0.7);
      g_snprintf (text, sizeof text, "%u%%", i * 25);
      cairo_move_to (cr, 8, y + 4);
      cairo_show_text (cr, text);
    }
  for (i = 0; i <= 8; i++)
    {
      gchar text[16];

      x = floor (left + i * width / 8) + 0.5;
      cairo_set_source_rgba (cr, ink.red, ink.green, ink.blue, 0.15);
      cairo_move_to (cr, x, top);
      cairo_line_to (cr, x, top + height);
      cairo_stroke (cr);
      cairo_set_source_rgba (cr, ink.red, ink.green, ink.blue, 0.7);
      g_snprintf (text, sizeof text, "%.0f °C", CURVE_LOW + i * 10.0);
      cairo_move_to (cr, x - 14, top + height + 18);
      cairo_show_text (cr, text);
    }
  if (panel->points->len == 0)
    return FALSE;

  /* flat before the first point and after the last one */
  cairo_set_source_rgb (cr, 0.31, 0.70, 1.00);
  cairo_set_line_width (cr, 2.5);
  dot_place (widget, &g_array_index (panel->points, Dot, 0), &x, &y);
  cairo_move_to (cr, left, y);
  for (i = 0; i < panel->points->len; i++)
    {
      dot_place (widget, &g_array_index (panel->points, Dot, i), &x, &y);
      cairo_line_to (cr, x, y);
    }
  cairo_line_to (cr, left + width, y);
  cairo_stroke (cr);
  for (i = 0; i < panel->points->len; i++)
    {
      const Dot *dot = &g_array_index (panel->points, Dot, i);
      gchar text[24];

      dot_place (widget, dot, &x, &y);
      cairo_new_sub_path (cr);
      cairo_arc (cr, x, y, (gint) i == panel->dragged ? 8 : 6, 0, 2 * G_PI);
      cairo_set_source_rgb (cr, 0.31, 0.70, 1.00);
      cairo_fill_preserve (cr);
      cairo_set_source_rgb (cr, 1, 1, 1);
      cairo_set_line_width (cr, 1.5);
      cairo_stroke (cr);
      cairo_set_source_rgba (cr, ink.red, ink.green, ink.blue, 0.9);
      g_snprintf (text, sizeof text, "%d°: %d%%", dot->temp, dot->duty);
      cairo_move_to (cr, MIN (x + 8, left + width - 60), MAX (y - 9, top + 10));
      cairo_show_text (cr, text);
    }

  /* where the temperature is now */
  if (panel->status != NULL && panel->curve != NULL)
    {
      gchar *group = g_strconcat ("curve ", panel->curve, NULL);
      gchar *now = g_key_file_get_string (panel->status, group, "celsius", NULL);

      if (now != NULL)
        {
          Dot here = { (gint) (g_ascii_strtod (now, NULL) + 0.5), 0 };
          const double dashes[] = { 4, 4 };

          dot_place (widget, &here, &x, &y);
          cairo_set_source_rgb (cr, 1.00, 0.60, 0.20);
          cairo_set_line_width (cr, 1.5);
          cairo_set_dash (cr, dashes, 2, 0);
          cairo_move_to (cr, x, top);
          cairo_line_to (cr, x, top + height);
          cairo_stroke (cr);
          cairo_set_dash (cr, NULL, 0, 0);
          cairo_move_to (cr, MIN (x + 5, left + width - 70), top + 11);
          cairo_show_text (cr, _("now"));
        }
      g_free (now);
      g_free (group);
    }
  return FALSE;
}

/* The point under (x, y), -1 when there is none near. */
static gint
dot_at (Panel *panel, gdouble x, gdouble y)
{
  guint i;

  for (i = 0; i < panel->points->len; i++)
    {
      gdouble px, py;

      dot_place (panel->curve_area, &g_array_index (panel->points, Dot, i), &px, &py);
      if (fabs (px - x) <= 12 && fabs (py - y) <= 12)
        return (gint) i;
    }
  return -1;
}

/* What (x, y) is in degrees and percent. */
static Dot
dot_from (Panel *panel, gdouble x, gdouble y)
{
  gdouble left, top, width, height;
  Dot dot;

  curve_box (panel->curve_area, &left, &top, &width, &height);
  dot.temp = (gint) floor (CURVE_LOW + (x - left) / width * (CURVE_HIGH - CURVE_LOW) + 0.5);
  dot.duty = (gint) floor ((top + height - y) / height * 100 + 0.5);
  dot.temp = CLAMP (dot.temp, (gint) CURVE_LOW, (gint) CURVE_HIGH);
  dot.duty = CLAMP (dot.duty, 0, 100);
  return dot;
}

/* A point is kept between its neighbours: hotter is never slower. */
static void
dot_move (Panel *panel, gint index, Dot to)
{
  Dot *dot = &g_array_index (panel->points, Dot, index);
  gint low_t = (gint) CURVE_LOW, high_t = (gint) CURVE_HIGH, low_d = 0, high_d = 100;

  if (index > 0)
    {
      low_t = g_array_index (panel->points, Dot, index - 1).temp + 1;
      low_d = g_array_index (panel->points, Dot, index - 1).duty;
    }
  if (index + 1 < (gint) panel->points->len)
    {
      high_t = g_array_index (panel->points, Dot, index + 1).temp - 1;
      high_d = g_array_index (panel->points, Dot, index + 1).duty;
    }
  dot->temp = CLAMP (to.temp, low_t, MAX (low_t, high_t));
  dot->duty = CLAMP (to.duty, low_d, high_d);
  panel->dirty = TRUE;
}

static gboolean
on_curve_press (GtkWidget *widget, GdkEventButton *event, gpointer data)
{
  Panel *panel = data;
  gint index = dot_at (panel, event->x, event->y);

  if (!panel->may_write || panel->curve == NULL)
    return TRUE;
  if (event->button == 3 && index >= 0 && panel->points->len > 1)
    {
      g_array_remove_index (panel->points, index);
      panel->dirty = TRUE;
    }
  else if (event->button == 1 && event->type == GDK_2BUTTON_PRESS && index < 0)
    {
      Dot dot = dot_from (panel, event->x, event->y);
      guint at = 0;

      /* in its place by temperature, then squeezed between its neighbours */
      while (at < panel->points->len && g_array_index (panel->points, Dot, at).temp < dot.temp)
        at++;
      if (at < panel->points->len && g_array_index (panel->points, Dot, at).temp == dot.temp)
        return TRUE;
      g_array_insert_val (panel->points, at, dot);
      dot_move (panel, (gint) at, dot);
    }
  else if (event->button == 1 && event->type == GDK_BUTTON_PRESS)
    panel->dragged = index;
  curve_show (panel);
  return TRUE;
}

static gboolean
on_curve_motion (GtkWidget *widget, GdkEventMotion *event, gpointer data)
{
  Panel *panel = data;

  if (panel->dragged < 0 || panel->dragged >= (gint) panel->points->len)
    return TRUE;
  dot_move (panel, panel->dragged, dot_from (panel, event->x, event->y));
  curve_show (panel);
  return TRUE;
}

static gboolean
on_curve_release (GtkWidget *widget, GdkEventButton *event, gpointer data)
{
  Panel *panel = data;

  panel->dragged = -1;
  gtk_widget_queue_draw (widget);
  return TRUE;
}

static void
on_curve_apply (GtkButton *button, gpointer data)
{
  Panel *panel = data;
  GString *line = g_string_new ("points ");
  guint i;

  g_string_append (line, panel->curve);
  for (i = 0; i < panel->points->len; i++)
    {
      const Dot *dot = &g_array_index (panel->points, Dot, i);

      g_string_append_printf (line, " %d:%d", dot->temp, dot->duty);
    }
  panel->dirty = FALSE;
  tell (panel, line->str);
  g_string_free (line, TRUE);
}

static void
on_curve_revert (GtkButton *button, gpointer data)
{
  Panel *panel = data;

  curve_load (panel);
  curve_show (panel);
}

/* ---- asking ---- */

static void
refresh (Panel *panel)
{
  GError *error = NULL;
  gchar *answer = mc_client_ask (panel->client, "status", &error);
  GKeyFile *status;
  gchar *profile, *version, *text;

  if (answer == NULL)
    {
      g_clear_error (&error);
      gtk_stack_set_visible_child_name (GTK_STACK (panel->outer), "offline");
      gtk_header_bar_set_subtitle (GTK_HEADER_BAR (panel->header), _("the regulator does not answer"));
      return;
    }
  status = g_key_file_new ();
  if (!g_key_file_load_from_data (status, answer, -1, G_KEY_FILE_NONE, NULL))
    {
      g_key_file_free (status);
      g_free (answer);
      return;
    }
  g_free (answer);

  panel->updating = TRUE;
  panel->may_write = g_key_file_get_boolean (status, "daemon", "may-write", NULL);
  panel->only_looking = mc_client_watching (panel->client);
  gtk_stack_set_visible_child_name (GTK_STACK (panel->outer), "content");
  version = g_key_file_get_string (status, "daemon", "version", NULL);
  text = panel->only_looking ? g_strdup (_("regulator off: only looking"))
                             : g_strdup_printf (_("regulator %s"), version != NULL ? version : "?");
  gtk_header_bar_set_subtitle (GTK_HEADER_BAR (panel->header), text);
  g_free (text);
  g_free (version);

  profile = g_key_file_get_string (status, "daemon", "profile", NULL);
  gtk_combo_box_set_active_id (GTK_COMBO_BOX (panel->profile), profile);
  g_free (profile);
  gtk_widget_set_sensitive (panel->profile, panel->may_write);
  gtk_widget_set_visible (panel->read_only, !panel->may_write && !panel->only_looking);
  /* nothing to choose, to drag or to draw when nobody regulates */
  gtk_widget_set_visible (panel->watching, panel->only_looking);
  gtk_widget_set_visible (panel->profile, !panel->only_looking);
  gtk_widget_set_visible (panel->chart, !panel->only_looking);
  gtk_widget_set_visible (panel->fans_note, !panel->only_looking);
  gtk_widget_set_visible (gtk_stack_get_child_by_name (GTK_STACK (panel->stack), "curves"), !panel->only_looking);

  fill_fans (panel, status);
  fill_sensors (panel, status);
  fill_gpus (panel, status);
  fill_more (panel, status);
  fill_lights (panel, status);
  g_clear_pointer (&panel->status, g_key_file_free);
  panel->status = status;
  fill_curves (panel, status);
  panel->updating = FALSE;

  /* the last half hour moves slowly: asked every third time */
  if (panel->ticks++ % 3 == 0)
    {
      answer = mc_client_ask (panel->client, "history", NULL);
      if (answer != NULL)
        {
          GKeyFile *history = g_key_file_new ();

          if (g_key_file_load_from_data (history, answer, -1, G_KEY_FILE_NONE, NULL))
            {
              g_clear_pointer (&panel->history, g_key_file_free);
              panel->history = history;
              gtk_widget_queue_draw (panel->chart);
            }
          else
            g_key_file_free (history);
          g_free (answer);
        }
    }
}

static gboolean
on_timer (gpointer data)
{
  refresh (data);
  return G_SOURCE_CONTINUE;
}

static void
on_profile (GtkComboBox *combo, gpointer data)
{
  Panel *panel = data;
  const gchar *id = gtk_combo_box_get_active_id (combo);
  gchar *line;

  if (panel->updating || id == NULL)
    return;
  line = g_strconcat ("profile ", id, NULL);
  tell (panel, line);
  g_free (line);
}

static void
on_destroy (GtkWidget *window, gpointer data)
{
  Panel *panel = data;

  g_source_remove (panel->timer);
  if (panel->said_source != 0)
    g_source_remove (panel->said_source);
  g_hash_table_destroy (panel->rows);
  g_hash_table_destroy (panel->values);
  g_hash_table_destroy (panel->bars);
  g_clear_pointer (&panel->history, g_key_file_free);
  g_clear_pointer (&panel->status, g_key_file_free);
  g_array_free (panel->points, TRUE);
  g_free (panel->curve);
  g_free (panel->gpus_key);
  g_free (panel->more_key);
  g_free (panel->lights_key);
  mc_client_free (panel->client);
  g_free (panel->rows_key);
  g_free (panel->values_key);
  g_free (panel);
}

static GtkWidget *
scrolled (GtkWidget *child)
{
  GtkWidget *window = gtk_scrolled_window_new (NULL, NULL);

  gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (window), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_container_add (GTK_CONTAINER (window), child);
  return window;
}

GtkWidget *
mc_panel_new (GtkApplication *app)
{
  Panel *panel = g_new0 (Panel, 1);
  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0), *page, *switcher, *label;
  guint i;

  panel->client = mc_client_new (NULL);
  {
    /* the cards: a soft box that works on a light and on a dark theme, with
     * an edge that turns amber and red with what is inside */
    GtkCssProvider *css = gtk_css_provider_new ();

    gtk_css_provider_load_from_data (css,
        ".mc-card { border-radius: 12px; border: 1px solid alpha(@theme_fg_color, 0.14);"
        "           background-color: alpha(@theme_fg_color, 0.045); padding: 14px; }"
        ".mc-card.warm { border-color: alpha(#e5a50a, 0.9); background-color: alpha(#e5a50a, 0.07); }"
        ".mc-card.hot { border-color: #ed333b; background-color: alpha(#ed333b, 0.12); }"
        /* a line of a list, not a box to itself */
        ".mc-card.mc-line { padding: 4px 10px; border-radius: 8px; }"
        /* the sliders: a thin bar that fills, a small handle only where a hand may take it.
         * One that cannot be moved (a fan that drives itself) is then simply the bar of its speed. */
        "scale.mc-bar { padding: 0; }"
        "scale.mc-bar trough { min-height: 6px; border-radius: 3px; border: none;"
        "                      background-color: alpha(@theme_fg_color, 0.16); }"
        "scale.mc-bar highlight { min-height: 6px; border-radius: 3px; border: none; background-image: none;"
        "                         background-color: @theme_selected_bg_color; }"
        "scale.mc-bar slider { min-width: 12px; min-height: 12px; margin: -4px; border-radius: 7px; border: none;"
        "                      box-shadow: none; background-image: none; background-color: @theme_fg_color; }"
        "scale.mc-bar:disabled highlight { background-color: #2ec27e; }"
        "scale.mc-bar:disabled slider { min-width: 0; min-height: 0; margin: 0; background-color: transparent; }"
        "scale.mc-bar value { margin-left: 8px; }"
        "scale.mc-bar:disabled { opacity: 1; }", -1, NULL);
    gtk_style_context_add_provider_for_screen (gdk_screen_get_default (), GTK_STYLE_PROVIDER (css),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref (css);
  }
  panel->rows = g_hash_table_new_full (g_str_hash, g_str_equal, NULL, row_free);
  panel->values = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  panel->points = g_array_new (FALSE, FALSE, sizeof (Dot));
  panel->dragged = -1;

  panel->window = gtk_application_window_new (app);
  gtk_window_set_default_size (GTK_WINDOW (panel->window), 1180, 680);
  gtk_window_set_icon_name (GTK_WINDOW (panel->window), APP_ID);
  g_signal_connect (panel->window, "destroy", G_CALLBACK (on_destroy), panel);

  panel->header = gtk_header_bar_new ();
  gtk_header_bar_set_title (GTK_HEADER_BAR (panel->header), "Manzolo Cooling");
  gtk_header_bar_set_show_close_button (GTK_HEADER_BAR (panel->header), TRUE);
  gtk_window_set_titlebar (GTK_WINDOW (panel->window), panel->header);

  panel->stack = gtk_stack_new ();
  gtk_widget_set_name (panel->stack, "pages");
  switcher = gtk_stack_switcher_new ();
  gtk_stack_switcher_set_stack (GTK_STACK_SWITCHER (switcher), GTK_STACK (panel->stack));
  gtk_header_bar_pack_start (GTK_HEADER_BAR (panel->header), switcher);

  panel->profile = gtk_combo_box_text_new ();
  gtk_widget_set_name (panel->profile, "profile");
  gtk_widget_set_tooltip_text (panel->profile, _("Profile: how eager the automatic fans are. It stays after a restart."));
  for (i = 0; i < G_N_ELEMENTS (profile_ids); i++)
    gtk_combo_box_text_append (GTK_COMBO_BOX_TEXT (panel->profile), profile_ids[i], _(profile_names[i]));
  g_signal_connect (panel->profile, "changed", G_CALLBACK (on_profile), panel);
  gtk_header_bar_pack_end (GTK_HEADER_BAR (panel->header), panel->profile);

  /* fans and pump */
  page = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  panel->read_only = dim_label (_("You can look but not change: only root and who is in the group sudo can."));
  gtk_widget_set_margin_start (panel->read_only, 12);
  gtk_widget_set_margin_top (panel->read_only, 8);
  gtk_widget_set_no_show_all (panel->read_only, TRUE);
  gtk_box_pack_start (GTK_BOX (page), panel->read_only, FALSE, FALSE, 0);
  panel->watching = dim_label (_("The regulator is off: this window only looks, and the fans are driven by whoever "
                                 "drove them before. You can turn it on under \"Other hardware\"."));
  gtk_widget_set_name (panel->watching, "watching");
  gtk_label_set_line_wrap (GTK_LABEL (panel->watching), TRUE);
  g_object_set (panel->watching, "margin", 12, NULL);
  gtk_widget_set_no_show_all (panel->watching, TRUE);
  gtk_box_pack_start (GTK_BOX (page), panel->watching, FALSE, FALSE, 0);
  panel->fans = gtk_list_box_new ();
  gtk_widget_set_name (panel->fans, "fans");
  gtk_list_box_set_selection_mode (GTK_LIST_BOX (panel->fans), GTK_SELECTION_NONE);
  gtk_box_pack_start (GTK_BOX (page), scrolled (panel->fans), TRUE, TRUE, 0);
  label = dim_label (_("Automatic: the speed follows the temperatures, a little ahead or behind with the profile. "
                       "By hand: the speed you choose, never below the minimum of the fan; "
                       "at a critical temperature it goes to full speed all the same."));
  gtk_label_set_line_wrap (GTK_LABEL (label), TRUE);
  g_object_set (label, "margin", 12, NULL);
  panel->fans_note = label;
  gtk_box_pack_start (GTK_BOX (page), label, FALSE, FALSE, 0);
  gtk_stack_add_titled (GTK_STACK (panel->stack), page, "fans", _("Fans and pump"));

  /* temperatures */
  page = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  panel->chart = gtk_drawing_area_new ();
  gtk_widget_set_size_request (panel->chart, -1, 190);
  g_signal_connect (panel->chart, "draw", G_CALLBACK (on_draw_chart), panel);
  gtk_box_pack_start (GTK_BOX (page), panel->chart, FALSE, FALSE, 0);
  panel->sensors = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 12);
  gtk_widget_set_name (panel->sensors, "sensors");
  gtk_box_set_homogeneous (GTK_BOX (panel->sensors), TRUE);
  gtk_widget_set_valign (panel->sensors, GTK_ALIGN_START);
  g_object_set (panel->sensors, "margin", 12, NULL);
  panel->columns = 3;
  panel->bars = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  g_signal_connect (panel->sensors, "size-allocate", G_CALLBACK (on_sensors_width), panel);
  gtk_box_pack_start (GTK_BOX (page), scrolled (panel->sensors), TRUE, TRUE, 0);
  gtk_stack_add_titled (GTK_STACK (panel->stack), page, "temperatures", _("Temperatures"));

  /* the curves */
  page = gtk_box_new (GTK_ORIENTATION_VERTICAL, 8);
  g_object_set (page, "margin", 12, NULL);
  {
    GtkWidget *bar = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 10);

    panel->curve_pick = gtk_combo_box_text_new ();
    gtk_widget_set_name (panel->curve_pick, "curve-pick");
    g_signal_connect (panel->curve_pick, "changed", G_CALLBACK (on_curve_picked), panel);
    gtk_box_pack_start (GTK_BOX (bar), gtk_label_new (_("Curve")), FALSE, FALSE, 0);
    gtk_box_pack_start (GTK_BOX (bar), panel->curve_pick, FALSE, FALSE, 0);
    panel->curve_about = dim_label (NULL);
    gtk_label_set_ellipsize (GTK_LABEL (panel->curve_about), PANGO_ELLIPSIZE_END);
    gtk_box_pack_start (GTK_BOX (bar), panel->curve_about, TRUE, TRUE, 0);
    panel->curve_revert = gtk_button_new_with_mnemonic (_("_Undo"));
    g_signal_connect (panel->curve_revert, "clicked", G_CALLBACK (on_curve_revert), panel);
    gtk_box_pack_start (GTK_BOX (bar), panel->curve_revert, FALSE, FALSE, 0);
    panel->curve_apply = gtk_button_new_with_mnemonic (_("_Apply"));
    gtk_widget_set_name (panel->curve_apply, "curve-apply");
    gtk_style_context_add_class (gtk_widget_get_style_context (panel->curve_apply), "suggested-action");
    g_signal_connect (panel->curve_apply, "clicked", G_CALLBACK (on_curve_apply), panel);
    gtk_box_pack_start (GTK_BOX (bar), panel->curve_apply, FALSE, FALSE, 0);
    gtk_box_pack_start (GTK_BOX (page), bar, FALSE, FALSE, 0);
  }
  panel->curve_area = gtk_drawing_area_new ();
  gtk_widget_set_name (panel->curve_area, "curve-area");
  gtk_widget_add_events (panel->curve_area, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_BUTTON1_MOTION_MASK);
  g_signal_connect (panel->curve_area, "draw", G_CALLBACK (on_draw_curve), panel);
  g_signal_connect (panel->curve_area, "button-press-event", G_CALLBACK (on_curve_press), panel);
  g_signal_connect (panel->curve_area, "motion-notify-event", G_CALLBACK (on_curve_motion), panel);
  g_signal_connect (panel->curve_area, "button-release-event", G_CALLBACK (on_curve_release), panel);
  gtk_box_pack_start (GTK_BOX (page), panel->curve_area, TRUE, TRUE, 0);
  label = dim_label (_("Drag a point to move it; a double click adds one, the right button takes one away. "
                       "Hotter is never slower. Nothing changes until you press Apply."));
  gtk_label_set_line_wrap (GTK_LABEL (label), TRUE);
  gtk_box_pack_start (GTK_BOX (page), label, FALSE, FALSE, 0);
  gtk_stack_add_titled (GTK_STACK (panel->stack), page, "curves", _("Curves"));

  /* the cards */
  panel->gpus = gtk_box_new (GTK_ORIENTATION_VERTICAL, 10);
  gtk_widget_set_name (panel->gpus, "gpus");
  g_object_set (panel->gpus, "margin", 18, NULL);
  gtk_stack_add_titled (GTK_STACK (panel->stack), panel->gpus, "nvidia", "NVIDIA");

  /* the lights, when there are any */
  page = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  panel->lights_note = dim_label (_("The lights are told by the regulator, which is off: turn it on under \"Other hardware\"."));
  gtk_label_set_line_wrap (GTK_LABEL (panel->lights_note), TRUE);
  g_object_set (panel->lights_note, "margin", 12, NULL);
  gtk_widget_set_no_show_all (panel->lights_note, TRUE);
  gtk_box_pack_start (GTK_BOX (page), panel->lights_note, FALSE, FALSE, 0);
  {
    GtkWidget *bar = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 12);

    panel->lights_all = gtk_button_new_with_mnemonic (_("Turn _all the lights off"));
    gtk_widget_set_name (panel->lights_all, "lights-all");
    g_signal_connect (panel->lights_all, "clicked", G_CALLBACK (on_lights_all), panel);
    panel->lights_dark = dim_label (_("All off. What you choose here is kept, and shown when you turn them on again."));
    gtk_widget_set_no_show_all (panel->lights_dark, TRUE);
    g_object_set (bar, "margin-start", 12, "margin-end", 12, "margin-top", 12, NULL);
    gtk_box_pack_start (GTK_BOX (bar), panel->lights_all, FALSE, FALSE, 0);
    gtk_box_pack_start (GTK_BOX (bar), panel->lights_dark, FALSE, FALSE, 0);
    gtk_box_pack_start (GTK_BOX (page), bar, FALSE, FALSE, 0);
  }
  panel->lights = gtk_box_new (GTK_ORIENTATION_VERTICAL, 6);
  gtk_widget_set_name (panel->lights, "lights");
  g_object_set (panel->lights, "margin", 12, NULL);
  gtk_box_pack_start (GTK_BOX (page), scrolled (panel->lights), TRUE, TRUE, 0);
  label = dim_label (_("The device runs the effect by itself, and the regulator tells it again at every start. "
                       "A light left \"as the device has it\" is not touched."));
  gtk_label_set_line_wrap (GTK_LABEL (label), TRUE);
  g_object_set (label, "margin", 12, NULL);
  gtk_box_pack_start (GTK_BOX (page), label, FALSE, FALSE, 0);
  gtk_stack_add_titled (GTK_STACK (panel->stack), page, "lights", _("Lights"));

  /* what else there is */
  panel->more = gtk_box_new (GTK_ORIENTATION_VERTICAL, 10);
  gtk_widget_set_name (panel->more, "more");
  g_object_set (panel->more, "margin", 12, NULL);
  gtk_stack_add_titled (GTK_STACK (panel->stack), scrolled (panel->more), "more", _("Other hardware"));

  /* what is said when something goes wrong */
  panel->message_bar = gtk_revealer_new ();
  panel->message = gtk_label_new (NULL);
  gtk_widget_set_name (panel->message, "message");
  gtk_label_set_line_wrap (GTK_LABEL (panel->message), TRUE);
  g_object_set (panel->message, "margin", 10, NULL);
  gtk_container_add (GTK_CONTAINER (panel->message_bar), panel->message);
  gtk_box_pack_start (GTK_BOX (box), panel->message_bar, FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (box), panel->stack, TRUE, TRUE, 0);

  panel->offline = gtk_label_new (NULL);
  gtk_widget_set_name (panel->offline, "offline");
  gtk_label_set_justify (GTK_LABEL (panel->offline), GTK_JUSTIFY_CENTER);
  gtk_label_set_selectable (GTK_LABEL (panel->offline), TRUE);
  gtk_label_set_text (GTK_LABEL (panel->offline),
                      _("The regulator does not answer.\n\nIt is the service that drives the fans, with or without this window:\n\n"
                        "sudo systemctl enable --now manzolo-cooling\njournalctl -u manzolo-cooling -n 20"));

  panel->outer = gtk_stack_new ();
  gtk_widget_set_name (panel->outer, "outer");
  gtk_stack_add_named (GTK_STACK (panel->outer), box, "content");
  gtk_stack_add_named (GTK_STACK (panel->outer), panel->offline, "offline");
  gtk_container_add (GTK_CONTAINER (panel->window), panel->outer);

  gtk_widget_show_all (panel->window);
  refresh (panel);
  panel->timer = g_timeout_add_seconds (2, on_timer, panel);
  return panel->window;
}

typedef struct
{
  GtkWidget *window;
  gchar *file;
} Shot;

static gboolean
on_shot (gpointer data)
{
  Shot *shot = data;
  gint width = gtk_widget_get_allocated_width (shot->window), height = gtk_widget_get_allocated_height (shot->window);
  cairo_surface_t *surface = cairo_image_surface_create (CAIRO_FORMAT_RGB24, width, height);
  cairo_t *cr = cairo_create (surface);

  gtk_widget_draw (shot->window, cr);
  cairo_destroy (cr);
  cairo_surface_write_to_png (surface, shot->file);
  cairo_surface_destroy (surface);
  g_application_quit (g_application_get_default ());
  g_free (shot->file);
  g_free (shot);
  return G_SOURCE_REMOVE;
}

void
mc_panel_snapshot (GtkWidget *window, const gchar *page, const gchar *file)
{
  Shot *shot = g_new0 (Shot, 1);
  GtkWidget *outer = gtk_bin_get_child (GTK_BIN (window));
  GtkWidget *box = gtk_stack_get_child_by_name (GTK_STACK (outer), "content");
  GList *children = gtk_container_get_children (GTK_CONTAINER (box)), *l;

  for (l = children; l != NULL; l = l->next)
    if (GTK_IS_STACK (l->data) && page != NULL)
      gtk_stack_set_visible_child_name (GTK_STACK (l->data), page);
  g_list_free (children);
  shot->window = window;
  shot->file = g_strdup (file);
  /* after the regulator has been asked twice, the half hour included */
  g_timeout_add (3500, on_shot, shot);
}
