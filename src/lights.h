/* lights.h - the lights that can be driven from here, one module for each
 * kind of device as for the sensors. For now: the two channels of a Corsair
 * Lighting Node Pro and the two of a Corsair Commander Pro. The device runs the effect by itself once it is told.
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
  gint   channel;  /* of the device, from 0; -1: the modules of memory */
  guint8 modules[4];   /* the memory: where each module answers on the bus */
  guint  n_modules;
} McLightPort;

/* The lights of the memory (Corsair Vengeance RGB Pro, DDR4, on the SMBus
 * of an Intel board) are looked for only after this was called with TRUE:
 * looking means asking on the bus the memory tells its timings on, and that
 * is done on nobody's machine without being asked. Each module is a light
 * of its own. The effect is saved in the module, which runs it by itself;
 * MANZOLO_COOLING_STATE takes the place of /var/lib/manzolo-cooling, where
 * what was saved is remembered. A brightness the module keeps apart is not
 * touched (when another program left it at nothing they stay dark). */
void mc_lights_memory (gboolean wanted);
/* Whether the modules of memory have that effect (an index of mc_light_modes). */
gboolean mc_light_memory_can (gint mode);
/* What there is to say on the page of the other hardware: a bus where the
 * memory could be asked, and how many modules answered. */
void mc_lights_memory_state (gboolean *bus, guint *modules);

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
