/* config.h - what the regulator is told to do: the curves (which sensors,
 * which speed at which temperature) and the channels (which fan, automatic
 * on which curves or by hand). /etc/manzolo-cooling.conf, a key file:
 *
 *   [daemon]
 *   interval=5
 *   profile=quiet
 *   [curve cpu]
 *   sensors=coretemp/temp1
 *   points=50:20 65:45 78:75 85:100
 *   critical=90
 *   [channel corsaircpro/pwm1]
 *   name=Front top
 *   mode=auto
 *   curves=cpu
 *   min=20
 */
#ifndef MANZOLO_COOLING_CONFIG_H
#define MANZOLO_COOLING_CONFIG_H

#include "inventory.h"

typedef struct
{
  gint temp;   /* degrees */
  gint duty;   /* percent */
} McPoint;

typedef struct
{
  gchar  *name;
  gchar **sensors;    /* the hottest one counts */
  GArray *points;     /* McPoint, temperatures going up */
  gint    critical;   /* from here every fan on this curve is at 100; 0: never */
  gchar  *load;       /* "cpu" or "gpu": when it is busy the curve looks ahead; NULL: never */
} McCurve;

typedef struct
{
  gchar   *id;        /* the fan, as the inventory calls it */
  gchar   *name;
  gboolean manual;
  gint     manual_duty;
  gchar  **curves;    /* the one that asks for more counts */
  gint     min;       /* never slower than this, by hand too */
  gboolean pump;      /* never stopped, whatever min says */
} McChannel;

/* How eager the automatic channels are: the curves moved to hotter (quiet)
 * or to cooler (performance), or everything at full speed. */
typedef enum
{
  MC_PROFILE_QUIET,
  MC_PROFILE_BALANCED,
  MC_PROFILE_PERFORMANCE,
  MC_PROFILE_FULL,
} McProfile;

const gchar *mc_profile_name  (McProfile profile);
/* FALSE when there is no profile with that name. */
gboolean     mc_profile_parse (const gchar *name, McProfile *profile);
/* By how many degrees the profile moves the curves. */
gint         mc_profile_shift (McProfile profile);

/* A channel of lights: the effect its device runs by itself. */
typedef struct
{
  gchar *id;
  gchar *name;         /* what a person calls it, or NULL */
  gchar *icon;         /* one of mc_light_icons, or NULL: the drawing beside it */
  gint   mode;         /* an index of mc_light_modes; -1 when only named: left as its device has it */
  guint8 color[3];     /* red, green, blue */
  guint8 color2[3];    /* for the effects between two colours */
  gint   speed;        /* 0 fast, 1 medium, 2 slow */
  gint   leds;         /* how many lights of the channel, from the first */
  gint   brightness;   /* 0 to 100: the device keeps its own, and it may be 0 */
} McLight;

/* How many lights a channel is taken to have when nobody has counted them:
 * four strips of ten. Told of many more than it has (204 is the most), a
 * strip may leave a part of itself deaf; told of fewer, its end stays as it was. */
#define MC_LIGHT_LEDS 40

/* "off", "fixed", "rainbow", ...: NULL at the end. */
extern const gchar *const mc_light_modes[];
extern const gchar *const mc_light_speeds[];
/* "light", "fan", "strip", ...: what the lights are on */
extern const gchar *const mc_light_icons[];
/* "#rrggbb" */
gboolean mc_colour_parse (const gchar *text, guint8 colour[3]);

typedef struct
{
  McProfile profile;
  gint interval;        /* seconds between two looks */
  gint failsafe;        /* the speed when the regulator cannot see, or leaves */
  gint down_deadband;   /* slowing down by less than this is not worth it */
  gint down_delay;      /* seconds a lower speed must last before it is taken */
  gint load_ahead;      /* degrees a busy processor or card is taken to be hotter */
  GPtrArray *curves;
  GPtrArray *channels;
  GPtrArray *lights;    /* of McLight; a light that is not here is left as it is */
  gboolean lights_off;      /* every light that was given an effect is dark, and its effect kept for later */
  gboolean memory_lights;   /* look for the lights of the memory on the SMBus: only when somebody asked */
} McConfig;

/* A pump is never below this, whatever is written. */
#define MC_PUMP_FLOOR 30

McConfig *mc_config_parse (const gchar *text, GError **error);
McConfig *mc_config_load  (const gchar *path, GError **error);
void      mc_config_free  (McConfig *config);

McCurve *mc_config_curve (const McConfig *config, const gchar *name);

/* A configuration for a machine nobody has described yet: every fan that
 * can be driven follows the processor. */
gchar *mc_config_default_text (McInventory *inventory);

/* "50:20 65:45": NULL and an error when it is not that. */
GArray *mc_points_parse (const gchar *text, GError **error);
/* The speed for a temperature: straight lines between the points, the first
 * speed below the first point and the last one above the last. */
gint    mc_points_duty  (const GArray *points, gdouble celsius);

#endif
