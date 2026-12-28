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
  GtkWidget *row, *name, *detail, *rpm, *level, *percent, *toggle, *scale;
  guint      send_source;   /* the speed by hand, told when the hand stops */
  gint64     touched;       /* when the person last moved something here */
} Row;

struct _Panel
{
  GtkWidget *window, *header, *outer, *stack, *profile, *fans, *sensors, *chart;
  GtkWidget *message, *message_bar, *offline, *read_only, *gpus;
  McClient  *client;
  GHashTable *rows;      /* channel id -> Row */
  GHashTable *values;    /* sensor id -> the label with its temperature */
  gchar     *rows_key, *values_key, *gpus_key;
  GKeyFile  *history;
  gboolean   updating;   /* the window is being filled: not the person's doing */
  gboolean   may_write;
  guint      timer, ticks;
};

static const gchar *const profile_ids[] = { "quiet", "balanced", "performance", "full" };
static const gchar *const profile_names[] = { N_("Quiet"), N_("Balanced"), N_("Performance"), N_("Full speed") };

static void refresh (Panel *panel);

/* ---- telling the regulator ---- */

static void
say (Panel *panel, const gchar *text)
{
  gtk_label_set_text (GTK_LABEL (panel->message), text != NULL ? text : "");
  gtk_revealer_set_reveal_child (GTK_REVEALER (panel->message_bar), text != NULL);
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

static GtkWidget *
dim_label (const gchar *text)
{
  GtkWidget *label = gtk_label_new (text);

  gtk_style_context_add_class (gtk_widget_get_style_context (label), "dim-label");
  gtk_label_set_xalign (GTK_LABEL (label), 0);
  return label;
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
  gchar **groups = groups_of (status, "channel ");
  gchar *key = g_strjoinv ("|", groups);
  guint i;

  if (g_strcmp0 (key, panel->rows_key) != 0)
    {
      /* other channels than before: the list is made again */
      g_hash_table_remove_all (panel->rows);
      empty (panel->fans);
      for (i = 0; groups[i] != NULL; i++)
        {
          Row *row = row_new (panel, groups[i] + strlen ("channel "));

          g_hash_table_insert (panel->rows, row->id, row);
          gtk_container_add (GTK_CONTAINER (panel->fans), row->row);
        }
      g_free (panel->rows_key);
      panel->rows_key = g_strdup (key);
    }
  for (i = 0; groups[i] != NULL; i++)
    row_fill (g_hash_table_lookup (panel->rows, groups[i] + strlen ("channel ")), status, groups[i]);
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

static void
fill_sensors (Panel *panel, GKeyFile *status)
{
  gchar **groups = groups_of (status, "sensor ");
  gchar *key = g_strjoinv ("|", groups);
  guint i;

  if (g_strcmp0 (key, panel->values_key) != 0)
    {
      g_hash_table_remove_all (panel->values);
      empty (panel->sensors);
      for (i = 0; groups[i] != NULL; i++)
        {
          const gchar *id = groups[i] + strlen ("sensor ");
          gchar *label = g_key_file_get_string (status, groups[i], "label", NULL);
          GtkWidget *box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 12);
          GtkWidget *name = gtk_label_new (label != NULL && *label != '\0' ? label : id);
          GtkWidget *where = dim_label (label != NULL && *label != '\0' ? id : "");
          GtkWidget *value = gtk_label_new (NULL);

          gtk_container_set_border_width (GTK_CONTAINER (box), 6);
          gtk_label_set_xalign (GTK_LABEL (name), 0);
          gtk_widget_set_size_request (name, 220, -1);
          gtk_box_pack_start (GTK_BOX (box), name, FALSE, FALSE, 0);
          gtk_box_pack_start (GTK_BOX (box), where, TRUE, TRUE, 0);
          gtk_box_pack_end (GTK_BOX (box), value, FALSE, FALSE, 0);
          gtk_container_add (GTK_CONTAINER (panel->sensors), box);
          g_hash_table_insert (panel->values, g_strdup (id), value);
          g_free (label);
        }
      gtk_widget_show_all (panel->sensors);
      g_free (panel->values_key);
      panel->values_key = g_strdup (key);
    }
  for (i = 0; groups[i] != NULL; i++)
    {
      gchar *text = degrees (status, groups[i]);

      gtk_label_set_text (g_hash_table_lookup (panel->values, groups[i] + strlen ("sensor ")), text);
      g_free (text);
    }
  g_free (key);
  g_strfreev (groups);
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
      gtk_box_pack_start (GTK_BOX (panel->gpus), title, FALSE, FALSE, 0);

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
  gtk_stack_set_visible_child_name (GTK_STACK (panel->outer), "content");
  version = g_key_file_get_string (status, "daemon", "version", NULL);
  text = g_strdup_printf (_("regulator %s"), version != NULL ? version : "?");
  gtk_header_bar_set_subtitle (GTK_HEADER_BAR (panel->header), text);
  g_free (text);
  g_free (version);

  profile = g_key_file_get_string (status, "daemon", "profile", NULL);
  gtk_combo_box_set_active_id (GTK_COMBO_BOX (panel->profile), profile);
  g_free (profile);
  gtk_widget_set_sensitive (panel->profile, panel->may_write);
  gtk_widget_set_visible (panel->read_only, !panel->may_write);

  fill_fans (panel, status);
  fill_sensors (panel, status);
  fill_gpus (panel, status);
  panel->updating = FALSE;
  g_key_file_free (status);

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
  g_hash_table_destroy (panel->rows);
  g_hash_table_destroy (panel->values);
  g_clear_pointer (&panel->history, g_key_file_free);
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

  panel->window = gtk_application_window_new (app);
  gtk_window_set_default_size (GTK_WINDOW (panel->window), 940, 560);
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
  gtk_widget_set_tooltip_text (panel->profile, _("How eager the automatic fans are. It stays after a restart."));
  for (i = 0; i < G_N_ELEMENTS (profile_ids); i++)
    gtk_combo_box_text_append (GTK_COMBO_BOX_TEXT (panel->profile), profile_ids[i], _(profile_names[i]));
  g_signal_connect (panel->profile, "changed", G_CALLBACK (on_profile), panel);
  gtk_header_bar_pack_end (GTK_HEADER_BAR (panel->header), panel->profile);
  gtk_header_bar_pack_end (GTK_HEADER_BAR (panel->header), gtk_label_new (_("Profile")));

  /* fans and pump */
  page = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  panel->read_only = dim_label (_("You can look but not change: only root and who is in the group sudo can."));
  gtk_widget_set_margin_start (panel->read_only, 12);
  gtk_widget_set_margin_top (panel->read_only, 8);
  gtk_widget_set_no_show_all (panel->read_only, TRUE);
  gtk_box_pack_start (GTK_BOX (page), panel->read_only, FALSE, FALSE, 0);
  panel->fans = gtk_list_box_new ();
  gtk_widget_set_name (panel->fans, "fans");
  gtk_list_box_set_selection_mode (GTK_LIST_BOX (panel->fans), GTK_SELECTION_NONE);
  gtk_box_pack_start (GTK_BOX (page), scrolled (panel->fans), TRUE, TRUE, 0);
  label = dim_label (_("Automatic: the speed follows the temperatures, a little ahead or behind with the profile. "
                       "By hand: the speed you choose, never below the minimum of the fan; "
                       "at a critical temperature it goes to full speed all the same."));
  gtk_label_set_line_wrap (GTK_LABEL (label), TRUE);
  g_object_set (label, "margin", 12, NULL);
  gtk_box_pack_start (GTK_BOX (page), label, FALSE, FALSE, 0);
  gtk_stack_add_titled (GTK_STACK (panel->stack), page, "fans", _("Fans and pump"));

  /* temperatures */
  page = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  panel->chart = gtk_drawing_area_new ();
  gtk_widget_set_size_request (panel->chart, -1, 190);
  g_signal_connect (panel->chart, "draw", G_CALLBACK (on_draw_chart), panel);
  gtk_box_pack_start (GTK_BOX (page), panel->chart, FALSE, FALSE, 0);
  panel->sensors = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_name (panel->sensors, "sensors");
  g_object_set (panel->sensors, "margin", 8, NULL);
  gtk_box_pack_start (GTK_BOX (page), scrolled (panel->sensors), TRUE, TRUE, 0);
  gtk_stack_add_titled (GTK_STACK (panel->stack), page, "temperatures", _("Temperatures"));

  /* the cards */
  panel->gpus = gtk_box_new (GTK_ORIENTATION_VERTICAL, 10);
  gtk_widget_set_name (panel->gpus, "gpus");
  g_object_set (panel->gpus, "margin", 18, NULL);
  gtk_stack_add_titled (GTK_STACK (panel->stack), panel->gpus, "nvidia", "NVIDIA");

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
