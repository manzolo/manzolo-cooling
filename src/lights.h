/* lights.h - the lights that can be driven from here, one module for each
 * kind of device as for the sensors. For now: the two channels of a Corsair
 * Lighting Node Pro, a USB device of its own that nothing else here talks
 * to. The device runs the effect by itself once it is told.
 *
 * The protocol is the one the liquidctl project documents for the Corsair
 * Commander Pro and Lighting Node Pro, with the brightness (0x39) that the
 * OpenRGB project documents for the same devices. */
#ifndef MANZOLO_COOLING_LIGHTS_H
#define MANZOLO_COOLING_LIGHTS_H

#include "config.h"

typedef struct
{
  gchar *id;       /* "corsair-lnp@SERIAL/led1": what the configuration calls it */
  gchar *label;    /* for a person: "Corsair Lighting Node PRO, channel 1" */
  gchar *node;     /* the file to write to */
  gint   channel;  /* of the device, from 0 */
} McLightPort;

/* The channels of the lights this machine has, of McLightPort.
 * MANZOLO_COOLING_SYS and MANZOLO_COOLING_DEV take the place of /sys and
 * /dev in a test. */
GPtrArray *mc_lights_scan (void);
const McLightPort *mc_lights_find (GPtrArray *ports, const gchar *id);

/* Tells the device. FALSE and an error when it cannot be told. */
gboolean mc_light_apply (const McLightPort *port, const McLight *light, GError **error);

/* Every light of the configuration that is there, told again: at the start
 * and after a change of the file. What goes wrong is logged. */
void mc_lights_apply_all (const McConfig *config);

#endif
