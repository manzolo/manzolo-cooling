/* control.h - what the panel asks the regulator, one line at a time: how
 * things are, and what to change. A change is written in the configuration
 * file, so that it is still there after a restart. */
#ifndef MANZOLO_COOLING_CONTROL_H
#define MANZOLO_COOLING_CONTROL_H

#include "engine.h"

/* The answer to one line, as text to send back:
 *
 *   status                      everything, as a key file
 *   history                     what each curve saw in the last half hour
 *   profile NAME                quiet, balanced, performance, full
 *   mode CHANNEL auto|manual
 *   manual CHANNEL PERCENT      the speed by hand (it does not change the mode)
 *   name CHANNEL TEXT
 *   points CURVE 50:20 65:45    the points of a curve
 *   identify CHANNEL            full speed for ten seconds, to tell which it is
 *   calibrate CHANNEL           look for the slowest speed at which it turns
 *   pump CHANNEL true|false     it is a pump: never stopped, never below 30%
 *   adopt FAN                   a fan nobody drives becomes a channel: on the
 *                               first curve, never below 30% until told more
 *   light ID MODE [#RRGGBB [#RRGGBB [SPEED [0-100]]]]   the effect of a channel of
 *                               lights: off, fixed, rainbow, shift, pulse,
 *                               wave, visor, marquee, blink, sequential;
 *                               fast, medium, slow
 *   light-name ID NAME          what a person calls a channel of lights
 *   light-icon ID ICON          the drawing beside it: light, fan, strip,
 *                               pump, memory, board, gpu, cpu
 *   drop CHANNEL                the regulator leaves it: at the safe speed,
 *                               and back to who drove it before
 *
 * A change answers "ok" or "error REASON". Who may not write (`may_write`)
 * can only ask. */
gchar *mc_command (McEngine *engine, const gchar *config_path, const gchar *line,
                   gboolean may_write, gint64 now);

/* After every tick: the minimum that a search has found is written in the
 * configuration. */
void mc_control_after_tick (McEngine *engine, const gchar *config_path, gint64 now);

/* One key of the configuration file changed, the comments left as they are.
 * The file is written only if what comes out is a right configuration. */
gboolean mc_config_set (const gchar *path, const gchar *group, const gchar *key,
                        const gchar *value, GError **error);

/* The same for a whole section: `pairs` is key, value, key, value, NULL;
 * with no pairs at all the section is taken away. */
gboolean mc_config_edit (const gchar *path, const gchar *group, const gchar *const *pairs, GError **error);

#endif
