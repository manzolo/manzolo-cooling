/* lights.c - see lights.h. */
#include "lights.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/i2c.h>
#include <linux/i2c-dev.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define REPORT 64

/* what the device calls the effects, in the order of mc_light_modes */
static const guint8 mode_codes[] = { 0x04, 0x04, 0x00, 0x01, 0x02, 0x03, 0x06, 0x07, 0x08, 0x09 };
static const guint8 mode_colours[] = { 0, 1, 0, 2, 2, 2, 2, 1, 2, 1 };

static void
port_free (gpointer data)
{
  McLightPort *port = data;

  g_free (port->id);
  g_free (port->label);
  g_free (port->node);
  g_free (port);
}

static gboolean memory_wanted = FALSE;
/* asked once, and again only when somebody turns the looking off and on:
 * the bus of the memory is not a place to ask at every look */
static struct { gboolean known, bus; gchar *node; guint8 modules[4]; guint n_modules; } memory_found;

void
mc_lights_memory (gboolean wanted)
{
  if (wanted != memory_wanted)
    {
      memory_found.known = FALSE;
      g_clear_pointer (&memory_found.node, g_free);
    }
  memory_wanted = wanted;
}

static gboolean
smbus (gint fd, guint8 read_write, guint8 command, guint32 size, union i2c_smbus_data *data)
{
  struct i2c_smbus_ioctl_data args = { read_write, command, size, data };

  return ioctl (fd, I2C_SMBUS, &args) == 0;
}

/* Is it one of those modules? Two readings, nothing written. A file that
 * is no device (a test) has a module wherever the tree says there is one. */
static gboolean
memory_answers (const gchar *node, guint8 address)
{
  union i2c_smbus_data data;
  struct stat what;
  gboolean yes = FALSE;
  gint fd = open (node, O_RDWR | O_CLOEXEC);

  if (fd < 0)
    return FALSE;
  if (fstat (fd, &what) == 0 && !S_ISCHR (what.st_mode))
    yes = TRUE;
  else if (ioctl (fd, I2C_SLAVE, address) == 0
           && smbus (fd, I2C_SMBUS_READ, 0x43, I2C_SMBUS_BYTE_DATA, &data) && (data.byte & 0xff) == 0x1c
           && smbus (fd, I2C_SMBUS_READ, 0x44, I2C_SMBUS_BYTE_DATA, &data) && (data.byte & 0xff) == 0x04)
    yes = TRUE;
  close (fd);
  return yes;
}

/* The SMBus of an Intel board, and on it only the places beside a module
 * the kernel already knows (its SPD at 0x50 to 0x53, DDR4): the lights of
 * that module answer eight places further. Nothing else is asked. */
static McLightPort *memory_look (const gchar *sys, const gchar *dev, gboolean *bus_there);

static McLightPort *
memory_scan (const gchar *sys, const gchar *dev, gboolean *bus_there)
{
  McLightPort *port;

  if (!memory_found.known)
    {
      port = memory_look (sys, dev, &memory_found.bus);
      memory_found.known = TRUE;
      memory_found.n_modules = port != NULL ? port->n_modules : 0;
      if (port != NULL)
        {
          memcpy (memory_found.modules, port->modules, sizeof port->modules);
          memory_found.node = g_strdup (port->node);
          g_free (port->id);
          g_free (port->label);
          g_free (port->node);
          g_free (port);
        }
    }
  *bus_there = memory_found.bus;
  if (memory_found.n_modules == 0)
    return NULL;
  port = g_new0 (McLightPort, 1);
  port->n_modules = memory_found.n_modules;
  memcpy (port->modules, memory_found.modules, sizeof port->modules);
  port->node = g_strdup (memory_found.node);
  return port;
}

/* One light for each module that answered, named by its place among the
 * four: "corsair-dimm/1" is the one whose SPD is at 0x50. */
static void
memory_ports (GPtrArray *ports, const gchar *sys, const gchar *dev)
{
  gboolean bus;
  McLightPort *found = memory_scan (sys, dev, &bus);
  guint n;

  for (n = 0; found != NULL && n < found->n_modules; n++)
    {
      McLightPort *port = g_new0 (McLightPort, 1);

      port->id = g_strdup_printf ("corsair-dimm/%d", found->modules[n] - 0x58 + 1);
      port->label = g_strdup_printf ("Corsair memory with lights, module %d", found->modules[n] - 0x58 + 1);
      port->node = g_strdup (found->node);
      port->channel = -1;
      port->modules[0] = found->modules[n];
      port->n_modules = 1;
      g_ptr_array_add (ports, port);
    }
  if (found != NULL)
    {
      g_free (found->node);
      g_free (found);
    }
}

static McLightPort *
memory_look (const gchar *sys, const gchar *dev, gboolean *bus_there)
{
  gchar *folder = g_build_filename (sys, "bus", "i2c", "devices", NULL);
  GDir *dir = g_dir_open (folder, 0, NULL);
  McLightPort *port = NULL;
  const gchar *name;

  *bus_there = FALSE;
  while (port == NULL && dir != NULL && (name = g_dir_read_name (dir)) != NULL)
    {
      gchar *path, *said = NULL, *node;
      guint8 places[4];
      guint n, spd = 0;

      if (!g_str_has_prefix (name, "i2c-"))
        continue;
      path = g_build_filename (folder, name, "name", NULL);
      if (g_file_get_contents (path, &said, NULL, NULL) && g_str_has_prefix (said, "SMBus I801"))
        {
          for (n = 0; n < 4; n++)
            {
              gchar *module = g_strdup_printf ("%s-005%u", name + strlen ("i2c-"), n);
              gchar *there = g_build_filename (folder, module, NULL);

              if (g_file_test (there, G_FILE_TEST_EXISTS))
                places[spd++] = 0x58 + n;
              g_free (there);
              g_free (module);
            }
          if (spd > 0)
            *bus_there = TRUE;
          node = g_build_filename (dev, name, NULL);
          if (spd > 0 && memory_wanted)
            {
              /* the kernel shows the bus as a file only with this module */
              if (!g_file_test (node, G_FILE_TEST_EXISTS) && g_getenv ("MANZOLO_COOLING_SYS") == NULL)
                {
                  gchar *argv[] = { "modprobe", "i2c-dev", NULL };

                  g_spawn_sync (NULL, argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                                NULL, NULL, NULL, NULL, NULL, NULL);
                  g_usleep (200000);
                }
              port = g_new0 (McLightPort, 1);
              for (n = 0; n < spd; n++)
                if (memory_answers (node, places[n]))
                  port->modules[port->n_modules++] = places[n];
              if (port->n_modules == 0)
                g_clear_pointer (&port, g_free);
              else
                {
                  port->id = g_strdup ("corsair-dimm");
                  port->label = g_strdup_printf ("Corsair memory with lights, %u modules", port->n_modules);
                  port->node = g_strdup (node);
                  port->channel = -1;
                }
            }
          g_free (node);
        }
      g_free (said);
      g_free (path);
    }
  if (dir != NULL)
    g_dir_close (dir);
  g_free (folder);
  return port;
}

void
mc_lights_memory_state (gboolean *bus, guint *modules)
{
  const gchar *sys = g_getenv ("MANZOLO_COOLING_SYS") != NULL ? g_getenv ("MANZOLO_COOLING_SYS") : "/sys";
  const gchar *dev = g_getenv ("MANZOLO_COOLING_DEV") != NULL ? g_getenv ("MANZOLO_COOLING_DEV") : "/dev";
  McLightPort *port = memory_scan (sys, dev, bus);

  *modules = port != NULL ? port->n_modules : 0;
  if (port != NULL)
    {
      g_free (port->node);
      g_free (port);
    }
}

static gchar *
value_of (const gchar *uevent, const gchar *key)
{
  gchar **lines = g_strsplit (uevent, "\n", -1), *found = NULL;
  guint i;

  for (i = 0; lines[i] != NULL && found == NULL; i++)
    if (g_str_has_prefix (lines[i], key) && lines[i][strlen (key)] == '=')
      found = g_strstrip (g_strdup (lines[i] + strlen (key) + 1));
  g_strfreev (lines);
  return found;
}

static gint
by_name (gconstpointer a, gconstpointer b)
{
  return strcmp (*(const gchar *const *) a, *(const gchar *const *) b);
}

GPtrArray *
mc_lights_scan (void)
{
  const gchar *sys = g_getenv ("MANZOLO_COOLING_SYS") != NULL ? g_getenv ("MANZOLO_COOLING_SYS") : "/sys";
  const gchar *dev = g_getenv ("MANZOLO_COOLING_DEV") != NULL ? g_getenv ("MANZOLO_COOLING_DEV") : "/dev";
  GPtrArray *ports = g_ptr_array_new_with_free_func (port_free);
  gchar *folder = g_build_filename (sys, "class", "hidraw", NULL);
  GDir *dir = g_dir_open (folder, 0, NULL);
  GPtrArray *names = g_ptr_array_new_with_free_func (g_free);
  const gchar *name;
  /* vendor 1b1c. The Commander Pro is the device the kernel reads the fans
   * from: the two talk on the same line, and a reading of the kernel may go
   * wrong in the moment a light is told. The speeds are not touched. */
  static const struct { const gchar *hid, *name, *label; } kinds[] = {
    { ":00001B1C:00000C0B", "corsair-lnp", "Corsair Lighting Node Pro" },
    { ":00001B1C:00000C10", "corsair-cpro", "Corsair Commander Pro" },
  };
  guint i, kind;
  gint channel;

  while (dir != NULL && (name = g_dir_read_name (dir)) != NULL)
    g_ptr_array_add (names, g_strdup (name));
  if (dir != NULL)
    g_dir_close (dir);
  /* always in the same order, whatever the folder says */
  g_ptr_array_sort (names, by_name);
  for (i = 0; i < names->len; i++)
    {
      gchar *path = g_build_filename (folder, names->pdata[i], "device", "uevent", NULL);
      gchar *uevent = NULL, *hid = NULL, *serial = NULL, *model = NULL;

      if (g_file_get_contents (path, &uevent, NULL, NULL))
        {
          hid = value_of (uevent, "HID_ID");
          serial = value_of (uevent, "HID_UNIQ");
          model = value_of (uevent, "HID_NAME");
        }
      for (kind = 0; hid != NULL && kind < G_N_ELEMENTS (kinds); kind++)
        if (g_str_has_suffix (hid, kinds[kind].hid))
          for (channel = 0; channel < 2; channel++)
            {
              McLightPort *port = g_new0 (McLightPort, 1);

              /* without a serial number the name is the kind alone: the
               * number of the file changes from a start to the next */
              if (serial != NULL && *serial != '\0')
                port->id = g_strdup_printf ("%s@%s/led%d", kinds[kind].name, serial, channel + 1);
              else
                port->id = g_strdup_printf ("%s/led%d", kinds[kind].name, channel + 1);
              port->label = g_strdup_printf ("%s, channel %d", model != NULL ? model : kinds[kind].label, channel + 1);
              port->node = g_build_filename (dev, names->pdata[i], NULL);
              port->channel = channel;
              g_ptr_array_add (ports, port);
            }
      g_free (model);
      g_free (serial);
      g_free (hid);
      g_free (uevent);
      g_free (path);
    }
  g_ptr_array_free (names, TRUE);
  g_free (folder);
  memory_ports (ports, sys, dev);
  return ports;
}

const McLightPort *
mc_lights_find (GPtrArray *ports, const gchar *id)
{
  guint i;

  for (i = 0; i < ports->len; i++)
    if (strcmp (((McLightPort *) ports->pdata[i])->id, id) == 0)
      return ports->pdata[i];
  return NULL;
}

/* One command: a report of 64 bytes, and the answer of the device read and
 * thrown away, so that it does not wait for us. A file that is no device
 * (a test) is only written to. */
static gboolean
send (gint fd, gboolean device, guint8 command, const guint8 *data, gsize length, GError **error)
{
  guint8 out[REPORT + 1] = { 0 }, in[REPORT];
  struct pollfd waiting = { fd, POLLIN, 0 };

  out[1] = command;
  memcpy (out + 2, data, MIN (length, REPORT - 1));
  if (write (fd, out, sizeof out) != sizeof out)
    {
      g_set_error (error, G_FILE_ERROR, g_file_error_from_errno (errno), "the device did not take the command: %s",
                   g_strerror (errno));
      return FALSE;
    }
  if (device && poll (&waiting, 1, 500) > 0)
    {
      gssize got = read (fd, in, sizeof in);

      (void) got;
    }
  return TRUE;
}

static guint8
crc8 (const guint8 *data, gsize length)
{
  guint8 crc = 0;
  gsize i;
  gint bit;

  for (i = 0; i < length; i++)
    {
      crc ^= data[i];
      for (bit = 0; bit < 8; bit++)
        crc = (crc & 0x80) != 0 ? (guint8) ((crc << 1) ^ 0x07) : (guint8) (crc << 1);
    }
  return crc;
}

/* What the modules of memory call the effects, in the order of
 * mc_light_modes (0xff: they have no such effect), and the direction each is
 * given. The values are those the OpenRGB project documents for the Corsair
 * DRAM controller; the speeds there go the other way round (0 is slow). */
static const guint8 memory_codes[] = { 0x10, 0x10, 0x03, 0x00, 0x01, 0x04, 0x05, 0x07, 0xff, 0x09 };
static const guint8 memory_directions[] = { 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x03, 0x03, 0x00, 0x03 };

gboolean
mc_light_memory_can (gint mode)
{
  return mode >= 0 && mode < (gint) G_N_ELEMENTS (memory_codes) && memory_codes[mode] != 0xff;
}

static gboolean memory_only_changed = FALSE;

static gchar *
memory_state_path (void)
{
  const gchar *folder = g_getenv ("MANZOLO_COOLING_STATE") != NULL ? g_getenv ("MANZOLO_COOLING_STATE") : "/var/lib/manzolo-cooling";

  return g_build_filename (folder, "memory-lights", NULL);
}

/* What was saved last in the module at that place, as text; NULL when
 * nothing is known. What a module holds cannot be read without harm (the
 * reading leaves its lights dark), so it is remembered here. */
static gchar *
memory_saved (guint8 place)
{
  GKeyFile *file = g_key_file_new ();
  gchar *path = memory_state_path (), *key = g_strdup_printf ("0x%02x", place), *value = NULL;

  if (g_key_file_load_from_file (file, path, G_KEY_FILE_NONE, NULL))
    value = g_key_file_get_string (file, "saved", key, NULL);
  g_free (key);
  g_free (path);
  g_key_file_free (file);
  return value;
}

static void
memory_remember (guint8 place, const gchar *value)
{
  GKeyFile *file = g_key_file_new ();
  gchar *path = memory_state_path (), *key = g_strdup_printf ("0x%02x", place), *folder = g_path_get_dirname (path);

  g_key_file_load_from_file (file, path, G_KEY_FILE_NONE, NULL);
  g_key_file_set_string (file, "saved", key, value);
  g_mkdir_with_parents (folder, 0755);
  g_key_file_save_to_file (file, path, NULL);
  g_free (folder);
  g_free (key);
  g_free (path);
  g_key_file_free (file);
}

static gboolean
memory_byte (gint fd, guint8 command, guint8 value)
{
  union i2c_smbus_data data;

  data.byte = value;
  return smbus (fd, I2C_SMBUS_WRITE, command, I2C_SMBUS_BYTE_DATA, &data);
}

/* One of the two things a module keeps (1: the effect, 2: the colour of
 * each light): the bytes one by one, the checksum the module made of them
 * read back, and only then the word to keep them. While it keeps them the
 * module does not answer for a moment. A file that is no device (a test)
 * gets the place, which of the two, and the bytes. */
static gboolean
memory_save (gint fd, gboolean device, guint8 place, guint8 which, const guint8 *bytes, gsize length, GError **error)
{
  union i2c_smbus_data data;
  gboolean ok;
  gsize i;
  gint tries;

  if (!device)
    {
      guint8 head[2] = { place, which };

      ok = write (fd, head, sizeof head) == sizeof head && write (fd, bytes, length) == (gssize) length;
    }
  else
    {
      ok = ioctl (fd, I2C_SLAVE, place) == 0 && memory_byte (fd, 0x0b, 0x00) && memory_byte (fd, 0x21, 0x00);
      for (i = 0; ok && i < length; i++)
        ok = memory_byte (fd, 0x20, bytes[i]);
      ok = ok && smbus (fd, I2C_SMBUS_READ, 0x42, I2C_SMBUS_BYTE_DATA, &data);
      if (ok && (data.byte & 0xff) != crc8 (bytes, length))
        {
          g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_IO, "the module at 0x%02x did not hear the bytes as they were sent: nothing was saved", place);
          return FALSE;
        }
      ok = ok && memory_byte (fd, 0x82, which);
      /* busy (a bit of 0x30), or silent, while it keeps them */
      for (tries = 0; ok && tries < 40; tries++)
        {
          g_usleep (50000);
          if (smbus (fd, I2C_SMBUS_READ, 0x30, I2C_SMBUS_BYTE_DATA, &data) && (data.byte & 0x08) == 0)
            break;
        }
    }
  if (!ok && error != NULL && *error == NULL)
    g_set_error (error, G_FILE_ERROR, g_file_error_from_errno (errno), "the module at 0x%02x did not take the effect: %s",
                 place, g_strerror (errno));
  return ok;
}

/* The memory: the effect is saved in the module, which then runs it by
 * itself, also at the next start and under another system. So it is written
 * only when it is not what was saved last. "Off" is a fixed black. The
 * brightness goes with the effect; the one a module keeps apart, which
 * another program may have left at nothing, is not known how to tell. */
static gboolean
memory_apply (const McLightPort *port, const McLight *light, GError **error)
{
  guint8 effect[20] = { 0 }, colours[40];
  GString *text = g_string_new (NULL);
  struct stat what;
  gboolean device, ok = TRUE, fixed = light->mode <= 1;
  guint n, led;
  gint fd;

  if (!mc_light_memory_can (light->mode))
    {
      g_string_free (text, TRUE);
      g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_INVAL, "the memory has no such effect");
      return FALSE;
    }
  effect[0] = memory_codes[light->mode];
  effect[1] = (guint8) (2 - light->speed);
  effect[2] = 0x01;                          /* the colours given, not some of its own */
  effect[3] = memory_directions[light->mode];
  /* The brightness is in the colours. The fourth byte of each colour was
   * taken for it, and four modules with the rainbow at 0x30, 0x33, 0xdb and
   * 0xe0 were seen all alike: the module does not go by it. So an effect
   * with no colours of ours (the rainbow) has no brightness to give. */
  for (n = 0; n < 3; n++)
    {
      effect[4 + n] = (guint8) (light->color[n] * light->brightness / 100);
      effect[8 + n] = (guint8) (light->color2[n] * light->brightness / 100);
    }
  effect[7] = 0xff;
  effect[11] = 0xff;
  for (led = 0; led < 10; led++)
    {
      for (n = 0; n < 3; n++)
        colours[led * 4 + n] = light->mode == 0 ? 0 : (guint8) (light->color[n] * light->brightness / 100);
      colours[led * 4 + 3] = 0xff;
    }
  if (fixed)
    {
      /* one colour: it is in the colours of the lights, not in the effect */
      memset (effect + 4, 0, 3);
      memcpy (effect + 4, colours, 3);
      effect[7] = 0xff;
      memset (effect + 8, 0, 3);
      effect[11] = 0xff;
    }
  for (n = 0; n < sizeof effect; n++)
    g_string_append_printf (text, "%02x", effect[n]);
  for (n = 0; fixed && n < sizeof colours; n++)
    g_string_append_printf (text, "%02x", colours[n]);

  fd = open (port->node, O_RDWR | O_APPEND | O_CLOEXEC);
  if (fd < 0)
    {
      g_string_free (text, TRUE);
      g_set_error (error, G_FILE_ERROR, g_file_error_from_errno (errno), "%s: %s", port->node, g_strerror (errno));
      return FALSE;
    }
  device = fstat (fd, &what) == 0 && S_ISCHR (what.st_mode);
  for (n = 0; ok && n < port->n_modules; n++)
    {
      gchar *before = memory_saved (port->modules[n]);

      if (!memory_only_changed || g_strcmp0 (before, text->str) != 0)
        {
          ok = (!fixed || memory_save (fd, device, port->modules[n], 2, colours, sizeof colours, error))
               && memory_save (fd, device, port->modules[n], 1, effect, sizeof effect, error);
          if (ok)
            memory_remember (port->modules[n], text->str);
        }
      g_free (before);
    }
  close (fd);
  g_string_free (text, TRUE);
  return ok;
}

gboolean
mc_light_apply (const McLightPort *port, const McLight *light, GError **error)
{
  guint8 channel = port->channel, effect[14], state[2] = { channel, 0x01 }, commit = 0xff;
  /* the device keeps a brightness of its own, which another program may
   * have left at nothing: an effect alone would then show no light */
  guint8 brightness[2] = { channel, light->brightness };
  guint colours = mode_colours[light->mode], used = 8, dim;
  struct stat what;
  gboolean device, ok;
  gint fd;

  if (port->channel < 0)
    return memory_apply (port, light, error);
  fd = open (port->node, O_RDWR | O_APPEND | O_CLOEXEC);
  if (fd < 0)
    {
      g_set_error (error, G_FILE_ERROR, g_file_error_from_errno (errno), "%s: %s", port->node, g_strerror (errno));
      return FALSE;
    }
  device = fstat (fd, &what) == 0 && S_ISCHR (what.st_mode);

  effect[0] = channel;
  effect[1] = 0;                           /* from the first light */
  effect[2] = light->leds;
  effect[3] = mode_codes[light->mode];
  effect[4] = light->speed;
  effect[5] = 0x01;                        /* forward */
  effect[6] = light->mode != 0 && colours == 0 ? 0x01 : 0x00;   /* colours of its own */
  effect[7] = 0xff;
  /* An effect with colours of ours is dimmed in the colours: the device was
   * seen to take its own brightness as on or off, 5 looking the same as 100.
   * It is then told "full". An effect with colours of its own (the rainbow)
   * has only that brightness to go by. */
  if (colours >= 1 && light->brightness > 0)
    brightness[1] = 100;
  if (colours >= 1)
    {
      for (dim = 0; dim < 3; dim++)
        effect[used + dim] = (guint8) (light->color[dim] * light->brightness / 100);
      used += 3;
    }
  if (colours >= 2)
    {
      for (dim = 0; dim < 3; dim++)
        effect[used + dim] = (guint8) (light->color2[dim] * light->brightness / 100);
      used += 3;
    }

  ok = send (fd, device, 0x37, &channel, 1, error)      /* the channel as new */
       && send (fd, device, 0x34, &channel, 1, error)   /* an effect begins */
       && send (fd, device, 0x38, state, 2, error)      /* run by the device */
       && send (fd, device, 0x35, effect, used, error)
       && send (fd, device, 0x39, brightness, 2, error)
       && send (fd, device, 0x33, &commit, 1, error);
  close (fd);
  return ok;
}

void
mc_lights_apply_all (const McConfig *config)
{
  GPtrArray *ports;
  guint i;

  mc_lights_memory (config->memory_lights);
  if (config->lights->len == 0)
    return;
  ports = mc_lights_scan ();
  for (i = 0; i < config->lights->len; i++)
    {
      const McLight *light = config->lights->pdata[i];
      const McLightPort *port = mc_lights_find (ports, light->id);
      GError *error = NULL;

      if (light->mode < 0)
        continue;     /* only a name */
      if (port == NULL && g_str_has_prefix (light->id, "corsair-dimm/") && !config->memory_lights)
        continue;     /* not looked for any more */
      if (port == NULL)
        mc_log ("light %s: not found", light->id);
      else
        {
          McLight dark = *light;
          gboolean done;

          /* all of them off: dark now, and what each was given is kept */
          dark.mode = 0;
          /* the memory keeps what it was told: not written again when it is the same */
          memory_only_changed = TRUE;
          done = mc_light_apply (port, config->lights_off ? &dark : light, &error);
          memory_only_changed = FALSE;
          if (!done)
            {
              mc_log ("light %s: %s", light->id, error->message);
              g_clear_error (&error);
            }
        }
    }
  g_ptr_array_free (ports, TRUE);
}
