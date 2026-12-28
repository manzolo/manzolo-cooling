/* coolingd.c - manzolo-coolingd, the regulator as a service: it runs as
 * root from boot, with or without the panel. */
#include <gio/gio.h>
#include <gio/gunixsocketaddress.h>
#include <glib-unix.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <grp.h>
#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "control.h"
#include "lights.h"
#include "setup.h"

#define DEFAULT_CONFIG "/etc/manzolo-cooling.conf"
#define DEFAULT_SOCKET "/run/manzolo-cooling/socket"

static McEngine *engine;
static GMainLoop *loop;
static gchar *config_path;

/* What sd_notify does, without the library: one datagram to systemd. */
static void
notify (const gchar *state)
{
  const gchar *path = g_getenv ("NOTIFY_SOCKET");
  struct sockaddr_un address;
  gsize length;
  gint fd;

  if (path == NULL || (*path != '/' && *path != '@') || strlen (path) >= sizeof address.sun_path)
    return;
  fd = socket (AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
  if (fd < 0)
    return;
  memset (&address, 0, sizeof address);
  address.sun_family = AF_UNIX;
  length = strlen (path);
  memcpy (address.sun_path, path, length);
  if (*path == '@')
    address.sun_path[0] = '\0';
  if (sendto (fd, state, strlen (state), MSG_NOSIGNAL, (struct sockaddr *) &address,
              (socklen_t) (G_STRUCT_OFFSET (struct sockaddr_un, sun_path) + length)) < 0)
    { /* systemd is not listening: nothing to do about it */ }
  close (fd);
}

/* The configuration of the file. NULL and an error when the file is wrong,
 * and when there is none: a regulator does not drive the fans and the pump
 * of a machine nobody has described. Only who asks what it would do
 * (`draft`) gets the one made up for this machine, which writes nothing. */
static McConfig *
load_config (const gchar *hwmon_root, gboolean draft, gboolean *made_up, GError **error)
{
  McInventory *inventory;
  McConfig *config;
  gchar *text;

  *made_up = FALSE;
  if (g_file_test (config_path, G_FILE_TEST_EXISTS))
    return mc_config_load (config_path, error);
  if (!draft)
    {
      g_set_error_literal (error, G_FILE_ERROR, G_FILE_ERROR_NOENT,
                           "there is no such file, and without it no fan is touched. Write one for this machine, "
                           "read it, say which channel is a pump, then start again:\n"
                           "  manzolo-coolingd --print-config | sudo tee /etc/manzolo-cooling.conf");
      return NULL;
    }
  inventory = mc_inventory_scan (hwmon_root);
  text = mc_config_default_text (inventory);
  config = mc_config_parse (text, error);
  g_free (text);
  mc_inventory_free (inventory);
  *made_up = TRUE;
  return config;
}

static gboolean
on_tick (gpointer data)
{
  gint64 now = g_get_monotonic_time () / G_USEC_PER_SEC;

  mc_engine_tick (engine, now);
  mc_control_after_tick (engine, config_path, now);
  notify ("WATCHDOG=1");
  return G_SOURCE_CONTINUE;
}

static gboolean
on_leave (gpointer data)
{
  g_main_loop_quit (loop);
  return G_SOURCE_REMOVE;
}

static guint tick_source;

/* ---- the panel: a socket anyone can ask, and some can tell ---- */

typedef struct
{
  GSocketConnection *connection;
  GDataInputStream  *lines;
  gboolean           may_write;
} Peer;

/* Root, who runs the regulator, and who could become root anyway. */
static gboolean
may_write (uid_t uid)
{
  static const gchar *const groups[] = { "sudo", "wheel", "manzolo-cooling", NULL };
  struct passwd *user;
  gid_t list[128];
  gint count = G_N_ELEMENTS (list), i, j;

  if (uid == 0 || uid == geteuid ())
    return TRUE;
  user = getpwuid (uid);
  if (user == NULL || getgrouplist (user->pw_name, user->pw_gid, list, &count) < 0)
    return FALSE;
  for (i = 0; i < count; i++)
    {
      struct group *group = getgrgid (list[i]);

      for (j = 0; group != NULL && groups[j] != NULL; j++)
        if (strcmp (group->gr_name, groups[j]) == 0)
          return TRUE;
    }
  return FALSE;
}

static void
peer_free (Peer *peer)
{
  g_io_stream_close (G_IO_STREAM (peer->connection), NULL, NULL);
  g_object_unref (peer->lines);
  g_object_unref (peer->connection);
  g_free (peer);
}

static void
on_line (GObject *source, GAsyncResult *result, gpointer data)
{
  Peer *peer = data;
  gchar *line = g_data_input_stream_read_line_finish_utf8 (peer->lines, result, NULL, NULL);
  gchar *answer, *whole;
  gboolean sent;

  if (line == NULL || strlen (line) > 200)
    {
      g_free (line);
      peer_free (peer);
      return;
    }
  answer = mc_command (engine, config_path, line, peer->may_write, g_get_monotonic_time () / G_USEC_PER_SEC);
  /* a line with a point alone ends every answer */
  whole = g_strconcat (answer, g_str_has_suffix (answer, "\n") ? "" : "\n", ".\n", NULL);
  sent = g_output_stream_write_all (g_io_stream_get_output_stream (G_IO_STREAM (peer->connection)),
                                    whole, strlen (whole), NULL, NULL, NULL);
  g_free (whole);
  g_free (answer);
  g_free (line);
  if (!sent)
    {
      peer_free (peer);
      return;
    }
  g_data_input_stream_read_line_async (peer->lines, G_PRIORITY_DEFAULT, NULL, on_line, peer);
}

static gboolean
on_incoming (GSocketService *service, GSocketConnection *connection, GObject *source, gpointer data)
{
  GSocket *socket = g_socket_connection_get_socket (connection);
  GCredentials *who = g_socket_get_credentials (socket, NULL);
  Peer *peer = g_new0 (Peer, 1);

  /* a panel that stops reading must not stop the regulator */
  g_socket_set_timeout (socket, 2);
  peer->connection = g_object_ref (connection);
  peer->lines = g_data_input_stream_new (g_io_stream_get_input_stream (G_IO_STREAM (connection)));
  g_filter_input_stream_set_close_base_stream (G_FILTER_INPUT_STREAM (peer->lines), FALSE);
  peer->may_write = who != NULL && may_write (g_credentials_get_unix_user (who, NULL));
  g_clear_object (&who);
  g_data_input_stream_read_line_async (peer->lines, G_PRIORITY_DEFAULT, NULL, on_line, peer);
  return TRUE;
}

static GSocketService *
listen_on (const gchar *path)
{
  GSocketService *service = g_socket_service_new ();
  GSocketAddress *address = g_unix_socket_address_new (path);
  gchar *folder = g_path_get_dirname (path);
  GError *error = NULL;

  g_mkdir_with_parents (folder, 0755);
  g_free (folder);
  g_unlink (path);
  if (!g_socket_listener_add_address (G_SOCKET_LISTENER (service), address, G_SOCKET_TYPE_STREAM,
                                      G_SOCKET_PROTOCOL_DEFAULT, NULL, NULL, &error))
    {
      /* the fans are regulated all the same: only the panel will not find us */
      mc_log ("%s: %s; no panel can connect", path, error->message);
      g_clear_error (&error);
      g_clear_object (&service);
    }
  else
    {
      /* anyone may ask; who may tell is decided connection by connection */
      g_chmod (path, 0666);
      g_signal_connect (service, "incoming", G_CALLBACK (on_incoming), NULL);
    }
  g_object_unref (address);
  return service;
}

static gboolean
on_reload (gpointer data)
{
  const gchar *hwmon_root = data;
  GError *error = NULL;
  gboolean made_up;
  McConfig *config = load_config (hwmon_root, FALSE, &made_up, &error);

  if (config == NULL)
    {
      /* a wrong file, or one taken away, does not stop a regulator that works */
      mc_log ("%s: %s; the configuration of before stays", config_path, error->message);
      g_clear_error (&error);
      return G_SOURCE_CONTINUE;
    }
  mc_engine_set_config (engine, config);
  mc_lights_apply_all (config);
  mc_log ("configuration read again: %u channels, %u curves", config->channels->len, config->curves->len);
  g_source_remove (tick_source);
  tick_source = g_timeout_add_seconds (config->interval, on_tick, NULL);
  on_tick (NULL);
  return G_SOURCE_CONTINUE;
}

static void
list (const gchar *hwmon_root)
{
  McInventory *inventory = mc_inventory_scan (hwmon_root);
  guint i;

  g_print ("Sensors\n");
  for (i = 0; i < inventory->sensors->len; i++)
    {
      McSensor *sensor = inventory->sensors->pdata[i];
      gdouble celsius;

      if (mc_sensor_read (sensor, &celsius))
        g_print ("  %-34s %6.1f °C  %s\n", sensor->id, celsius, sensor->label != NULL ? sensor->label : "");
      else
        g_print ("  %-34s      -     %s\n", sensor->id, sensor->label != NULL ? sensor->label : "");
    }
  g_print ("Fans that can be driven\n");
  for (i = 0; i < inventory->fans->len; i++)
    {
      McFan *fan = inventory->fans->pdata[i];
      gint percent = -1, rpm = -1, enable = mc_fan_enable (fan);

      mc_fan_get (fan, &percent);
      mc_fan_rpm (fan, &rpm);
      g_print ("  %-34s %3d %%  %5d rpm  %s%s\n", fan->id, percent, rpm,
               fan->label != NULL ? fan->label : "",
               enable >= 0 && enable != 1 ? "  (driven by the firmware)" : "");
    }
  {
    GPtrArray *ports = mc_lights_scan ();
    guint n;

    if (ports->len > 0)
      g_print ("\nLights\n");
    for (n = 0; n < ports->len; n++)
      g_print ("  %-36s %s\n", ((McLightPort *) ports->pdata[n])->id, ((McLightPort *) ports->pdata[n])->label);
    g_ptr_array_free (ports, TRUE);
  }
  mc_inventory_free (inventory);
}

int
main (int argc, char **argv)
{
  gchar *hwmon_root = NULL, *socket_path = NULL;
  GSocketService *service;
  gboolean want_list = FALSE, want_default = FALSE, want_check = FALSE;
  gboolean want_failsafe = FALSE, want_version = FALSE, dry = FALSE, made_up = FALSE;
  gboolean want_setup = FALSE;
  GOptionEntry entries[] = {
    { "config", 'c', 0, G_OPTION_ARG_FILENAME, &config_path, "The configuration (default " DEFAULT_CONFIG ")", "FILE" },
    { "hwmon-root", 0, 0, G_OPTION_ARG_FILENAME, &hwmon_root, "Where the sensors are (default /sys/class/hwmon)", "DIR" },
    { "socket", 0, 0, G_OPTION_ARG_FILENAME, &socket_path, "Where the panel finds the regulator (default " DEFAULT_SOCKET ")", "FILE" },
    { "list", 'l', 0, G_OPTION_ARG_NONE, &want_list, "Show the sensors and the fans of this machine, and leave", NULL },
    { "print-config", 0, 0, G_OPTION_ARG_NONE, &want_default, "Write a configuration for this machine, and leave", NULL },
    { "check", 0, 0, G_OPTION_ARG_NONE, &want_check, "Say whether the configuration is right, and leave", NULL },
    { "dry-run", 'n', 0, G_OPTION_ARG_NONE, &dry, "Say what would be done, write nothing", NULL },
    { "failsafe", 0, 0, G_OPTION_ARG_NONE, &want_failsafe, "Put the fans at the safe speed, and leave", NULL },
    { "setup", 0, 0, G_OPTION_ARG_NONE, &want_setup,
      "Do one thing of the system and leave: regulator-on, regulator-off, module-on NAME, module-off NAME", NULL },
    { "version", 0, 0, G_OPTION_ARG_NONE, &want_version, "Show the version, and leave", NULL },
    { NULL }
  };
  GOptionContext *context = g_option_context_new ("- fan and pump regulator");
  GError *error = NULL;
  McConfig *config;

  g_option_context_add_main_entries (context, entries, NULL);
  if (!g_option_context_parse (context, &argc, &argv, &error))
    {
      g_printerr ("%s\n", error->message);
      return 2;
    }
  g_option_context_free (context);
  if (config_path == NULL)
    config_path = g_strdup (DEFAULT_CONFIG);

  if (want_version)
    {
      g_print ("manzolo-coolingd %s\n", APP_VERSION);
      return 0;
    }
  if (want_setup)
    {
      /* what the panel asks an administrator: see setup.h */
      GString *said = g_string_new (NULL);
      gint status = mc_setup (argc > 1 ? argv[1] : NULL, argc > 2 ? argv[2] : NULL, hwmon_root, config_path, said);

      if (argc > 3)
        status = 2;
      if (said->len > 0)
        g_printerr ("%s\n", said->str);
      g_string_free (said, TRUE);
      return status;
    }
  if (want_list)
    {
      list (hwmon_root);
      return 0;
    }
  if (want_default)
    {
      McInventory *inventory = mc_inventory_scan (hwmon_root);
      gchar *text = mc_config_default_text (inventory);

      g_print ("%s", text);
      g_free (text);
      mc_inventory_free (inventory);
      return 0;
    }

  config = load_config (hwmon_root, dry || want_check, &made_up, &error);
  if (want_failsafe)
    {
      /* with a wrong file too: this is the last thing that is done. With
       * no file the regulator never drove anything: nothing to leave safe. */
      g_clear_error (&error);
      if (g_file_test (config_path, G_FILE_TEST_EXISTS))
        mc_failsafe_now (config, hwmon_root);
      return 0;
    }
  if (config == NULL)
    {
      gboolean none = g_error_matches (error, G_FILE_ERROR, G_FILE_ERROR_NOENT);

      g_printerr ("%s: %s\n", config_path, error->message);
      /* 78, "configuration error": the service is told not to try again */
      return none ? 78 : 1;
    }
  if (want_check)
    {
      McInventory *inventory = mc_inventory_scan (hwmon_root);
      gint missing = 0;
      guint i, j;

      for (i = 0; i < config->channels->len; i++)
        {
          McChannel *channel = config->channels->pdata[i];

          if (mc_inventory_fan (inventory, channel->id) == NULL)
            {
              g_print ("channel %s: this machine has no such fan\n", channel->id);
              missing++;
            }
        }
      for (i = 0; i < config->curves->len; i++)
        {
          McCurve *curve = config->curves->pdata[i];

          for (j = 0; curve->sensors[j] != NULL; j++)
            if (mc_inventory_sensor (inventory, curve->sensors[j]) == NULL)
              {
                g_print ("curve %s: this machine has no sensor %s\n", curve->name, curve->sensors[j]);
                missing++;
              }
        }
      g_print ("%s: %u channels, %u curves, %s\n", made_up ? "no file, a draft for this machine" : config_path,
               config->channels->len, config->curves->len, missing == 0 ? "all found" : "something is missing");
      return missing == 0 ? 0 : 1;
    }

  mc_log ("manzolo-coolingd %s: %s, %u channels, %u curves%s", APP_VERSION,
          made_up ? "no configuration file, a draft for this machine" : config_path,
          config->channels->len, config->curves->len, dry ? ", dry run" : "");
  engine = mc_engine_new (config, hwmon_root, dry);
  /* the lights forget what they were told when the power goes */
  if (!dry)
    mc_lights_apply_all (config);
  loop = g_main_loop_new (NULL, FALSE);
  g_unix_signal_add (SIGTERM, on_leave, NULL);
  g_unix_signal_add (SIGINT, on_leave, NULL);
  g_unix_signal_add (SIGHUP, on_reload, hwmon_root);
  on_tick (NULL);
  tick_source = g_timeout_add_seconds (config->interval, on_tick, NULL);
  service = listen_on (socket_path != NULL ? socket_path : DEFAULT_SOCKET);
  notify ("READY=1");
  g_main_loop_run (loop);

  notify ("STOPPING=1");
  if (service != NULL)
    {
      g_socket_service_stop (service);
      g_unlink (socket_path != NULL ? socket_path : DEFAULT_SOCKET);
    }
  mc_engine_failsafe (engine);
  mc_engine_free (engine);
  g_main_loop_unref (loop);
  return 0;
}
