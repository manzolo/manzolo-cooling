/* lights.c - see lights.h. */
#include "lights.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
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

gboolean
mc_light_apply (const McLightPort *port, const McLight *light, GError **error)
{
  guint8 channel = port->channel, effect[14], state[2] = { channel, 0x01 }, commit = 0xff;
  /* the device keeps a brightness of its own, which another program may
   * have left at nothing: an effect alone would then show no light */
  guint8 brightness[2] = { channel, light->brightness };
  guint colours = mode_colours[light->mode], used = 8;
  struct stat what;
  gboolean device, ok;
  gint fd = open (port->node, O_RDWR | O_APPEND | O_CLOEXEC);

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
  if (colours >= 1)
    {
      memcpy (effect + used, light->color, 3);
      used += 3;
    }
  if (colours >= 2)
    {
      memcpy (effect + used, light->color2, 3);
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
      if (port == NULL)
        mc_log ("light %s: not found", light->id);
      else if (!mc_light_apply (port, light, &error))
        {
          mc_log ("light %s: %s", light->id, error->message);
          g_clear_error (&error);
        }
    }
  g_ptr_array_free (ports, TRUE);
}
