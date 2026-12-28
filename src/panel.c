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
  GtkWidget *row, *name, *detail, *rpm, *level, *percent, *toggle, *scale, *calibrate;
  GtkWidget *automatic, *menu;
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
  GtkWidget *hottest[8];   /* of each kind of thing, the label with its hottest sensor */
  gchar     *more_key;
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
  GtkWidget *grid = gtk_grid_new (), *names = gtk_box_new (GTK_ORIENTATION_VERTICAL, 2);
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

  gtk_grid_set_column_spacing (GTK_GRID (grid), 14);
  gtk_container_set_border_width (GTK_CONTAINER (grid), 10);
  row->picture = gtk_drawing_area_new ();
  gtk_widget_set_size_request (row->picture, 34, 34);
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
  gtk_widget_set_size_request (names, 200, -1);
  gtk_grid_attach (GTK_GRID (grid), names, 0, 0, 1, 1);

  row->rpm = gtk_label_new (NULL);
  gtk_label_set_xalign (GTK_LABEL (row->rpm), 1);
  gtk_label_set_width_chars (GTK_LABEL (row->rpm), 13);
  gtk_grid_attach (GTK_GRID (grid), row->rpm, 1, 0, 1, 1);

  row->level = gtk_level_bar_new_for_interval (0, 100);
  gtk_widget_set_size_request (row->level, 130, -1);
  gtk_widget_set_valign (row->level, GTK_ALIGN_CENTER);
  /* no colours of its own for "low" and "high": slow is not bad */
  gtk_level_bar_remove_offset_value (GTK_LEVEL_BAR (row->level), GTK_LEVEL_BAR_OFFSET_LOW);
  gtk_level_bar_remove_offset_value (GTK_LEVEL_BAR (row->level), GTK_LEVEL_BAR_OFFSET_HIGH);
  gtk_level_bar_remove_offset_value (GTK_LEVEL_BAR (row->level), GTK_LEVEL_BAR_OFFSET_FULL);
  gtk_grid_attach (GTK_GRID (grid), row->level, 2, 0, 1, 1);
  row->percent = gtk_label_new (NULL);
  gtk_label_set_xalign (GTK_LABEL (row->percent), 1);
  gtk_label_set_width_chars (GTK_LABEL (row->percent), 5);
  gtk_grid_attach (GTK_GRID (grid), row->percent, 3, 0, 1, 1);

  row->automatic = automatic;
  gtk_grid_attach (GTK_GRID (grid), automatic, 4, 0, 1, 1);
  row->toggle = gtk_switch_new ();
  gtk_widget_set_valign (row->toggle, GTK_ALIGN_CENTER);
  g_signal_connect (row->toggle, "state-set", G_CALLBACK (on_toggle), row);
  gtk_grid_attach (GTK_GRID (grid), row->toggle, 5, 0, 1, 1);

  row->scale = gtk_scale_new_with_range (GTK_ORIENTATION_HORIZONTAL, 0, 100, 1);
  gtk_scale_set_value_pos (GTK_SCALE (row->scale), GTK_POS_RIGHT);
  gtk_widget_set_size_request (row->scale, 190, -1);
  g_signal_connect (row->scale, "value-changed", G_CALLBACK (on_scale), row);
  gtk_grid_attach (GTK_GRID (grid), row->scale, 6, 0, 1, 1);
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

  if (!present)
    text = g_strdup (_("not found: is it plugged in?"));
  else if (*reason != '\0')
    text = g_strdup_printf ("%s · %s", row->id, reason);
  else
    text = g_strdup (row->id);
  gtk_label_set_text (GTK_LABEL (row->detail), text);
  g_free (text);

  if (g_key_file_has_key (status, group, "rpm", NULL))
    text = g_strdup_printf (_("%d rpm"), g_key_file_get_integer (status, group, "rpm", NULL));
  else
    text = g_strdup ("");
  gtk_label_set_text (GTK_LABEL (row->rpm), text);
  g_free (text);

  gtk_level_bar_set_value (GTK_LEVEL_BAR (row->level), CLAMP (duty, 0, 100));
  text = duty >= 0 ? g_strdup_printf ("%d%%", duty) : g_strdup ("–");
  gtk_label_set_text (GTK_LABEL (row->percent), text);
  g_free (text);

  if (!busy)
    {
      gtk_switch_set_state (GTK_SWITCH (row->toggle), !manual);
      gtk_range_set_range (GTK_RANGE (row->scale), min, 100);
      gtk_range_set_value (GTK_RANGE (row->scale),
                           manual ? g_key_file_get_integer (status, group, "manual", NULL) : MAX (duty, min));
    }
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

/* The temperatures, a card for each kind of thing. A probe that is not
 * plugged in is left out. */
static void
fill_sensors (Panel *panel, GKeyFile *status)
{
  gchar **groups = groups_of (status, "sensor ");
  GString *key = g_string_new (NULL);
  gdouble hottest[G_N_ELEMENTS (kind_names)];
  guint i, kind;

  for (i = 0; groups[i] != NULL; i++)
    if (g_key_file_has_key (status, groups[i], "celsius", NULL))
      g_string_append_printf (key, "%s|", groups[i]);

  if (g_strcmp0 (key->str, panel->values_key) != 0)
    {
      g_hash_table_remove_all (panel->values);
      empty (panel->sensors);
      for (kind = 0; kind < G_N_ELEMENTS (kind_names); kind++)
        {
          GtkWidget *card = NULL, *rows = NULL;
          gint line = 0;

          panel->hottest[kind] = NULL;
          for (i = 0; groups[i] != NULL; i++)
            {
              const gchar *id = groups[i] + strlen ("sensor ");
              gchar *label, *device, *text;
              GtkWidget *name, *value;

              if (kind_of (id) != kind || !g_key_file_has_key (status, groups[i], "celsius", NULL))
                continue;
              if (card == NULL)
                {
                  GtkWidget *head = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 10), *title = gtk_label_new (NULL);
                  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 8);
                  gchar *markup = g_markup_printf_escaped ("<b>%s</b>", _(kind_names[kind]));

                  card = gtk_frame_new (NULL);
                  gtk_widget_set_valign (card, GTK_ALIGN_START);
                  g_object_set (box, "margin", 12, NULL);
                  gtk_label_set_markup (GTK_LABEL (title), markup);
                  g_free (markup);
                  gtk_label_set_xalign (GTK_LABEL (title), 0);
                  panel->hottest[kind] = gtk_label_new (NULL);
                  gtk_box_pack_start (GTK_BOX (head), picture_of (kind, 40), FALSE, FALSE, 0);
                  gtk_box_pack_start (GTK_BOX (head), title, TRUE, TRUE, 0);
                  gtk_box_pack_end (GTK_BOX (head), panel->hottest[kind], FALSE, FALSE, 0);
                  gtk_box_pack_start (GTK_BOX (box), head, FALSE, FALSE, 0);
                  rows = gtk_grid_new ();
                  gtk_grid_set_column_spacing (GTK_GRID (rows), 16);
                  gtk_grid_set_row_spacing (GTK_GRID (rows), 3);
                  gtk_box_pack_start (GTK_BOX (box), rows, FALSE, FALSE, 0);
                  gtk_container_add (GTK_CONTAINER (card), box);
                  gtk_container_add (GTK_CONTAINER (panel->sensors), card);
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
              name = dim_label (text);
              gtk_label_set_ellipsize (GTK_LABEL (name), PANGO_ELLIPSIZE_END);
              gtk_widget_set_hexpand (name, TRUE);
              gtk_widget_set_tooltip_text (name, id);
              value = gtk_label_new (NULL);
              gtk_label_set_xalign (GTK_LABEL (value), 1);
              gtk_grid_attach (GTK_GRID (rows), name, 0, line, 1, 1);
              gtk_grid_attach (GTK_GRID (rows), value, 1, line++, 1, 1);
              g_hash_table_insert (panel->values, g_strdup (id), value);
              g_free (text);
              g_free (device);
              g_free (label);
            }
        }
      gtk_widget_show_all (panel->sensors);
      g_free (panel->values_key);
      panel->values_key = g_strdup (key->str);
    }

  for (kind = 0; kind < G_N_ELEMENTS (kind_names); kind++)
    hottest[kind] = -1000;
  for (i = 0; groups[i] != NULL; i++)
    {
      const gchar *id = groups[i] + strlen ("sensor ");
      GtkWidget *value = g_hash_table_lookup (panel->values, id);
      gchar *number = g_key_file_get_string (status, groups[i], "celsius", NULL), *text;

      if (value != NULL && number != NULL)
        {
          text = degrees (status, groups[i]);
          gtk_label_set_text (GTK_LABEL (value), text);
          g_free (text);
          hottest[kind_of (id)] = MAX (hottest[kind_of (id)], g_ascii_strtod (number, NULL));
        }
      g_free (number);
    }
  for (kind = 0; kind < G_N_ELEMENTS (kind_names); kind++)
    if (panel->hottest[kind] != NULL && hottest[kind] > -1000)
      {
        gchar *markup = g_strdup_printf ("<span size=\"x-large\" weight=\"bold\">%.0f °C</span>", hottest[kind]);

        gtk_label_set_markup (GTK_LABEL (panel->hottest[kind]), markup);
        g_free (markup);
      }
  g_string_free (key, TRUE);
  g_strfreev (groups);
}

/* ---- what else the machine has ---- */

static void
more_entry (Panel *panel, Kind kind, const gchar *title, const gchar *text, const gchar *commands, const gchar *after)
{
  GtkWidget *frame = gtk_frame_new (NULL), *across = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 14);
  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 6), *label;
  gchar *markup = g_markup_printf_escaped ("<b>%s</b>", title);

  g_object_set (across, "margin", 12, NULL);
  gtk_box_pack_start (GTK_BOX (across), picture_of (kind, 40), FALSE, FALSE, 0);
  gtk_widget_set_valign (gtk_container_get_children (GTK_CONTAINER (across))->data, GTK_ALIGN_START);
  label = gtk_label_new (NULL);
  gtk_label_set_markup (GTK_LABEL (label), markup);
  g_free (markup);
  gtk_label_set_xalign (GTK_LABEL (label), 0);
  gtk_box_pack_start (GTK_BOX (box), label, FALSE, FALSE, 0);
  label = gtk_label_new (text);
  gtk_label_set_xalign (GTK_LABEL (label), 0);
  gtk_label_set_line_wrap (GTK_LABEL (label), TRUE);
  gtk_box_pack_start (GTK_BOX (box), label, FALSE, FALSE, 0);
  if (commands != NULL)
    {
      PangoAttrList *mono = pango_attr_list_new ();

      label = gtk_label_new (commands);
      pango_attr_list_insert (mono, pango_attr_family_new ("monospace"));
      gtk_label_set_attributes (GTK_LABEL (label), mono);
      pango_attr_list_unref (mono);
      gtk_label_set_xalign (GTK_LABEL (label), 0);
      gtk_label_set_selectable (GTK_LABEL (label), TRUE);
      /* to be copied with the mouse, not to be found all selected */
      gtk_widget_set_can_focus (label, FALSE);
      g_object_set (label, "margin-top", 4, "margin-bottom", 4, NULL);
      gtk_box_pack_start (GTK_BOX (box), label, FALSE, FALSE, 0);
    }
  if (after != NULL)
    {
      label = dim_label (after);
      gtk_label_set_line_wrap (GTK_LABEL (label), TRUE);
      gtk_box_pack_start (GTK_BOX (box), label, FALSE, FALSE, 0);
    }
  gtk_box_pack_start (GTK_BOX (across), box, TRUE, TRUE, 0);
  gtk_container_add (GTK_CONTAINER (frame), across);
  gtk_box_pack_start (GTK_BOX (panel->more), frame, FALSE, FALSE, 0);
}

/* What is there and is not used: what it is, why, and how to turn it on.
 * Nothing is done from here. */
static void
fill_more (Panel *panel, GKeyFile *status)
{
  gchar **fans = groups_of (status, panel->only_looking ? "no such group " : "fan ");
  gchar *disks = g_key_file_get_string (status, "hint drivetemp", "disks", NULL);
  gchar *vendor = g_key_file_get_string (status, "hint board", "vendor", NULL);
  gchar *listed = g_strjoinv ("|", fans);
  gchar *key = g_strconcat (disks != NULL ? disks : "", "#", vendor != NULL ? vendor : "", "#", listed,
                            panel->only_looking ? "#looking" : "", NULL);
  guint i;

  if (g_strcmp0 (key, panel->more_key) != 0)
    {
      empty (panel->more);
      if (disks != NULL)
        {
          gchar *text = g_strdup_printf (_("The disks on the SATA ports (%s) tell their temperature only through a module "
                                           "of the kernel that is not loaded. It only reads: nothing is written on the disks."), disks);

          more_entry (panel, KIND_DISK, _("SATA disks without a temperature"), text,
                      "sudo modprobe drivetemp\necho drivetemp | sudo tee /etc/modules-load.d/drivetemp.conf",
                      _("They appear among the temperatures within half a minute. "
                        "To go back: sudo modprobe -r drivetemp; sudo rm /etc/modules-load.d/drivetemp.conf"));
          g_free (text);
        }
      if (vendor != NULL)
        {
          gchar *text = g_strdup_printf (_("The fan connectors of the motherboard (%s) are not shown by the kernel. "
                                           "On most desktop boards they belong to a chip that the module nct6775 knows "
                                           "(it87 on many Gigabyte boards)."), vendor);

          more_entry (panel, KIND_BOARD, _("The fans of the motherboard are not visible"), text,
                      "sudo modprobe nct6775",
                      _("If the kernel answers that the resource is busy, the BIOS keeps that chip for itself: leave it so. "
                        "Loading the module changes nothing by itself: the BIOS keeps driving those fans until you add them "
                        "to the configuration. To go back: sudo modprobe -r nct6775"));
          g_free (text);
        }
      if (fans[0] != NULL)
        {
          GString *text = g_string_new (_("These can be driven and are not in the configuration:"));

          for (i = 0; fans[i] != NULL; i++)
            {
              g_string_append_printf (text, "\n  %s", fans[i] + strlen ("fan "));
              if (g_key_file_has_key (status, fans[i], "rpm", NULL))
                {
                  g_string_append (text, ", ");
                  g_string_append_printf (text, _("%d rpm"), g_key_file_get_integer (status, fans[i], "rpm", NULL));
                }
              if (g_key_file_get_boolean (status, fans[i], "firmware", NULL))
                g_string_append_printf (text, ", %s", _("driven by the BIOS"));
            }
          more_entry (panel, KIND_CONTROLLER, _("Fans the regulator leaves alone"), text->str,
                      "manzolo-coolingd --print-config",
                      _("That command writes a section [channel …] for each of them: copy the ones you want into "
                        "/etc/manzolo-cooling.conf, then: sudo systemctl reload manzolo-cooling. "
                        "A fan the BIOS drives is given back to it when the regulator stops."));
          g_string_free (text, TRUE);
        }
      if (panel->only_looking)
        more_entry (panel, KIND_CONTROLLER, _("The regulator is off"),
                    _("The fans are driven by whoever drove them before: the BIOS, or the controller by itself. "
                      "The regulator of this program can take them, on a computer where that makes sense. "
                      "Look first at what it would do, then start it:"),
                    "manzolo-coolingd --list\nmanzolo-coolingd --print-config | sudo tee /etc/manzolo-cooling.conf\n"
                    "sudoedit /etc/manzolo-cooling.conf\nsudo systemctl enable --now manzolo-cooling",
                    _("Without that file the regulator does not start. The file written by the second command is a "
                      "draft: every channel follows the processor and stays at 30% or more; say which channel is a "
                      "pump (pump=true) before starting. To go back: sudo systemctl disable --now manzolo-cooling; "
                      "the fans are given back to who drove them."));
      else if (disks == NULL && vendor == NULL && fans[0] == NULL)
        gtk_box_pack_start (GTK_BOX (panel->more),
                            dim_label (_("Everything the regulator found on this computer is in use.")), FALSE, FALSE, 0);
      gtk_widget_show_all (panel->more);
      g_free (panel->more_key);
      panel->more_key = g_strdup (key);
    }
  g_free (key);
  g_free (listed);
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
  if (!any)
    gtk_box_pack_start (GTK_BOX (panel->gpus), dim_label (_("No NVIDIA card answers on this computer.")), FALSE, FALSE, 0);
  gtk_widget_show_all (panel->gpus);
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
  g_clear_pointer (&panel->history, g_key_file_free);
  g_clear_pointer (&panel->status, g_key_file_free);
  g_array_free (panel->points, TRUE);
  g_free (panel->curve);
  g_free (panel->gpus_key);
  g_free (panel->more_key);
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
  panel->rows = g_hash_table_new_full (g_str_hash, g_str_equal, NULL, row_free);
  panel->values = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  panel->points = g_array_new (FALSE, FALSE, sizeof (Dot));
  panel->dragged = -1;

  panel->window = gtk_application_window_new (app);
  gtk_window_set_default_size (GTK_WINDOW (panel->window), 1040, 640);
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
                                 "drove them before. How to turn it on is under \"Other hardware\"."));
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
  panel->sensors = gtk_flow_box_new ();
  gtk_widget_set_name (panel->sensors, "sensors");
  gtk_flow_box_set_selection_mode (GTK_FLOW_BOX (panel->sensors), GTK_SELECTION_NONE);
  gtk_flow_box_set_min_children_per_line (GTK_FLOW_BOX (panel->sensors), 2);
  gtk_flow_box_set_max_children_per_line (GTK_FLOW_BOX (panel->sensors), 3);
  gtk_flow_box_set_homogeneous (GTK_FLOW_BOX (panel->sensors), TRUE);
  gtk_flow_box_set_column_spacing (GTK_FLOW_BOX (panel->sensors), 8);
  gtk_flow_box_set_row_spacing (GTK_FLOW_BOX (panel->sensors), 8);
  gtk_widget_set_valign (panel->sensors, GTK_ALIGN_START);
  g_object_set (panel->sensors, "margin", 8, NULL);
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
