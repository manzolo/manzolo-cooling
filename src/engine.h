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

/* The same as mc_engine_failsafe for who was not there before: a regulator
 * that died without saying goodbye. With no configuration, every fan that
 * is driven by hand. */
void mc_failsafe_now (const McConfig *config, const gchar *hwmon_root);

#endif
