/* engine.h - the regulator: at every tick it reads the temperatures and
 * gives each channel its speed. Up at once, down only when the lower speed
 * has lasted; a sensor that cannot be read or a temperature that is critical
 * never leave a fan slow. */
#ifndef MANZOLO_COOLING_ENGINE_H
#define MANZOLO_COOLING_ENGINE_H

#include "config.h"

typedef struct _McEngine McEngine;

/* Takes the configuration as its own. `dry` only says what it would do. */
McEngine *mc_engine_new  (McConfig *config, const gchar *hwmon_root, gboolean dry);
void      mc_engine_free (McEngine *engine);

/* A new configuration: the channels that are no longer in it are given back
 * as mc_engine_failsafe would. */
void mc_engine_set_config (McEngine *engine, McConfig *config);
const McConfig *mc_engine_config (McEngine *engine);

/* `now` in seconds, from a clock that only goes forward. */
void mc_engine_tick (McEngine *engine, gint64 now);

/* The regulator is leaving: every channel at the safe speed, and back to
 * who drove it before. */
void mc_engine_failsafe (McEngine *engine);

/* The speed the channel was last given, -1 when it has none. */
gint mc_engine_duty (McEngine *engine, const gchar *channel_id);

/* Where the load of the processor is read: /proc/stat, or a file like it. */
void mc_engine_set_proc_stat (McEngine *engine, const gchar *path);
/* How busy the processor was between the last two ticks, -1: not known. */
gint mc_engine_cpu_load (McEngine *engine);

/* The channel at full speed for some seconds, so that who listens can tell
 * which fan it is. FALSE when there is no such channel. */
gboolean mc_engine_identify (McEngine *engine, const gchar *channel_id, gint64 now, gint seconds);

/* Looks for the slowest speed at which the fan still turns: down five
 * points every ten seconds until it stops. FALSE for a pump, and for a fan
 * that does not tell how fast it turns. */
gboolean mc_engine_calibrate (McEngine *engine, const gchar *channel_id, gint64 now);
gboolean mc_engine_calibrating (McEngine *engine, const gchar *channel_id);
/* One search that has ended, each told once: the minimum to give the
 * channel, or -1 when the fan never turned. */
gboolean mc_engine_calibrated (McEngine *engine, const gchar **channel_id, gint *min);

/* What the machine has, as the regulator last saw it: not to be kept. */
McInventory *mc_engine_inventory (McEngine *engine);
/* What decided the speed of the channel ("cpu 58°C", "by hand"), or NULL. */
const gchar *mc_engine_why (McEngine *engine, const gchar *channel_id);

/* What a curve saw, tick by tick, in the last half hour. */
typedef struct
{
  gint64 at;        /* the `now` of that tick */
  gfloat celsius;   /* its hottest sensor */
} McSample;
const GArray *mc_engine_history (McEngine *engine, const gchar *curve_name);

/* The same as mc_engine_failsafe for who was not there before: a regulator
 * that died without saying goodbye. With no configuration, every fan that
 * is driven by hand. */
void mc_failsafe_now (const McConfig *config, const gchar *hwmon_root);

#endif
