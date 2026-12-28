/* inventory.h - what this machine has to offer: the temperatures that can be
 * read and the fans (and pumps) that can be driven. Each kind of hardware is
 * a module that adds its own to the list; the rest of the program only sees
 * sensors and fans with a name that stays the same from one boot to the
 * next. */
#ifndef MANZOLO_COOLING_INVENTORY_H
#define MANZOLO_COOLING_INVENTORY_H

#include <glib.h>

typedef struct _McSensor McSensor;
typedef struct _McFan McFan;

struct _McSensor
{
  gchar *id;      /* "coretemp/temp1", "nvme@0000:03:00.0/temp1" */
  gchar *label;   /* as the hardware calls it, or NULL */
  gchar *device;  /* what it is a sensor of, when that has a name (a disk), or NULL */
  gchar *path;    /* the file to read, for the sensors of the kernel */
  /* for the sensors of a module that has no file to read */
  gboolean (*read) (const McSensor *sensor, gdouble *celsius);
  gpointer data;
};

struct _McFan
{
  gchar *id;           /* "corsaircpro/pwm1" */
  gchar *label;        /* as the hardware calls it, or NULL */
  gchar *pwm_path;     /* 0..255 */
  gchar *enable_path;  /* who drives it: 1 is us; NULL when there is no choice */
  gchar *rpm_path;     /* NULL when it does not tell how fast it turns */
};

typedef struct
{
  GPtrArray *sensors;
  GPtrArray *fans;
} McInventory;

/* Looks at what is there now. `hwmon_root` is /sys/class/hwmon, or a folder
 * made like it. Never NULL: a machine with nothing gives two empty lists.
 * The NVIDIA cards are asked to the library named by MANZOLO_COOLING_NVML,
 * or to the one of the driver when the machine is the real one (no root
 * given); an empty name is no library. */
McInventory *mc_inventory_scan (const gchar *hwmon_root);
void         mc_inventory_free (McInventory *inventory);

McSensor *mc_inventory_sensor (McInventory *inventory, const gchar *id);
McFan    *mc_inventory_fan    (McInventory *inventory, const gchar *id);

/* The module of the NVIDIA cards: adds one sensor for each. */
void mc_nvidia_scan (McInventory *inventory, const gchar *library);
/* What else a card tells, -1 for what it does not: how fast its own fan
 * turns (percent), how much it draws, how busy it is (percent). FALSE when
 * the sensor is not of a card. */
gboolean mc_nvidia_details (const McSensor *sensor, gint *fan, gdouble *watts, gint *load);

/* FALSE when it cannot be read, or when what it says is not a temperature
 * (a probe that is not plugged in says -40). */
gboolean mc_sensor_read (const McSensor *sensor, gdouble *celsius);

gboolean mc_fan_rpm (const McFan *fan, gint *rpm);
/* In percent, 0..100. */
gboolean mc_fan_get (const McFan *fan, gint *percent);
gboolean mc_fan_set (const McFan *fan, gint percent, GError **error);
/* Who drives the fan: -1 when it cannot be told. */
gint     mc_fan_enable     (const McFan *fan);
gboolean mc_fan_set_enable (const McFan *fan, gint value);

/* One line in the journal. */
void mc_log (const gchar *format, ...) G_GNUC_PRINTF (1, 2);
void mc_log_quiet (gboolean quiet);

#endif
