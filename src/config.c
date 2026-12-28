/* config.c - reading the configuration, and refusing one that is wrong
 * before a fan is touched. */
#include "config.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MC_CONFIG_ERROR g_quark_from_static_string ("manzolo-cooling-config")

/* ---- points ---- */

GArray *
mc_points_parse (const gchar *text, GError **error)
{
  GArray *points = g_array_new (FALSE, FALSE, sizeof (McPoint));
  gchar **words = g_strsplit_set (text != NULL ? text : "", " \t,", -1);
  guint i;

  for (i = 0; words[i] != NULL; i++)
    {
      McPoint point;
      gchar *end = NULL;
      glong temp, duty;

      if (*words[i] == '\0')
        continue;
      temp = strtol (words[i], &end, 10);
      if (end == words[i] || *end != ':')
        goto wrong;
      {
        const gchar *second = end + 1;

        duty = strtol (second, &end, 10);
        if (end == second || *end != '\0')
          goto wrong;
      }
      if (temp < -20 || temp > 130 || duty < 0 || duty > 100)
        goto wrong;
      if (points->len > 0)
        {
          McPoint *last = &g_array_index (points, McPoint, points->len - 1);

          /* hotter must not mean slower */
          if (temp <= last->temp || duty < last->duty)
            goto wrong;
        }
      point.temp = (gint) temp;
      point.duty = (gint) duty;
      g_array_append_val (points, point);
      continue;

    wrong:
      g_set_error (error, MC_CONFIG_ERROR, 1,
                   "points \"%s\": \"%s\" is not temperature:percent, going up", text, words[i]);
      g_strfreev (words);
      g_array_free (points, TRUE);
      return NULL;
    }
  g_strfreev (words);
  if (points->len == 0)
    {
      g_set_error (error, MC_CONFIG_ERROR, 1, "points \"%s\": none", text != NULL ? text : "");
      g_array_free (points, TRUE);
      return NULL;
    }
  return points;
}

gint
mc_points_duty (const GArray *points, gdouble celsius)
{
  guint i;

  for (i = 0; i < points->len; i++)
    {
      const McPoint *point = &g_array_index (points, McPoint, i);

      if (celsius <= point->temp)
        {
          const McPoint *before;

          if (i == 0)
            return point->duty;
          before = &g_array_index (points, McPoint, i - 1);
          return (gint) floor (before->duty
                               + (celsius - before->temp) * (point->duty - before->duty)
                                 / (point->temp - before->temp)
                               + 0.5);
        }
    }
  return g_array_index (points, McPoint, points->len - 1).duty;
}

/* ---- profiles ---- */

static const gchar *const profile_names[] = { "quiet", "balanced", "performance", "full" };

const gchar *
mc_profile_name (McProfile profile)
{
  return profile_names[CLAMP ((gint) profile, 0, 3)];
}

gboolean
mc_profile_parse (const gchar *name, McProfile *profile)
{
  guint i;

  for (i = 0; name != NULL && i < G_N_ELEMENTS (profile_names); i++)
    if (strcmp (name, profile_names[i]) == 0)
      {
        *profile = (McProfile) i;
        return TRUE;
      }
  return FALSE;
}

gint
mc_profile_shift (McProfile profile)
{
  switch (profile)
    {
    case MC_PROFILE_QUIET:
      return 5;
    case MC_PROFILE_PERFORMANCE:
      return -10;
    default:
      return 0;
    }
}

/* ---- the file ---- */

static void
curve_free (gpointer data)
{
  McCurve *curve = data;

  g_free (curve->name);
  g_free (curve->load);
  g_strfreev (curve->sensors);
  if (curve->points != NULL)
    g_array_free (curve->points, TRUE);
  g_free (curve);
}

static void
channel_free (gpointer data)
{
  McChannel *channel = data;

  g_free (channel->id);
  g_free (channel->name);
  g_strfreev (channel->curves);
  g_free (channel);
}

void
mc_config_free (McConfig *config)
{
  if (config == NULL)
    return;
  g_ptr_array_free (config->curves, TRUE);
  g_ptr_array_free (config->channels, TRUE);
  if (config->lights != NULL)
    g_ptr_array_free (config->lights, TRUE);
  g_free (config);
}

McCurve *
mc_config_curve (const McConfig *config, const gchar *name)
{
  guint i;

  for (i = 0; i < config->curves->len; i++)
    {
      McCurve *curve = config->curves->pdata[i];

      if (strcmp (curve->name, name) == 0)
        return curve;
    }
  return NULL;
}

/* A number that must be there in [low, high]; `fallback` when the key is
 * not written. FALSE and an error when it is written wrong. */
static gboolean
get_number (GKeyFile *file, const gchar *group, const gchar *key,
            gint fallback, gint low, gint high, gint *value, GError **error)
{
  GError *problem = NULL;
  gint number;

  *value = fallback;
  if (!g_key_file_has_key (file, group, key, NULL))
    return TRUE;
  number = g_key_file_get_integer (file, group, key, &problem);
  if (problem != NULL || number < low || number > high)
    {
      g_clear_error (&problem);
      g_set_error (error, MC_CONFIG_ERROR, 2, "[%s] %s: a number from %d to %d is needed",
                   group, key, low, high);
      return FALSE;
    }
  *value = number;
  return TRUE;
}

/* A list separated by ';', without the empty ones; never NULL. */
static gchar **
get_list (GKeyFile *file, const gchar *group, const gchar *key)
{
  gchar *text = g_key_file_get_string (file, group, key, NULL);
  gchar **parts = g_strsplit (text != NULL ? text : "", ";", -1);
  GPtrArray *list = g_ptr_array_new ();
  guint i;

  for (i = 0; parts[i] != NULL; i++)
    {
      g_strstrip (parts[i]);
      if (*parts[i] != '\0')
        g_ptr_array_add (list, g_strdup (parts[i]));
    }
  g_ptr_array_add (list, NULL);
  g_strfreev (parts);
  g_free (text);
  return (gchar **) g_ptr_array_free (list, FALSE);
}

static gboolean
known_keys (GKeyFile *file, const gchar *group, const gchar *const *known, GError **error)
{
  gchar **keys = g_key_file_get_keys (file, group, NULL, NULL);
  gboolean ok = TRUE;
  guint i;

  for (i = 0; ok && keys != NULL && keys[i] != NULL; i++)
    if (!g_strv_contains (known, keys[i]))
      {
        /* a key written wrong would otherwise be a default nobody chose */
        g_set_error (error, MC_CONFIG_ERROR, 3, "[%s] %s: not a key of this section", group, keys[i]);
        ok = FALSE;
      }
  g_strfreev (keys);
  return ok;
}

const gchar *const mc_light_modes[] = { "off", "fixed", "rainbow", "shift", "pulse", "wave", "visor", "marquee",
                                        "blink", "sequential", NULL };
const gchar *const mc_light_speeds[] = { "fast", "medium", "slow", NULL };
const gchar *const mc_light_icons[] = { "light", "fan", "strip", "pump", "memory", "board", "gpu", "cpu", NULL };

gboolean
mc_colour_parse (const gchar *text, guint8 colour[3])
{
  guint i;

  if (text == NULL || strlen (text) != 7 || text[0] != '#')
    return FALSE;
  for (i = 1; i < 7; i++)
    if (!g_ascii_isxdigit (text[i]))
      return FALSE;
  for (i = 0; i < 3; i++)
    colour[i] = g_ascii_xdigit_value (text[1 + i * 2]) * 16 + g_ascii_xdigit_value (text[2 + i * 2]);
  return TRUE;
}

static void
light_free (gpointer data)
{
  McLight *light = data;

  g_free (light->id);
  g_free (light->name);
  g_free (light->icon);
  g_free (light);
}

/* The place of `word` among `words`, -1 when it is not one of them. */
static gint
one_of (const gchar *const *words, const gchar *word)
{
  guint i;

  for (i = 0; word != NULL && words[i] != NULL; i++)
    if (strcmp (words[i], word) == 0)
      return i;
  return -1;
}

McConfig *
mc_config_parse (const gchar *text, GError **error)
{
  static const gchar *const light_keys[] = { "name", "icon", "mode", "color", "color2", "speed", "leds", "brightness", NULL };
  static const gchar *const daemon_keys[] = { "profile", "interval", "failsafe", "down-deadband", "down-delay", "load-ahead", "memory-lights", "lights-off", NULL };
  static const gchar *const curve_keys[] = { "sensors", "points", "critical", "load", NULL };
  static const gchar *const channel_keys[] = { "name", "mode", "manual", "curves", "min", "pump", NULL };
  McConfig *config = g_new0 (McConfig, 1);
  GKeyFile *file = g_key_file_new ();
  gchar **groups = NULL;
  guint i, j;

  config->profile = MC_PROFILE_BALANCED;
  config->interval = 5;
  config->failsafe = 60;
  config->down_deadband = 5;
  config->down_delay = 30;
  config->load_ahead = 8;
  config->curves = g_ptr_array_new_with_free_func (curve_free);
  config->channels = g_ptr_array_new_with_free_func (channel_free);
  config->lights = g_ptr_array_new_with_free_func (light_free);

  if (!g_key_file_load_from_data (file, text, -1, G_KEY_FILE_NONE, error))
    goto wrong;
  /* the key file would make one section of two with the same name, and the
   * second would quietly win */
  {
    gchar **lines = g_strsplit (text, "\n", -1);
    GHashTable *seen = g_hash_table_new (g_str_hash, g_str_equal);
    gboolean twice = FALSE;

    for (i = 0; !twice && lines[i] != NULL; i++)
      {
        g_strstrip (lines[i]);
        if (*lines[i] == '[' && !g_hash_table_add (seen, lines[i]))
          {
            g_set_error (error, MC_CONFIG_ERROR, 9, "%s: written twice", lines[i]);
            twice = TRUE;
          }
      }
    g_hash_table_destroy (seen);
    g_strfreev (lines);
    if (twice)
      goto wrong;
  }
  groups = g_key_file_get_groups (file, NULL);

  for (i = 0; groups[i] != NULL; i++)
    {
      const gchar *group = groups[i];

      if (strcmp (group, "daemon") == 0)
        {
          config->memory_lights = g_key_file_get_boolean (file, group, "memory-lights", NULL);
          config->lights_off = g_key_file_get_boolean (file, group, "lights-off", NULL);
          gchar *profile = g_key_file_get_string (file, group, "profile", NULL);

          if (profile != NULL && !mc_profile_parse (g_strstrip (profile), &config->profile))
            {
              g_set_error (error, MC_CONFIG_ERROR, 10,
                           "[daemon] profile: quiet, balanced, performance or full, not \"%s\"", profile);
              g_free (profile);
              goto wrong;
            }
          g_free (profile);
          if (!known_keys (file, group, daemon_keys, error)
              || !get_number (file, group, "interval", 5, 1, 60, &config->interval, error)
              || !get_number (file, group, "failsafe", 60, 30, 100, &config->failsafe, error)
              || !get_number (file, group, "down-deadband", 5, 0, 50, &config->down_deadband, error)
              || !get_number (file, group, "down-delay", 30, 0, 600, &config->down_delay, error)
              || !get_number (file, group, "load-ahead", 8, 0, 30, &config->load_ahead, error))
            goto wrong;
        }
      else if (g_str_has_prefix (group, "light "))
        {
          McLight *light = g_new0 (McLight, 1);
          gchar *mode = g_key_file_get_string (file, group, "mode", NULL);
          gchar *speed = g_key_file_get_string (file, group, "speed", NULL);
          gchar *color = g_key_file_get_string (file, group, "color", NULL);
          gchar *color2 = g_key_file_get_string (file, group, "color2", NULL);
          gboolean right;

          light->id = g_strstrip (g_strdup (group + strlen ("light ")));
          g_ptr_array_add (config->lights, light);
          light->name = g_key_file_get_string (file, group, "name", NULL);
          light->mode = mode != NULL ? one_of (mc_light_modes, g_strstrip (mode)) : -1;
          light->speed = one_of (mc_light_speeds, speed != NULL ? g_strstrip (speed) : "medium");
          light->icon = g_key_file_get_string (file, group, "icon", NULL);
          right = known_keys (file, group, light_keys, error);
          if (right && light->icon != NULL && one_of (mc_light_icons, g_strstrip (light->icon)) < 0)
            {
              g_set_error (error, MC_CONFIG_ERROR, 13, "[%s] icon: light, fan, strip, pump, memory, board, gpu or cpu", group);
              right = FALSE;
            }
          if (right && ((mode != NULL && light->mode < 0) || light->speed < 0))
            {
              g_set_error (error, MC_CONFIG_ERROR, 11, "[%s]: mode is off, fixed, rainbow, shift, pulse, wave, visor, "
                           "marquee, blink or sequential; speed is fast, medium or slow", group);
              right = FALSE;
            }
          if (right && ((color != NULL && !mc_colour_parse (g_strstrip (color), light->color))
                        || (color2 != NULL && !mc_colour_parse (g_strstrip (color2), light->color2))))
            {
              g_set_error (error, MC_CONFIG_ERROR, 12, "[%s]: a colour is written #rrggbb", group);
              right = FALSE;
            }
          if (right && color == NULL)
            memset (light->color, 0xff, 3);
          right = right && get_number (file, group, "leds", MC_LIGHT_LEDS, 1, 204, &light->leds, error)
                  && get_number (file, group, "brightness", 100, 0, 100, &light->brightness, error);
          g_free (mode);
          g_free (speed);
          g_free (color);
          g_free (color2);
          if (!right)
            goto wrong;
        }
      else if (g_str_has_prefix (group, "curve "))
        {
          McCurve *curve = g_new0 (McCurve, 1);
          gchar *points;

          curve->name = g_strstrip (g_strdup (group + strlen ("curve ")));
          g_ptr_array_add (config->curves, curve);
          if (!known_keys (file, group, curve_keys, error))
            goto wrong;
          curve->sensors = get_list (file, group, "sensors");
          if (curve->sensors[0] == NULL)
            {
              g_set_error (error, MC_CONFIG_ERROR, 4, "[%s] sensors: at least one is needed", group);
              goto wrong;
            }
          points = g_key_file_get_string (file, group, "points", NULL);
          curve->points = mc_points_parse (points, error);
          g_free (points);
          if (curve->points == NULL)
            {
              g_prefix_error (error, "[%s] ", group);
              goto wrong;
            }
          if (!get_number (file, group, "critical", 0, 0, 130, &curve->critical, error))
            goto wrong;
          curve->load = g_key_file_get_string (file, group, "load", NULL);
          if (curve->load != NULL && *g_strstrip (curve->load) == '\0')
            g_clear_pointer (&curve->load, g_free);
          if (curve->load != NULL && strcmp (curve->load, "cpu") != 0 && strcmp (curve->load, "gpu") != 0)
            {
              g_set_error (error, MC_CONFIG_ERROR, 11, "[%s] load: cpu or gpu, not \"%s\"", group, curve->load);
              goto wrong;
            }
        }
      else if (g_str_has_prefix (group, "channel "))
        {
          McChannel *channel = g_new0 (McChannel, 1);
          gchar *mode;

          channel->id = g_strstrip (g_strdup (group + strlen ("channel ")));
          g_ptr_array_add (config->channels, channel);
          if (!known_keys (file, group, channel_keys, error))
            goto wrong;
          channel->name = g_key_file_get_string (file, group, "name", NULL);
          if (channel->name == NULL || *g_strstrip (channel->name) == '\0')
            {
              g_free (channel->name);
              channel->name = g_strdup (channel->id);
            }
          mode = g_key_file_get_string (file, group, "mode", NULL);
          if (mode != NULL)
            g_strstrip (mode);
          if (mode == NULL || strcmp (mode, "auto") == 0)
            channel->manual = FALSE;
          else if (strcmp (mode, "manual") == 0)
            channel->manual = TRUE;
          else
            {
              g_set_error (error, MC_CONFIG_ERROR, 5, "[%s] mode: auto or manual, not \"%s\"", group, mode);
              g_free (mode);
              goto wrong;
            }
          g_free (mode);
          channel->curves = get_list (file, group, "curves");
          channel->pump = g_key_file_get_boolean (file, group, "pump", NULL);
          if (!get_number (file, group, "manual", 50, 0, 100, &channel->manual_duty, error)
              || !get_number (file, group, "min", 0, 0, 100, &channel->min, error))
            goto wrong;
        }
      else
        {
          g_set_error (error, MC_CONFIG_ERROR, 6, "[%s]: not a section of this file", group);
          goto wrong;
        }
    }

  for (i = 0; i < config->channels->len; i++)
    {
      McChannel *channel = config->channels->pdata[i];

      for (j = 0; channel->curves[j] != NULL; j++)
        if (mc_config_curve (config, channel->curves[j]) == NULL)
          {
            g_set_error (error, MC_CONFIG_ERROR, 7, "[channel %s] curves: there is no curve \"%s\"",
                         channel->id, channel->curves[j]);
            goto wrong;
          }
      if (!channel->manual && channel->curves[0] == NULL)
        {
          g_set_error (error, MC_CONFIG_ERROR, 8, "[channel %s]: automatic needs a curve", channel->id);
          goto wrong;
        }
    }

  g_strfreev (groups);
  g_key_file_free (file);
  return config;

wrong:
  g_strfreev (groups);
  g_key_file_free (file);
  mc_config_free (config);
  return NULL;
}

McConfig *
mc_config_load (const gchar *path, GError **error)
{
  gchar *text = NULL;
  McConfig *config;

  if (!g_file_get_contents (path, &text, NULL, error))
    return NULL;
  config = mc_config_parse (text, error);
  g_free (text);
  return config;
}

/* The sensor that tells how hot the processor is, or the first there is. */
static const gchar *
processor_sensor (McInventory *inventory)
{
  static const gchar *const chips[] = { "coretemp/", "k10temp/", "zenpower/", "cpu_thermal/", NULL };
  guint i, j;

  for (j = 0; chips[j] != NULL; j++)
    {
      const gchar *first = NULL;

      for (i = 0; i < inventory->sensors->len; i++)
        {
          McSensor *sensor = inventory->sensors->pdata[i];

          if (!g_str_has_prefix (sensor->id, chips[j]))
            continue;
          if (first == NULL)
            first = sensor->id;
          if (sensor->label != NULL
              && (g_str_has_prefix (sensor->label, "Package") || g_str_has_prefix (sensor->label, "Tctl")))
            return sensor->id;
        }
      if (first != NULL)
        return first;
    }
  return inventory->sensors->len > 0 ? ((McSensor *) inventory->sensors->pdata[0])->id : NULL;
}

gchar *
mc_config_default_text (McInventory *inventory)
{
  GString *text = g_string_new ("# manzolo-cooling: a draft for this machine, to read before the regulator is\n"
                                "# started. Every channel follows the processor and never goes below 30%,\n"
                                "# as a pump would: nobody can tell from here which one is a pump.\n"
                                "#   - a pump: pump=true (it is never stopped, never below 30%)\n"
                                "#   - a fan: a lower min, when you know at which speed it still turns\n"
                                "#   - a channel you do not want driven: delete its section\n"
                                "# After a change: systemctl reload manzolo-cooling\n\n"
                                "[daemon]\nprofile=balanced\ninterval=5\nfailsafe=60\ndown-deadband=5\ndown-delay=30\n");
  const gchar *sensor = processor_sensor (inventory);
  guint i;

  if (sensor == NULL)
    return g_string_free (text, FALSE);
  g_string_append_printf (text, "\n[curve cpu]\nsensors=%s\npoints=50:30 65:45 78:75 85:100\ncritical=90\nload=cpu\n", sensor);
  for (i = 0; i < inventory->fans->len; i++)
    {
      McFan *fan = inventory->fans->pdata[i];

      g_string_append_printf (text, "\n[channel %s]\nname=%s\nmode=auto\ncurves=cpu\nmin=30\npump=false\n",
                              fan->id, fan->label != NULL ? fan->label : fan->id);
    }
  return g_string_free (text, FALSE);
}
