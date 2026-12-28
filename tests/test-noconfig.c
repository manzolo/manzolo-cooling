/* test-noconfig.c - the real regulator on a machine nobody has described:
 * with no configuration file it does not start, and touches no fan, not
 * even on its way out. DAEMON is the program to try. */
#include <glib.h>
#include <glib/gstdio.h>
#include <string.h>
#include <sys/wait.h>

#include "fake.h"

static gint
run (const gchar *root, const gchar *option, gchar **said)
{
  gchar *conf = g_build_filename (root, "no-such.conf", NULL), *socket = g_build_filename (root, "socket", NULL);
  gchar *argv[] = { "timeout", "5", (gchar *) g_getenv ("DAEMON"), "--hwmon-root", (gchar *) root, "--config", conf,
                    "--socket", socket, (gchar *) option, NULL };
  gint status = -1;

  g_assert_true (g_spawn_sync (NULL, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, said, &status, NULL));
  g_free (conf);
  g_free (socket);
  return WIFEXITED (status) ? WEXITSTATUS (status) : -1;
}

int
main (void)
{
  gchar *root = fake_machine (), *said = NULL;

  g_assert_nonnull (g_getenv ("DAEMON"));

  /* it leaves at once, with the status that tells systemd not to try again,
   * and says how a configuration is made */
  g_assert_cmpint (run (root, NULL, &said), ==, 78);
  g_assert_nonnull (strstr (said, "--print-config"));
  g_free (said);
  /* no fan was given a speed: the controller, the pump, the board */
  g_assert_cmpint (fake_get (root, "hwmon4", "pwm1"), ==, 51);
  g_assert_cmpint (fake_get (root, "hwmon4", "pwm6"), ==, 51);
  g_assert_cmpint (fake_get (root, "hwmon7", "pwm3"), ==, 70);
  g_assert_cmpint (fake_get (root, "hwmon7", "pwm3_enable"), ==, 5);

  /* nor by the last word of the service, which runs after any stop */
  g_assert_cmpint (run (root, "--failsafe", NULL), ==, 0);
  g_assert_cmpint (fake_get (root, "hwmon4", "pwm1"), ==, 51);
  g_assert_cmpint (fake_get (root, "hwmon4", "pwm6"), ==, 51);
  g_assert_cmpint (fake_get (root, "hwmon7", "pwm3"), ==, 70);

  /* what it would do can still be asked, and writes nothing */
  g_assert_cmpint (run (root, "--check", NULL), ==, 0);
  g_assert_cmpint (fake_get (root, "hwmon4", "pwm6"), ==, 51);

  fake_remove (root);
  g_free (root);
  return 0;
}
