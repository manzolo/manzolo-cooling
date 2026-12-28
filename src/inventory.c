/* inventory.c - the list, and the module of the sensors of the kernel
 * (hwmon): every chip is a folder with name, tempN_input, fanN_input, pwmN. */
#include "inventory.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static gboolean quiet_log = FALSE;

void
mc_log_quiet (gboolean quiet)
{
  quiet_log = quiet;
}

void
mc_log (const gchar *format, ...)
{
  va_list args;

  if (quiet_log)
    return;
  va_start (args, format);
  vprintf (format, args);
  va_end (args);
  putchar ('\n');
  fflush (stdout);
}

/* ---- files with one number ---- */

static gchar *
read_text (const gchar *path)
{
  gchar *text = NULL;

  if (!g_file_get_contents (path, &text, NULL, NULL))
    return NULL;
  return g_strstrip (text);
}

static gboolean
read_long (const gchar *path, glong *value)
{
  gchar *text = read_text (path);
  gchar *end = NULL;
  gboolean ok;

  if (text == NULL)
    return FALSE;
  errno = 0;
  *value = strtol (text, &end, 10);
  ok = *text != '\0' && *end == '\0' && errno == 0;
  g_free (text);
  return ok;
}

static gboolean
write_long (const gchar *path, glong value, GError **error)
{
  gchar text[32];
  gint length = g_snprintf (text, sizeof text, "%ld\n", value);
  gint fd = open (path, O_WRONLY | O_TRUNC | O_CLOEXEC);
  gssize written;
  gint problem;

  if (fd < 0)
    {
      g_set_error (error, G_FILE_ERROR, g_file_error_from_errno (errno),
                   "%s: %s", path, g_strerror (errno));
      return FALSE;
    }
  written = write (fd, text, length);
  problem = errno;
  if (close (fd) != 0 && written == length)
    {
      written = -1;
      problem = errno;
    }
  if (written != length)
    {
      g_set_error (error, G_FILE_ERROR, g_file_error_from_errno (problem),
                   "%s: %s", path, g_strerror (problem));
      return FALSE;
    }
  return TRUE;
}

/* ---- sensors and fans ---- */

static void
sensor_free (gpointer data)
{
  McSensor *sensor = data;

  g_free (sensor->id);
  g_free (sensor->label);
  g_free (sensor->device);
  g_free (sensor->path);
  g_free (sensor);
}

static void
fan_free (gpointer data)
{
  McFan *fan = data;

  g_free (fan->id);
  g_free (fan->label);
  g_free (fan->pwm_path);
  g_free (fan->enable_path);
  g_free (fan->rpm_path);
  g_free (fan);
}

gboolean
mc_sensor_read (const McSensor *sensor, gdouble *celsius)
{
  glong milli;

  if (sensor->read != NULL)
    return sensor->read (sensor, celsius);
  if (!read_long (sensor->path, &milli))
    return FALSE;
  /* outside of this it is a probe that is not there, not a temperature;
   * and so is a reading of exactly nothing, in a machine that is on */
  if (milli <= -40000 || milli >= 150000 || milli == 0)
    return FALSE;
  *celsius = milli / 1000.0;
  return TRUE;
}

gboolean
mc_fan_rpm (const McFan *fan, gint *rpm)
{
  glong value;

  if (fan->rpm_path == NULL || !read_long (fan->rpm_path, &value))
    return FALSE;
  *rpm = (gint) value;
  return TRUE;
}

gboolean
mc_fan_get (const McFan *fan, gint *percent)
{
  glong value;

  if (!read_long (fan->pwm_path, &value) || value < 0 || value > 255)
    return FALSE;
  *percent = (gint) ((value * 100 + 127) / 255);
  return TRUE;
}

gboolean
mc_fan_set (const McFan *fan, gint percent, GError **error)
{
  /* Rounded up: a controller that thinks in percent (the Commander Pro)
   * then lands on the percent that was asked, not on the one below. */
  glong value = (CLAMP (percent, 0, 100) * 255 + 99) / 100;

  return write_long (fan->pwm_path, value, error);
}

gint
mc_fan_enable (const McFan *fan)
{
  glong value;

  if (fan->enable_path == NULL || !read_long (fan->enable_path, &value))
    return -1;
  return (gint) value;
}

gboolean
mc_fan_set_enable (const McFan *fan, gint value)
{
  return fan->enable_path != NULL && write_long (fan->enable_path, value, NULL);
}

/* ---- the scan ---- */

typedef struct
{
  gchar *dir;     /* /sys/class/hwmon/hwmon4 */
  gchar *name;    /* corsaircpro */
  gchar *where;   /* the last part of the device it sits on */
  gchar *id;
} Chip;

static void
chip_free (gpointer data)
{
  Chip *chip = data;

  g_free (chip->dir);
  g_free (chip->name);
  g_free (chip->where);
  g_free (chip->id);
  g_free (chip);
}

static gint
by_text (gconstpointer a, gconstpointer b)
{
  return strcmp (*(const gchar *const *) a, *(const gchar *const *) b);
}

/* "temp12_input" with prefix "temp" and suffix "_input" gives 12; -1 when the
 * name is not made like that. */
static gint
numbered (const gchar *name, const gchar *prefix, const gchar *suffix)
{
  const gchar *digits;
  gchar *end = NULL;
  glong number;

  if (!g_str_has_prefix (name, prefix))
    return -1;
  digits = name + strlen (prefix);
  if (!g_ascii_isdigit (*digits))
    return -1;
  number = strtol (digits, &end, 10);
  if (strcmp (end, suffix) != 0 || number > 9999)
    return -1;
  return (gint) number;
}

static gint
by_number (gconstpointer a, gconstpointer b)
{
  return GPOINTER_TO_INT (*(const gpointer *) a) - GPOINTER_TO_INT (*(const gpointer *) b);
}

/* The numbers N for which the chip has a file prefix-N-suffix, in order. */
static GPtrArray *
numbers_of (const gchar *dir, const gchar *prefix, const gchar *suffix)
{
  GPtrArray *numbers = g_ptr_array_new ();
  GDir *folder = g_dir_open (dir, 0, NULL);
  const gchar *name;

  if (folder == NULL)
    return numbers;
  while ((name = g_dir_read_name (folder)) != NULL)
    {
      gint number = numbered (name, prefix, suffix);

      if (number >= 0)
        g_ptr_array_add (numbers, GINT_TO_POINTER (number));
    }
  g_dir_close (folder);
  g_ptr_array_sort (numbers, by_number);
  return numbers;
}

static gchar *
chip_file (const Chip *chip, const gchar *prefix, gint number, const gchar *suffix)
{
  gchar *name = g_strdup_printf ("%s%d%s", prefix, number, suffix);
  gchar *path = g_build_filename (chip->dir, name, NULL);

  g_free (name);
  return path;
}

static gchar *
chip_file_if_there (const Chip *chip, const gchar *prefix, gint number, const gchar *suffix)
{
  gchar *path = chip_file (chip, prefix, number, suffix);

  if (g_file_test (path, G_FILE_TEST_EXISTS))
    return path;
  g_free (path);
  return NULL;
}

static gchar *
chip_label (const Chip *chip, const gchar *prefix, gint number)
{
  gchar *path = chip_file (chip, prefix, number, "_label");
  gchar *label = read_text (path);

  g_free (path);
  if (label != NULL && *label == '\0')
    g_clear_pointer (&label, g_free);
  return label;
}

static void
scan_chip (McInventory *inventory, const Chip *chip)
{
  GPtrArray *numbers = numbers_of (chip->dir, "temp", "_input");
  gchar *model_path = g_build_filename (chip->dir, "device", "model", NULL);
  gchar *model = read_text (model_path);
  guint i;

  /* a disk says which one it is */
  g_free (model_path);
  if (model != NULL && *model == '\0')
    g_clear_pointer (&model, g_free);

  for (i = 0; i < numbers->len; i++)
    {
      gint n = GPOINTER_TO_INT (numbers->pdata[i]);
      McSensor *sensor;
      gchar *label = chip_label (chip, "temp", n);

      /* the spare inputs of the chip that drives the fans of a board: with
       * no probe on them they say any number (96 degrees, on the first
       * board this was tried on), and the kernel cannot tell */
      if (g_str_has_prefix (chip->name, "nct") && label != NULL && g_str_has_prefix (label, "AUXTIN"))
        {
          g_free (label);
          continue;
        }
      sensor = g_new0 (McSensor, 1);
      sensor->id = g_strdup_printf ("%s/temp%d", chip->id, n);
      sensor->label = label;
      sensor->device = g_strdup (model);
      sensor->path = chip_file (chip, "temp", n, "_input");
      g_ptr_array_add (inventory->sensors, sensor);
    }
  g_ptr_array_free (numbers, TRUE);
  g_free (model);

  numbers = numbers_of (chip->dir, "pwm", "");
  for (i = 0; i < numbers->len; i++)
    {
      gint n = GPOINTER_TO_INT (numbers->pdata[i]);
      McFan *fan = g_new0 (McFan, 1);

      fan->id = g_strdup_printf ("%s/pwm%d", chip->id, n);
      fan->label = chip_label (chip, "fan", n);
      fan->pwm_path = chip_file (chip, "pwm", n, "");
      fan->enable_path = chip_file_if_there (chip, "pwm", n, "_enable");
      fan->rpm_path = chip_file_if_there (chip, "fan", n, "_input");
      g_ptr_array_add (inventory->fans, fan);
    }
  g_ptr_array_free (numbers, TRUE);
}

static void
scan_hwmon (McInventory *inventory, const gchar *root)
{
  GPtrArray *dirs = g_ptr_array_new_with_free_func (g_free);
  GPtrArray *chips = g_ptr_array_new_with_free_func (chip_free);
  GHashTable *count = g_hash_table_new (g_str_hash, g_str_equal);
  GDir *folder = g_dir_open (root, 0, NULL);
  const gchar *entry;
  guint i;

  if (folder != NULL)
    {
      while ((entry = g_dir_read_name (folder)) != NULL)
        if (g_str_has_prefix (entry, "hwmon"))
          g_ptr_array_add (dirs, g_build_filename (root, entry, NULL));
      g_dir_close (folder);
    }
  g_ptr_array_sort (dirs, by_text);

  for (i = 0; i < dirs->len; i++)
    {
      gchar *name_path = g_build_filename (dirs->pdata[i], "name", NULL);
      gchar *name = read_text (name_path);

      g_free (name_path);
      if (name != NULL && *name != '\0')
        {
          Chip *chip = g_new0 (Chip, 1);
          gchar *device = g_build_filename (dirs->pdata[i], "device", NULL);
          gchar *real = realpath (device, NULL);

          chip->dir = g_strdup (dirs->pdata[i]);
          chip->name = name;
          /* the hwmon number changes from boot to boot, the place does not */
          chip->where = real != NULL ? g_path_get_basename (real)
                                     : g_path_get_basename (chip->dir);
          free (real);
          g_free (device);
          g_ptr_array_add (chips, chip);
          g_hash_table_insert (count, chip->name,
                               GINT_TO_POINTER (GPOINTER_TO_INT (g_hash_table_lookup (count, chip->name)) + 1));
        }
      else
        g_free (name);
    }

  for (i = 0; i < chips->len; i++)
    {
      Chip *chip = chips->pdata[i];

      /* the name alone when there is one of it: two disks need the place */
      if (GPOINTER_TO_INT (g_hash_table_lookup (count, chip->name)) > 1)
        chip->id = g_strdup_printf ("%s@%s", chip->name, chip->where);
      else
        chip->id = g_strdup (chip->name);
      scan_chip (inventory, chip);
    }

  g_hash_table_destroy (count);
  g_ptr_array_free (chips, TRUE);
  g_ptr_array_free (dirs, TRUE);
}

McInventory *
mc_inventory_scan (const gchar *hwmon_root)
{
  McInventory *inventory = g_new0 (McInventory, 1);
  const gchar *nvml = g_getenv ("MANZOLO_COOLING_NVML");

  inventory->sensors = g_ptr_array_new_with_free_func (sensor_free);
  inventory->fans = g_ptr_array_new_with_free_func (fan_free);
  scan_hwmon (inventory, hwmon_root != NULL ? hwmon_root : "/sys/class/hwmon");
  if (nvml == NULL && hwmon_root == NULL)
    nvml = "libnvidia-ml.so.1";
  if (nvml != NULL && *nvml != '\0')
    mc_nvidia_scan (inventory, nvml);
  return inventory;
}

void
mc_inventory_free (McInventory *inventory)
{
  if (inventory == NULL)
    return;
  g_ptr_array_free (inventory->sensors, TRUE);
  g_ptr_array_free (inventory->fans, TRUE);
  g_free (inventory);
}

McSensor *
mc_inventory_sensor (McInventory *inventory, const gchar *id)
{
  guint i;

  for (i = 0; i < inventory->sensors->len; i++)
    {
      McSensor *sensor = inventory->sensors->pdata[i];

      if (strcmp (sensor->id, id) == 0)
        return sensor;
    }
  return NULL;
}

McFan *
mc_inventory_fan (McInventory *inventory, const gchar *id)
{
  guint i;

  for (i = 0; i < inventory->fans->len; i++)
    {
      McFan *fan = inventory->fans->pdata[i];

      if (strcmp (fan->id, id) == 0)
        return fan;
    }
  return NULL;
}
