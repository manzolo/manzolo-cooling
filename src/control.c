/* control.c - the answers of the regulator to the panel. */
#include "control.h"
#include "lights.h"
#include "setup.h"

#include <string.h>

gboolean
mc_config_edit (const gchar *path, const gchar *group, const gchar *const *pairs, GError **error)
{
  GKeyFile *file = g_key_file_new ();
  gchar *text = NULL;
  McConfig *config;
  gboolean ok = FALSE;
  guint i;

  if (!g_key_file_load_from_file (file, path, G_KEY_FILE_KEEP_COMMENTS, error))
    goto out;
  if (pairs == NULL || pairs[0] == NULL)
    g_key_file_remove_group (file, group, NULL);
  else
    for (i = 0; pairs[i] != NULL && pairs[i + 1] != NULL; i += 2)
      g_key_file_set_string (file, group, pairs[i], pairs[i + 1]);
  text = g_key_file_to_data (file, NULL, NULL);
  config = mc_config_parse (text, error);
  if (config == NULL)
    goto out;
  mc_config_free (config);
  ok = g_file_set_contents (path, text, -1, error);

out:
  g_free (text);
  g_key_file_free (file);
  return ok;
}

gboolean
mc_config_set (const gchar *path, const gchar *group, const gchar *key,
               const gchar *value, GError **error)
{
  const gchar *pairs[] = { key, value, NULL };

  return mc_config_edit (path, group, pairs, error);
}

static gchar *
points_text (const GArray *points)
{
  GString *text = g_string_new (NULL);
  guint i;

  for (i = 0; i < points->len; i++)
    {
      const McPoint *point = &g_array_index (points, McPoint, i);

      g_string_append_printf (text, "%s%d:%d", i > 0 ? " " : "", point->temp, point->duty);
    }
  return g_string_free (text, FALSE);
}

static void
set_double (GKeyFile *file, const gchar *group, const gchar *key, gdouble value)
{
  gchar text[G_ASCII_DTOSTR_BUF_SIZE];

  /* with a point, whatever the language of who runs the regulator */
  g_key_file_set_string (file, group, key, g_ascii_formatd (text, sizeof text, "%.1f", value));
}

/* What this machine has and the regulator cannot see yet, as far as it can
 * tell: each is a section "hint NAME" the panel knows the words for.
 * MANZOLO_COOLING_SYS is /sys, or a folder made like it. */
static void
hints (GKeyFile *file, McInventory *inventory)
{
  const gchar *sys = g_getenv ("MANZOLO_COOLING_SYS") != NULL ? g_getenv ("MANZOLO_COOLING_SYS") : "/sys";
  gchar *blocks = g_build_filename (sys, "block", NULL);
  gchar *vendor_path = g_build_filename (sys, "class", "dmi", "id", "board_vendor", NULL);
  gchar *vendor = NULL;
  GDir *folder = g_dir_open (blocks, 0, NULL);
  GString *disks = g_string_new (NULL);
  gboolean drivetemp = FALSE, board = FALSE;
  const gchar *name;
  guint i;

  for (i = 0; i < inventory->sensors->len; i++)
    {
      const gchar *id = ((McSensor *) inventory->sensors->pdata[i])->id;

      drivetemp = drivetemp || g_str_has_prefix (id, "drivetemp");
    }
  for (i = 0; i < inventory->fans->len; i++)
    {
      const gchar *id = ((McFan *) inventory->fans->pdata[i])->id;

      board = board || g_str_has_prefix (id, "nct") || g_str_has_prefix (id, "it87")
              || g_str_has_prefix (id, "f71") || g_str_has_prefix (id, "w83");
    }

  /* disks on a SATA port, which tell their temperature only to drivetemp */
  while (folder != NULL && (name = g_dir_read_name (folder)) != NULL)
    {
      gchar *path = g_build_filename (blocks, name, NULL);
      gchar *target = g_file_read_link (path, NULL);

      if (target != NULL && strstr (target, "/ata") != NULL && strstr (target, "/usb") == NULL)
        g_string_append_printf (disks, "%s%s", disks->len > 0 ? " " : "", name);
      g_free (target);
      g_free (path);
    }
  if (folder != NULL)
    g_dir_close (folder);
  if (disks->len > 0 && !drivetemp)
    g_key_file_set_string (file, "hint drivetemp", "disks", disks->str);

  /* a desktop board whose own fan chip is not shown by the kernel */
  if (!board && g_file_get_contents (vendor_path, &vendor, NULL, NULL))
    {
      g_strstrip (vendor);
      if (*vendor != '\0')
        g_key_file_set_string (file, "hint board", "vendor", vendor);
    }

  /* the modules somebody turned on from the panel, to turn them off there */
  {
    GString *on = g_string_new (NULL);

    for (i = 0; mc_setup_modules[i] != NULL; i++)
      {
        gchar *file = g_strdup_printf ("manzolo-cooling-%s.conf", mc_setup_modules[i]);
        gchar *path = g_build_filename (mc_etc (), "modules-load.d", file, NULL);

        if (g_file_test (path, G_FILE_TEST_EXISTS))
          g_string_append_printf (on, "%s%s", on->len > 0 ? " " : "", mc_setup_modules[i]);
        g_free (path);
        g_free (file);
      }
    if (on->len > 0)
      g_key_file_set_string (file, "hint modules", "on", on->str);
    g_string_free (on, TRUE);
  }

  g_free (vendor);
  g_free (vendor_path);
  g_free (blocks);
  g_string_free (disks, TRUE);
}

static gchar *change_section (McEngine *engine, const gchar *path, const gchar *group,
                              const gchar *const *pairs, gint64 now);

static const McLight *
light_of (const McConfig *config, const gchar *id)
{
  guint i;

  for (i = 0; i < config->lights->len; i++)
    if (strcmp (((McLight *) config->lights->pdata[i])->id, id) == 0)
      return config->lights->pdata[i];
  return NULL;
}

/* The lights this machine has, and what each was told from here: one that
 * nobody has told anything is as its device keeps it, which cannot be read. */
static void
lights (GKeyFile *file, const McConfig *config)
{
  GPtrArray *ports = mc_lights_scan ();
  guint i;

  for (i = 0; i < ports->len; i++)
    {
      const McLightPort *port = ports->pdata[i];
      const McLight *light = light_of (config, port->id);
      gchar *group = g_strconcat ("light ", port->id, NULL);

      g_key_file_set_string (file, group, "label", port->label);
      if (port->channel < 0)
        g_key_file_set_string (file, group, "kind", "memory");
      g_key_file_set_boolean (file, group, "set", light != NULL && light->mode >= 0);
      if (light != NULL && light->name != NULL)
        g_key_file_set_string (file, group, "name", light->name);
      if (light != NULL && light->icon != NULL)
        g_key_file_set_string (file, group, "icon", light->icon);
      if (light != NULL && light->mode >= 0)
        {
          gchar *first = g_strdup_printf ("#%02x%02x%02x", light->color[0], light->color[1], light->color[2]);
          gchar *second = g_strdup_printf ("#%02x%02x%02x", light->color2[0], light->color2[1], light->color2[2]);

          g_key_file_set_string (file, group, "mode", mc_light_modes[light->mode]);
          g_key_file_set_string (file, group, "color", first);
          g_key_file_set_string (file, group, "color2", second);
          g_key_file_set_string (file, group, "speed", mc_light_speeds[light->speed]);
          g_key_file_set_integer (file, group, "brightness", light->brightness);
          g_free (second);
          g_free (first);
        }
      g_key_file_set_integer (file, group, "leds", light != NULL ? light->leds : MC_LIGHT_LEDS);
      g_free (group);
    }
  g_ptr_array_free (ports, TRUE);
  /* the memory: said only where there is a bus it could be asked on */
  {
    gboolean bus;
    guint modules;

    mc_lights_memory_state (&bus, &modules);
    if (bus)
      {
        g_key_file_set_boolean (file, "hint memory", "on", config->memory_lights);
        g_key_file_set_integer (file, "hint memory", "modules", modules);
      }
  }
}

/* "light ID MODE [#COLOUR [#COLOUR [SPEED [BRIGHTNESS]]]]": written in the file, and
 * told to the device. */
static gchar *
light_command (McEngine *engine, const gchar *path, const gchar *id, const gchar *rest, gint64 now)
{
  GPtrArray *ports = mc_lights_scan ();
  const McLightPort *port = mc_lights_find (ports, id);
  gchar **said = g_strsplit (rest, " ", -1);
  guint count = g_strv_length (said);
  gchar *answer;

  if (port == NULL)
    answer = g_strdup ("error no such light");
  else if (count < 1 || count > 5)
    answer = g_strdup ("error light: a mode, then one or two colours, a speed and a brightness");
  else if (port->channel < 0 && strcmp (said[0], "blink") == 0)
    answer = g_strdup ("error light: the memory has no such effect");
  else
    {
      const gchar *pairs[] = { "mode", said[0], "color", count > 1 ? said[1] : "#ffffff",
                               "color2", count > 2 ? said[2] : "#000000", "speed", count > 3 ? said[3] : "medium",
                               "brightness", count > 4 ? said[4] : "100", NULL };
      gchar *group = g_strconcat ("light ", id, NULL);

      answer = change_section (engine, path, group, pairs, now);
      if (strcmp (answer, "ok") == 0)
        {
          const McLight *light = light_of (mc_engine_config (engine), id);
          GError *error = NULL;

          /* with all the lights off it is written and kept for when they come back */
          if (light != NULL && light->mode >= 0 && !mc_engine_config (engine)->lights_off
              && !mc_light_apply (port, light, &error))
            {
              g_free (answer);
              answer = g_strdup_printf ("error %s", error->message);
              g_clear_error (&error);
            }
        }
      g_free (group);
    }
  g_strfreev (said);
  g_ptr_array_free (ports, TRUE);
  return answer;
}

/* "light-name ID NAME", "light-icon ID ICON": what a person calls it and
 * the drawing beside it; the device is told nothing. */
static gchar *
light_name_command (McEngine *engine, const gchar *path, const gchar *key, const gchar *id, const gchar *name, gint64 now)
{
  GPtrArray *ports = mc_lights_scan ();
  gchar *answer;

  if (mc_lights_find (ports, id) == NULL)
    answer = g_strdup ("error no such light");
  else if (*name == '\0' || strlen (name) > 60)
    answer = g_strdup ("error name: from 1 to 60 letters");
  else
    {
      const gchar *pairs[] = { key, name, NULL };
      gchar *group = g_strconcat ("light ", id, NULL);

      answer = change_section (engine, path, group, pairs, now);
      g_free (group);
    }
  g_ptr_array_free (ports, TRUE);
  return answer;
}

/* "light-leds ID COUNT": how many lights the channel has. Written in the
 * file, and the effect it has is told again with that count: a strip that is
 * told of more lights than it has may leave some of them deaf. */
static gchar *
light_leds_command (McEngine *engine, const gchar *path, const gchar *id, const gchar *count, gint64 now)
{
  GPtrArray *ports = mc_lights_scan ();
  const McLightPort *port = mc_lights_find (ports, id);
  gchar *end = NULL;
  gint64 leds = g_ascii_strtoll (count, &end, 10);
  gchar *answer;

  if (port == NULL)
    answer = g_strdup ("error no such light");
  else if (*count == '\0' || *end != '\0' || leds < 1 || leds > 204)
    answer = g_strdup ("error leds: from 1 to 204");
  else
    {
      const gchar *pairs[] = { "leds", count, NULL };
      gchar *group = g_strconcat ("light ", id, NULL);

      answer = change_section (engine, path, group, pairs, now);
      if (strcmp (answer, "ok") == 0)
        {
          const McLight *light = light_of (mc_engine_config (engine), id);
          GError *error = NULL;

          if (light != NULL && light->mode >= 0 && !mc_engine_config (engine)->lights_off
              && !mc_light_apply (port, light, &error))
            {
              g_free (answer);
              answer = g_strdup_printf ("error %s", error->message);
              g_clear_error (&error);
            }
        }
      g_free (group);
    }
  g_ptr_array_free (ports, TRUE);
  return answer;
}

/* "move ID up|down": the place of a channel among the others, which is the
 * order of the sections in the file. The text of the two sections changes
 * place, with the comments written right above each; nothing else moves. */
static gchar *
move_command (McEngine *engine, const gchar *path, const gchar *id, gboolean up, gint64 now)
{
  gchar *text = NULL, *header = g_strdup_printf ("[channel %s]", id), *answer = NULL;
  GPtrArray *blocks = g_ptr_array_new_with_free_func (g_free);   /* of the text of each part */
  GArray *channels = g_array_new (FALSE, FALSE, sizeof (guint)); /* which parts are channels */
  GError *error = NULL;
  gchar **lines;
  GString *block = g_string_new (NULL), *held = g_string_new (NULL);
  guint i, mine = G_MAXUINT, other;
  McConfig *config;

  if (!g_file_get_contents (path, &text, NULL, &error))
    {
      answer = g_strdup_printf ("error %s", error->message);
      g_clear_error (&error);
      goto out;
    }
  lines = g_strsplit (text, "\n", -1);
  for (i = 0; lines[i] != NULL; i++)
    {
      gchar *clean = g_strstrip (g_strdup (lines[i]));

      if (lines[i + 1] == NULL && *lines[i] == '\0')
        {
          g_free (clean);
          break;     /* the end of the last line */
        }
      if (*clean == '[')
        {
          /* what came before is a part; the comments right above go with this section */
          g_ptr_array_add (blocks, g_string_free (block, FALSE));
          block = held;
          held = g_string_new (NULL);
          if (g_str_has_prefix (clean, "[channel "))
            {
              guint index = blocks->len;

              if (strcmp (clean, header) == 0)
                mine = channels->len;
              g_array_append_val (channels, index);
            }
        }
      else if (*clean == '#')
        {
          g_string_append_printf (held, "%s\n", lines[i]);
          g_free (clean);
          continue;
        }
      else if (held->len > 0)
        {
          g_string_append (block, held->str);
          g_string_truncate (held, 0);
        }
      g_string_append_printf (block, "%s\n", lines[i]);
      g_free (clean);
    }
  g_string_append (block, held->str);
  g_ptr_array_add (blocks, g_string_free (block, FALSE));
  block = NULL;
  g_strfreev (lines);

  if (mine == G_MAXUINT)
    answer = g_strdup ("error no such channel");
  else if ((up && mine == 0) || (!up && mine + 1 == channels->len))
    answer = g_strdup ("ok");     /* already there */
  else
    {
      GString *whole = g_string_new (NULL);
      gpointer kept;

      other = up ? mine - 1 : mine + 1;
      kept = blocks->pdata[g_array_index (channels, guint, mine)];
      blocks->pdata[g_array_index (channels, guint, mine)] = blocks->pdata[g_array_index (channels, guint, other)];
      blocks->pdata[g_array_index (channels, guint, other)] = kept;
      for (i = 0; i < blocks->len; i++)
        g_string_append (whole, blocks->pdata[i]);
      /* the same file with two sections exchanged: read before it is written */
      if ((config = mc_config_parse (whole->str, &error)) == NULL
          || !g_file_set_contents (path, whole->str, -1, &error))
        {
          answer = g_strdup_printf ("error %s", error->message);
          g_clear_error (&error);
          if (config != NULL)
            mc_config_free (config);
        }
      else
        {
          mc_engine_set_config (engine, config);
          mc_engine_tick (engine, now);
          answer = g_strdup ("ok");
        }
      g_string_free (whole, TRUE);
    }
out:
  if (block != NULL)
    g_string_free (block, TRUE);
  g_string_free (held, TRUE);
  g_array_free (channels, TRUE);
  g_ptr_array_free (blocks, TRUE);
  g_free (header);
  g_free (text);
  return answer;
}

static gchar *
status_text (McEngine *engine, gboolean may_write)
{
  const McConfig *config = mc_engine_config (engine);
  McInventory *inventory = mc_engine_inventory (engine);
  GKeyFile *file = g_key_file_new ();
  gchar *text;
  guint i;

  g_key_file_set_string (file, "daemon", "version", APP_VERSION);
  g_key_file_set_string (file, "daemon", "profile", mc_profile_name (config->profile));
  g_key_file_set_boolean (file, "daemon", "may-write", may_write);
  g_key_file_set_boolean (file, "daemon", "lights-off", config->lights_off);
  g_key_file_set_integer (file, "daemon", "interval", config->interval);
  g_key_file_set_integer (file, "daemon", "cpu-load", mc_engine_cpu_load (engine));

  for (i = 0; i < inventory->sensors->len; i++)
    {
      const McSensor *sensor = inventory->sensors->pdata[i];
      gchar *group = g_strconcat ("sensor ", sensor->id, NULL);
      gdouble celsius, watts;
      gint fan, load;

      g_key_file_set_string (file, group, "label", sensor->label != NULL ? sensor->label : "");
      if (sensor->device != NULL)
        g_key_file_set_string (file, group, "device", sensor->device);
      if (mc_sensor_read (sensor, &celsius))
        set_double (file, group, "celsius", celsius);
      if (mc_nvidia_details (sensor, &fan, &watts, &load))
        {
          g_key_file_set_integer (file, group, "gpu-fan", fan);
          set_double (file, group, "gpu-watts", watts);
          g_key_file_set_integer (file, group, "gpu-load", load);
        }
      g_free (group);
    }

  for (i = 0; i < config->curves->len; i++)
    {
      const McCurve *curve = config->curves->pdata[i];
      gchar *group = g_strconcat ("curve ", curve->name, NULL);
      gchar *points = points_text (curve->points);
      const GArray *history = mc_engine_history (engine, curve->name);

      g_key_file_set_string_list (file, group, "sensors", (const gchar *const *) curve->sensors,
                                  g_strv_length (curve->sensors));
      g_key_file_set_string (file, group, "points", points);
      g_key_file_set_integer (file, group, "critical", curve->critical);
      g_key_file_set_string (file, group, "load", curve->load != NULL ? curve->load : "");
      if (history != NULL && history->len > 0)
        set_double (file, group, "celsius", g_array_index (history, McSample, history->len - 1).celsius);
      g_free (points);
      g_free (group);
    }

  for (i = 0; i < config->channels->len; i++)
    {
      const McChannel *channel = config->channels->pdata[i];
      gchar *group = g_strconcat ("channel ", channel->id, NULL);
      McFan *fan = mc_inventory_fan (inventory, channel->id);
      const gchar *why = mc_engine_why (engine, channel->id);
      gint rpm;

      g_key_file_set_string (file, group, "name", channel->name);
      g_key_file_set_string (file, group, "mode", channel->manual ? "manual" : "auto");
      g_key_file_set_integer (file, group, "manual", channel->manual_duty);
      g_key_file_set_integer (file, group, "min", channel->pump ? MAX (channel->min, MC_PUMP_FLOOR) : channel->min);
      g_key_file_set_boolean (file, group, "pump", channel->pump);
      g_key_file_set_string_list (file, group, "curves", (const gchar *const *) channel->curves,
                                  g_strv_length (channel->curves));
      g_key_file_set_boolean (file, group, "present", fan != NULL);
      g_key_file_set_integer (file, group, "duty", mc_engine_duty (engine, channel->id));
      if (fan != NULL && mc_fan_rpm (fan, &rpm))
        g_key_file_set_integer (file, group, "rpm", rpm);
      g_key_file_set_string (file, group, "why", why != NULL ? why : "");
      g_key_file_set_boolean (file, group, "calibrating", mc_engine_calibrating (engine, channel->id));
      g_free (group);
    }

  /* what could be driven and is not in the configuration */
  for (i = 0; i < inventory->fans->len; i++)
    {
      const McFan *fan = inventory->fans->pdata[i];
      gchar *group;
      gint value, enable = mc_fan_enable (fan);
      guint j;
      gboolean ours = FALSE;

      for (j = 0; !ours && j < config->channels->len; j++)
        ours = strcmp (((McChannel *) config->channels->pdata[j])->id, fan->id) == 0;
      if (ours)
        continue;
      group = g_strconcat ("fan ", fan->id, NULL);
      g_key_file_set_string (file, group, "label", fan->label != NULL ? fan->label : "");
      if (mc_fan_get (fan, &value))
        g_key_file_set_integer (file, group, "duty", value);
      if (mc_fan_rpm (fan, &value))
        g_key_file_set_integer (file, group, "rpm", value);
      g_key_file_set_boolean (file, group, "firmware", enable >= 0 && enable != 1);
      g_free (group);
    }

  hints (file, inventory);
  lights (file, config);
  text = g_key_file_to_data (file, NULL, NULL);
  g_key_file_free (file);
  return text;
}

static gchar *
history_text (McEngine *engine, gint64 now)
{
  const McConfig *config = mc_engine_config (engine);
  GKeyFile *file = g_key_file_new ();
  gchar *text;
  guint i, j;

  for (i = 0; i < config->curves->len; i++)
    {
      const McCurve *curve = config->curves->pdata[i];
      const GArray *history = mc_engine_history (engine, curve->name);
      GString *samples = g_string_new (NULL);
      gchar *group = g_strconcat ("curve ", curve->name, NULL);

      /* seconds ago:degrees, the oldest first */
      for (j = 0; history != NULL && j < history->len; j++)
        {
          const McSample *sample = &g_array_index (history, McSample, j);
          gchar number[G_ASCII_DTOSTR_BUF_SIZE];

          g_string_append_printf (samples, "%s%" G_GINT64_FORMAT ":%s", j > 0 ? " " : "", now - sample->at,
                                  g_ascii_formatd (number, sizeof number, "%.1f", sample->celsius));
        }
      g_key_file_set_string (file, group, "samples", samples->str);
      g_string_free (samples, TRUE);
      g_free (group);
    }
  text = g_key_file_to_data (file, NULL, NULL);
  g_key_file_free (file);
  return text;
}

/* A whole section of the file changed or taken away, and the regulator on
 * what the file says now. */
static gchar *
change_section (McEngine *engine, const gchar *path, const gchar *group, const gchar *const *pairs, gint64 now)
{
  GError *error = NULL;
  McConfig *config;
  gchar *answer;

  if (!mc_config_edit (path, group, pairs, &error) || (config = mc_config_load (path, &error)) == NULL)
    {
      answer = g_strdup_printf ("error %s", error->message);
      g_clear_error (&error);
      return answer;
    }
  mc_engine_set_config (engine, config);
  mc_engine_tick (engine, now);
  return g_strdup ("ok");
}

static const McChannel *
channel_of (McEngine *engine, const gchar *id)
{
  const McConfig *config = mc_engine_config (engine);
  guint i;

  for (i = 0; i < config->channels->len; i++)
    {
      const McChannel *channel = config->channels->pdata[i];

      if (strcmp (channel->id, id) == 0)
        return channel;
    }
  return NULL;
}

/* Writes the change, reads the file again and acts on it at once. */
static gchar *
change (McEngine *engine, const gchar *path, const gchar *group, const gchar *key,
        const gchar *value, gint64 now)
{
  GError *error = NULL;
  McConfig *config;
  gchar *answer;

  if (!g_file_test (path, G_FILE_TEST_EXISTS))
    {
      /* the regulator was running on what it made up: that becomes the file */
      gchar *text = mc_config_default_text (mc_engine_inventory (engine));
      gchar *profile = g_strdup_printf ("profile=%s", mc_profile_name (mc_engine_config (engine)->profile));
      GString *whole = g_string_new (text);

      g_string_replace (whole, "profile=balanced", profile, 1);
      g_file_set_contents (path, whole->str, -1, NULL);
      g_string_free (whole, TRUE);
      g_free (profile);
      g_free (text);
    }
  if (!mc_config_set (path, group, key, value, &error)
      || (config = mc_config_load (path, &error)) == NULL)
    {
      answer = g_strdup_printf ("error %s", error->message);
      g_clear_error (&error);
      return answer;
    }
  mc_engine_set_config (engine, config);
  mc_engine_tick (engine, now);
  return g_strdup ("ok");
}

void
mc_control_after_tick (McEngine *engine, const gchar *config_path, gint64 now)
{
  const gchar *id;
  gint min;

  while (mc_engine_calibrated (engine, &id, &min))
    if (min >= 0)
      {
        gchar *group = g_strconcat ("channel ", id, NULL);
        gchar *value = g_strdup_printf ("%d", min);
        gchar *answer = change (engine, config_path, group, "min", value, now);

        if (strcmp (answer, "ok") != 0)
          mc_log ("%s: the minimum that was found could not be written: %s", id, answer);
        g_free (answer);
        g_free (value);
        g_free (group);
      }
}

gchar *
mc_command (McEngine *engine, const gchar *config_path, const gchar *line,
            gboolean may_write, gint64 now)
{
  gchar *clean = g_strstrip (g_strdup (line));
  gchar **words = g_strsplit (clean, " ", 3);
  guint count = g_strv_length (words);
  gchar *answer = NULL;

  mc_lights_memory (mc_engine_config (engine)->memory_lights);
  if (count == 1 && strcmp (words[0], "status") == 0)
    answer = status_text (engine, may_write);
  else if (count == 1 && strcmp (words[0], "history") == 0)
    answer = history_text (engine, now);
  else if (count == 0 || (strcmp (words[0], "profile") != 0 && strcmp (words[0], "mode") != 0
                          && strcmp (words[0], "manual") != 0 && strcmp (words[0], "name") != 0
                          && strcmp (words[0], "points") != 0 && strcmp (words[0], "identify") != 0
                          && strcmp (words[0], "calibrate") != 0 && strcmp (words[0], "pump") != 0
                          && strcmp (words[0], "adopt") != 0 && strcmp (words[0], "drop") != 0
                          && strcmp (words[0], "light") != 0 && strcmp (words[0], "light-name") != 0
                          && strcmp (words[0], "light-icon") != 0 && strcmp (words[0], "light-leds") != 0
                          && strcmp (words[0], "memory-lights") != 0 && strcmp (words[0], "lights") != 0
                          && strcmp (words[0], "move") != 0))
    answer = g_strdup ("error not a command");
  else if (!may_write)
    answer = g_strdup ("error you may look, not change: only root and who is in the group sudo can");
  else if (strcmp (words[0], "profile") == 0)
    {
      McProfile profile;

      if (count != 2 || !mc_profile_parse (words[1], &profile))
        answer = g_strdup ("error profile: quiet, balanced, performance or full");
      else
        answer = change (engine, config_path, "daemon", "profile", words[1], now);
    }
  else if (strcmp (words[0], "points") == 0)
    {
      if (count != 3 || mc_config_curve (mc_engine_config (engine), words[1]) == NULL)
        answer = g_strdup ("error no such curve");
      else
        {
          gchar *group = g_strconcat ("curve ", words[1], NULL);

          answer = change (engine, config_path, group, "points", g_strstrip (words[2]), now);
          g_free (group);
        }
    }
  else if (count == 2 && strcmp (words[0], "identify") == 0)
    {
      if (mc_engine_identify (engine, words[1], now, 10))
        {
          mc_engine_tick (engine, now);
          answer = g_strdup ("ok");
        }
      else
        answer = g_strdup ("error no such channel");
    }
  else if (count == 2 && strcmp (words[0], "calibrate") == 0)
    {
      if (mc_engine_calibrate (engine, words[1], now))
        {
          mc_engine_tick (engine, now);
          answer = g_strdup ("ok");
        }
      else
        answer = g_strdup ("error not for a pump, nor for a fan that does not tell how fast it turns");
    }
  else if (count == 3 && strcmp (words[0], "light-name") == 0)
    answer = light_name_command (engine, config_path, "name", words[1], g_strstrip (words[2]), now);
  else if (count == 3 && strcmp (words[0], "light-icon") == 0)
    answer = light_name_command (engine, config_path, "icon", words[1], g_strstrip (words[2]), now);
  else if (strcmp (words[0], "move") == 0)
    {
      if (count != 3 || (strcmp (g_strstrip (words[2]), "up") != 0 && strcmp (words[2], "down") != 0))
        answer = g_strdup ("error move: a channel, then up or down");
      else
        answer = move_command (engine, config_path, words[1], strcmp (words[2], "up") == 0, now);
    }
  else if (count == 2 && strcmp (words[0], "lights") == 0
           && (strcmp (words[1], "on") == 0 || strcmp (words[1], "off") == 0))
    {
      /* all dark at once, or all as they were given */
      const gchar *pairs[] = { "lights-off", strcmp (words[1], "off") == 0 ? "true" : "false", NULL };

      answer = change_section (engine, config_path, "daemon", pairs, now);
      if (strcmp (answer, "ok") == 0)
        mc_lights_apply_all (mc_engine_config (engine));
    }
  else if (count == 2 && strcmp (words[0], "memory-lights") == 0
           && (strcmp (words[1], "on") == 0 || strcmp (words[1], "off") == 0))
    {
      /* looking for them or not; a colour is told only when one is chosen */
      const gchar *pairs[] = { "memory-lights", strcmp (words[1], "on") == 0 ? "true" : "false", NULL };

      answer = change_section (engine, config_path, "daemon", pairs, now);
      mc_lights_memory (mc_engine_config (engine)->memory_lights);
    }
  else if (count == 3 && strcmp (words[0], "light-leds") == 0)
    answer = light_leds_command (engine, config_path, words[1], g_strstrip (words[2]), now);
  else if (count == 3 && strcmp (words[0], "light") == 0)
    answer = light_command (engine, config_path, words[1], g_strstrip (words[2]), now);
  else if (count == 2 && strcmp (words[0], "adopt") == 0)
    {
      const McConfig *config = mc_engine_config (engine);
      McFan *fan = mc_inventory_fan (mc_engine_inventory (engine), words[1]);

      if (fan == NULL || channel_of (engine, words[1]) != NULL)
        answer = g_strdup ("error no such fan, or it is driven already");
      else if (config->curves->len == 0)
        answer = g_strdup ("error there is no curve for it to follow");
      else
        {
          /* as in the draft: where a pump can live, until somebody says what it is */
          const gchar *pairs[] = { "name", fan->label != NULL ? fan->label : fan->id, "mode", "auto",
                                   "curves", ((McCurve *) config->curves->pdata[0])->name,
                                   "min", G_STRINGIFY (MC_PUMP_FLOOR), "pump", "false", NULL };
          gchar *group = g_strconcat ("channel ", words[1], NULL);

          answer = change_section (engine, config_path, group, pairs, now);
          g_free (group);
        }
    }
  else if (count == 2 && strcmp (words[0], "drop") == 0)
    {
      if (channel_of (engine, words[1]) == NULL)
        answer = g_strdup ("error no such channel");
      else
        {
          gchar *group = g_strconcat ("channel ", words[1], NULL);

          answer = change_section (engine, config_path, group, NULL, now);
          g_free (group);
        }
    }
  else if (count != 3 || channel_of (engine, words[1]) == NULL)
    answer = g_strdup ("error no such channel");
  else
    {
      gchar *group = g_strconcat ("channel ", words[1], NULL);

      g_strstrip (words[2]);
      if (strcmp (words[0], "mode") == 0)
        {
          if (strcmp (words[2], "auto") != 0 && strcmp (words[2], "manual") != 0)
            answer = g_strdup ("error mode: auto or manual");
          else
            answer = change (engine, config_path, group, "mode", words[2], now);
        }
      else if (strcmp (words[0], "manual") == 0)
        answer = change (engine, config_path, group, "manual", words[2], now);
      else if (strcmp (words[0], "pump") == 0)
        {
          if (strcmp (words[2], "true") != 0 && strcmp (words[2], "false") != 0)
            answer = g_strdup ("error pump: true or false");
          else
            answer = change (engine, config_path, group, "pump", words[2], now);
        }
      else if (*words[2] == '\0' || strlen (words[2]) > 60)
        answer = g_strdup ("error name: from 1 to 60 letters");
      else
        answer = change (engine, config_path, group, "name", words[2], now);
      g_free (group);
    }

  g_strfreev (words);
  g_free (clean);
  return answer;
}
