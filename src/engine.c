/* engine.c - the regulator. */
#include "engine.h"

#include <string.h>

/* A speed that does not change is written again after this many seconds: a
 * controller that was unplugged and came back has forgotten it. */
#define REFRESH_SECONDS 60

typedef struct
{
  gint     duty;            /* the last one written, -1: none */
  gint64   down_since;      /* since when a lower speed is wanted, -1: it is not */
  gint64   written_at;
  gboolean taken;           /* we told the chip that we drive */
  gint     enable_before;   /* who drove before us, -1: nobody to give back to */
  gboolean missing;         /* said once, not at every tick */
  gboolean refused;
  gchar   *why;             /* what decided the speed, for who asks */
} State;

/* What a curve saw at the last tick, and in the last half hour. */
typedef struct
{
  gint     duty;            /* -1: none of its sensors could be read */
  gdouble  hottest;
  gboolean critical;
  GArray  *history;         /* McSample */
} Seen;

#define HISTORY_SECONDS 1800

static void
state_free (gpointer data)
{
  State *state = data;

  g_free (state->why);
  g_free (state);
}

static void
seen_free (gpointer data)
{
  Seen *seen = data;

  g_array_free (seen->history, TRUE);
  g_free (seen);
}

struct _McEngine
{
  McConfig    *config;
  McInventory *inventory;
  gchar       *hwmon_root;
  gboolean     dry;
  gboolean     stale;        /* something was not found: look again */
  GHashTable  *states;       /* channel id -> State */
  GHashTable  *blind;        /* names of the curves that see no sensor */
  GHashTable  *seen;         /* curve name -> Seen */
};

static State *
state_of (McEngine *engine, const gchar *id)
{
  State *state = g_hash_table_lookup (engine->states, id);

  if (state == NULL)
    {
      state = g_new0 (State, 1);
      state->duty = -1;
      state->down_since = -1;
      state->enable_before = -1;
      g_hash_table_insert (engine->states, g_strdup (id), state);
    }
  return state;
}

McEngine *
mc_engine_new (McConfig *config, const gchar *hwmon_root, gboolean dry)
{
  McEngine *engine = g_new0 (McEngine, 1);

  engine->config = config;
  engine->hwmon_root = g_strdup (hwmon_root);
  engine->dry = dry;
  engine->stale = TRUE;
  engine->states = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, state_free);
  engine->seen = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, seen_free);
  engine->blind = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  return engine;
}

void
mc_engine_free (McEngine *engine)
{
  if (engine == NULL)
    return;
  mc_config_free (engine->config);
  mc_inventory_free (engine->inventory);
  g_hash_table_destroy (engine->states);
  g_hash_table_destroy (engine->blind);
  g_hash_table_destroy (engine->seen);
  g_free (engine->hwmon_root);
  g_free (engine);
}

const McConfig *
mc_engine_config (McEngine *engine)
{
  return engine->config;
}

gint
mc_engine_duty (McEngine *engine, const gchar *channel_id)
{
  State *state = g_hash_table_lookup (engine->states, channel_id);

  return state != NULL ? state->duty : -1;
}

static void
look_again (McEngine *engine)
{
  if (!engine->stale && engine->inventory != NULL)
    return;
  mc_inventory_free (engine->inventory);
  engine->inventory = mc_inventory_scan (engine->hwmon_root);
  engine->stale = FALSE;
}

static gint
floor_of (const McChannel *channel)
{
  return channel->pump ? MAX (channel->min, MC_PUMP_FLOOR) : channel->min;
}

/* The speed a curve asks for now, -1 when none of its sensors can be read.
 * `hottest` is what it saw. */
static gint
curve_duty (McEngine *engine, const McCurve *curve, gdouble *hottest, gboolean *critical)
{
  gboolean seen = FALSE;
  guint i;

  *hottest = 0;
  for (i = 0; curve->sensors[i] != NULL; i++)
    {
      McSensor *sensor = mc_inventory_sensor (engine->inventory, curve->sensors[i]);
      gdouble celsius;

      if (sensor == NULL)
        {
          engine->stale = TRUE;
          continue;
        }
      if (!mc_sensor_read (sensor, &celsius))
        {
          /* it may be back under another name, or need to be asked anew */
          engine->stale = TRUE;
          continue;
        }
      if (!seen || celsius > *hottest)
        *hottest = celsius;
      seen = TRUE;
    }

  if (!seen)
    {
      if (g_hash_table_add (engine->blind, g_strdup (curve->name)))
        mc_log ("curve %s: none of its sensors can be read, its fans go to the safe speed", curve->name);
      return -1;
    }
  if (g_hash_table_remove (engine->blind, curve->name))
    mc_log ("curve %s: its sensors can be read again", curve->name);
  if (curve->critical > 0 && *hottest >= curve->critical)
    *critical = TRUE;
  if (engine->config->profile == MC_PROFILE_FULL)
    return 100;
  return mc_points_duty (curve->points, *hottest - mc_profile_shift (engine->config->profile));
}

/* Tells the chip that we drive this fan, and remembers who did. */
static void
take (State *state, const McFan *fan)
{
  gint enable;

  if (state->taken)
    return;
  enable = mc_fan_enable (fan);
  if (enable >= 0 && enable != 1)
    {
      state->enable_before = enable;
      mc_fan_set_enable (fan, 1);
    }
  state->taken = TRUE;
}

static void
tick_channel (McEngine *engine, const McChannel *channel, gint64 now)
{
  const McConfig *config = engine->config;
  State *state = state_of (engine, channel->id);
  McFan *fan = mc_inventory_fan (engine->inventory, channel->id);
  gchar *why = NULL;
  gboolean critical = FALSE, blind = FALSE, apply = FALSE;
  gint target = -1;
  GError *error = NULL;
  guint i;

  /* a controller that was unplugged is still in the list of a moment ago */
  if (fan != NULL && !g_file_test (fan->pwm_path, G_FILE_TEST_EXISTS))
    fan = NULL;
  if (fan == NULL)
    {
      g_clear_pointer (&state->why, g_free);
      if (!state->missing)
        mc_log ("%s (%s): not found, waiting for it", channel->name, channel->id);
      state->missing = TRUE;
      state->taken = FALSE;
      state->duty = -1;
      engine->stale = TRUE;
      return;
    }
  if (state->missing)
    {
      mc_log ("%s (%s): found", channel->name, channel->id);
      state->missing = FALSE;
    }

  /* the curves are looked at by hand too: a critical temperature wins */
  for (i = 0; channel->curves[i] != NULL; i++)
    {
      const Seen *seen = g_hash_table_lookup (engine->seen, channel->curves[i]);

      if (seen->critical)
        critical = TRUE;
      if (seen->duty < 0)
        blind = TRUE;
      else if (seen->duty > target)
        {
          target = seen->duty;
          g_free (why);
          why = g_strdup_printf ("%s %.0f°C", channel->curves[i], seen->hottest);
        }
    }

  if (channel->manual)
    {
      target = channel->manual_duty;
      g_free (why);
      why = g_strdup ("by hand");
    }
  else if (blind && config->failsafe > target)
    {
      target = config->failsafe;
      g_free (why);
      why = g_strdup ("safe speed, a sensor cannot be read");
    }
  if (critical)
    {
      gchar *before = why;

      target = 100;
      why = g_strdup_printf ("critical, %s", before != NULL ? before : "");
      g_free (before);
    }
  target = CLAMP (MAX (target, floor_of (channel)), 0, 100);

  if (state->duty < 0 || channel->manual || critical)
    {
      apply = target != state->duty;
      state->down_since = -1;
    }
  else if (target > state->duty)
    {
      /* one point more is the sensor trembling, not the machine warming */
      apply = target >= state->duty + 2 || target == 100;
      state->down_since = -1;
    }
  else if (target < state->duty && target <= state->duty - config->down_deadband)
    {
      if (state->down_since < 0)
        state->down_since = now;
      apply = now - state->down_since >= config->down_delay;
    }
  else
    state->down_since = -1;

  if (!apply && state->duty >= 0 && now - state->written_at >= REFRESH_SECONDS)
    {
      /* the same speed again, without a word */
      if (engine->dry || mc_fan_set (fan, state->duty, NULL))
        state->written_at = now;
      else
        {
          state->duty = -1;
          engine->stale = TRUE;
        }
    }

  if (apply)
    {
      if (engine->dry)
        {
          mc_log ("%s: would go from %d%% to %d%% (%s)", channel->name, state->duty, target, why);
          state->duty = target;
          state->written_at = now;
          state->down_since = -1;
        }
      else
        {
          take (state, fan);
          if (mc_fan_set (fan, target, &error))
            {
              if (state->duty < 0)
                mc_log ("%s: %d%% (%s)", channel->name, target, why);
              else
                mc_log ("%s: %d%% -> %d%% (%s)", channel->name, state->duty, target, why);
              state->duty = target;
              state->written_at = now;
              state->down_since = -1;
              state->refused = FALSE;
            }
          else
            {
              if (!state->refused)
                mc_log ("%s (%s): the speed cannot be written: %s", channel->name, channel->id, error->message);
              g_clear_error (&error);
              state->refused = TRUE;
              state->taken = FALSE;
              state->duty = -1;
              engine->stale = TRUE;
            }
        }
    }
  g_free (state->why);
  state->why = why;
}

void
mc_engine_tick (McEngine *engine, gint64 now)
{
  guint i;

  look_again (engine);
  /* each curve looks once, whoever follows it */
  for (i = 0; i < engine->config->curves->len; i++)
    {
      const McCurve *curve = engine->config->curves->pdata[i];
      Seen *seen = g_hash_table_lookup (engine->seen, curve->name);

      if (seen == NULL)
        {
          seen = g_new0 (Seen, 1);
          seen->history = g_array_new (FALSE, FALSE, sizeof (McSample));
          g_hash_table_insert (engine->seen, g_strdup (curve->name), seen);
        }
      seen->critical = FALSE;
      seen->duty = curve_duty (engine, curve, &seen->hottest, &seen->critical);
      if (seen->duty >= 0)
        {
          McSample sample = { now, (gfloat) seen->hottest };

          g_array_append_val (seen->history, sample);
        }
      while (seen->history->len > 0
             && g_array_index (seen->history, McSample, 0).at < now - HISTORY_SECONDS)
        g_array_remove_index (seen->history, 0);
    }
  for (i = 0; i < engine->config->channels->len; i++)
    tick_channel (engine, engine->config->channels->pdata[i], now);
}

McInventory *
mc_engine_inventory (McEngine *engine)
{
  look_again (engine);
  return engine->inventory;
}

const gchar *
mc_engine_why (McEngine *engine, const gchar *channel_id)
{
  State *state = g_hash_table_lookup (engine->states, channel_id);

  return state != NULL ? state->why : NULL;
}

const GArray *
mc_engine_history (McEngine *engine, const gchar *curve_name)
{
  Seen *seen = g_hash_table_lookup (engine->seen, curve_name);

  return seen != NULL ? seen->history : NULL;
}

/* The safe speed, and the fan back to who drove it. */
static void
give_back (McEngine *engine, const gchar *id, const gchar *name, gint duty)
{
  State *state = g_hash_table_lookup (engine->states, id);
  McFan *fan = mc_inventory_fan (engine->inventory, id);

  if (fan == NULL || engine->dry)
    return;
  if (mc_fan_set (fan, duty, NULL))
    mc_log ("%s: %d%% (the regulator leaves it)", name, duty);
  else
    mc_log ("%s (%s): could not be left at the safe speed", name, id);
  if (state != NULL)
    {
      if (state->taken && state->enable_before >= 0)
        mc_fan_set_enable (fan, state->enable_before);
      state->taken = FALSE;
      state->duty = -1;
      state->down_since = -1;
    }
}

void
mc_engine_failsafe (McEngine *engine)
{
  guint i;

  engine->stale = TRUE;
  look_again (engine);
  for (i = 0; i < engine->config->channels->len; i++)
    {
      const McChannel *channel = engine->config->channels->pdata[i];

      give_back (engine, channel->id, channel->name, MAX (engine->config->failsafe, floor_of (channel)));
    }
}

void
mc_engine_set_config (McEngine *engine, McConfig *config)
{
  guint i, j;

  engine->stale = TRUE;
  look_again (engine);
  for (i = 0; i < engine->config->channels->len; i++)
    {
      const McChannel *old = engine->config->channels->pdata[i];
      gboolean kept = FALSE;

      for (j = 0; !kept && j < config->channels->len; j++)
        kept = strcmp (((McChannel *) config->channels->pdata[j])->id, old->id) == 0;
      if (!kept)
        give_back (engine, old->id, old->name, MAX (engine->config->failsafe, floor_of (old)));
    }
  mc_config_free (engine->config);
  engine->config = config;
  g_hash_table_remove_all (engine->blind);
}

void
mc_failsafe_now (const McConfig *config, const gchar *hwmon_root)
{
  McInventory *inventory = mc_inventory_scan (hwmon_root);
  guint i;

  if (config != NULL)
    {
      for (i = 0; i < config->channels->len; i++)
        {
          const McChannel *channel = config->channels->pdata[i];
          McFan *fan = mc_inventory_fan (inventory, channel->id);
          gint duty = MAX (config->failsafe, floor_of (channel));

          if (fan != NULL && mc_fan_set (fan, duty, NULL))
            mc_log ("%s: %d%% (safe speed)", channel->name, duty);
        }
    }
  else
    {
      for (i = 0; i < inventory->fans->len; i++)
        {
          McFan *fan = inventory->fans->pdata[i];
          gint enable = mc_fan_enable (fan);

          /* a fan the firmware drives is in better hands than ours */
          if ((enable < 0 || enable == 1) && mc_fan_set (fan, 60, NULL))
            mc_log ("%s: 60%% (safe speed)", fan->id);
        }
    }
  mc_inventory_free (inventory);
}
