/* client.c - the panel asking the regulator. */
#include "client.h"

#include <gio/gunixsocketaddress.h>
#include <string.h>

#include "control.h"
#include "engine.h"
#include "inventory.h"

#define DEFAULT_SOCKET "/run/manzolo-cooling/socket"

struct _McClient
{
  gchar             *path;
  GSocketConnection *connection;
  GDataInputStream  *lines;
  McEngine          *watcher;   /* with no regulator: a look from here, that writes nothing */
  gboolean           watching;
};

McClient *
mc_client_new (const gchar *socket_path)
{
  McClient *client = g_new0 (McClient, 1);
  const gchar *told = g_getenv ("MANZOLO_COOLING_SOCKET");

  client->path = g_strdup (socket_path != NULL ? socket_path : told != NULL ? told : DEFAULT_SOCKET);
  return client;
}

static void
hang_up (McClient *client)
{
  if (client->connection != NULL)
    g_io_stream_close (G_IO_STREAM (client->connection), NULL, NULL);
  g_clear_object (&client->lines);
  g_clear_object (&client->connection);
}

void
mc_client_free (McClient *client)
{
  if (client == NULL)
    return;
  hang_up (client);
  g_clear_pointer (&client->watcher, mc_engine_free);
  g_free (client->path);
  g_free (client);
}

static gboolean
call (McClient *client, GError **error)
{
  GSocketClient *maker;
  GSocketAddress *address;

  if (client->connection != NULL)
    return TRUE;
  maker = g_socket_client_new ();
  g_socket_client_set_timeout (maker, 2);
  address = g_unix_socket_address_new (client->path);
  client->connection = g_socket_client_connect (maker, G_SOCKET_CONNECTABLE (address), NULL, error);
  g_object_unref (address);
  g_object_unref (maker);
  if (client->connection == NULL)
    return FALSE;
  client->lines = g_data_input_stream_new (g_io_stream_get_input_stream (G_IO_STREAM (client->connection)));
  g_filter_input_stream_set_close_base_stream (G_FILTER_INPUT_STREAM (client->lines), FALSE);
  return TRUE;
}

gboolean
mc_client_watching (McClient *client)
{
  return client->watching;
}

/* The machine looked at from here: an engine with nothing to drive, that
 * only says what it would do, asked as one who may not change anything. */
static gchar *
look (McClient *client, const gchar *line)
{
  gint64 now = g_get_monotonic_time () / G_USEC_PER_SEC;

  if (client->watcher == NULL)
    {
      McConfig *config = mc_config_parse ("[daemon]\nprofile=balanced\ninterval=5\nfailsafe=60\n"
                                          "down-deadband=5\ndown-delay=30\n", NULL);

      if (config == NULL)
        return NULL;
      mc_log_quiet (TRUE);
      client->watcher = mc_engine_new (config, g_getenv ("MANZOLO_COOLING_HWMON"), TRUE);
    }
  mc_engine_tick (client->watcher, now);
  return mc_command (client->watcher, NULL, line, FALSE, now);
}

static gchar *
ask_regulator (McClient *client, const gchar *line, GError **error)
{
  GString *answer;
  gchar *out, *got;

  if (!call (client, error))
    return NULL;
  out = g_strconcat (line, "\n", NULL);
  if (!g_output_stream_write_all (g_io_stream_get_output_stream (G_IO_STREAM (client->connection)),
                                  out, strlen (out), NULL, NULL, error))
    {
      g_free (out);
      hang_up (client);
      return NULL;
    }
  g_free (out);

  answer = g_string_new (NULL);
  for (;;)
    {
      got = g_data_input_stream_read_line_utf8 (client->lines, NULL, NULL, error);
      if (got == NULL)
        {
          /* it went away in the middle of the answer */
          if (error != NULL && *error == NULL)
            g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_CLOSED, "the regulator hung up");
          g_string_free (answer, TRUE);
          hang_up (client);
          return NULL;
        }
      if (strcmp (got, ".") == 0)
        {
          g_free (got);
          break;
        }
      g_string_append (answer, got);
      g_string_append_c (answer, '\n');
      g_free (got);
    }
  return g_string_free (answer, FALSE);
}

gchar *
mc_client_ask (McClient *client, const gchar *line, GError **error)
{
  GError *why = NULL;
  gboolean was_open = client->connection != NULL;
  gchar *answer = ask_regulator (client, line, &why);

  /* a line left open that the regulator has closed meanwhile is not a
   * regulator that is gone: it is called once more */
  if (answer == NULL && was_open)
    {
      g_clear_error (&why);
      answer = ask_regulator (client, line, &why);
    }

  if (answer != NULL)
    {
      /* the regulator is there: the look from here is of no use */
      client->watching = FALSE;
      g_clear_pointer (&client->watcher, mc_engine_free);
      return answer;
    }
  if (strcmp (line, "status") == 0 || strcmp (line, "history") == 0)
    answer = look (client, line);
  if (answer != NULL)
    {
      g_clear_error (&why);
      client->watching = TRUE;
    }
  else
    g_propagate_error (error, why);
  return answer;
}
