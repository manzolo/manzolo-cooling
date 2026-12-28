/* test-setup.c - what an administrator is asked to do from the panel: the
 * commands it would run and the files it writes, on a machine made of
 * files. Nothing of this computer is touched. */
#include <glib.h>
#include <glib/gstdio.h>
#include <string.h>

#include "config.h"
#include "fake.h"
#include "setup.h"

static gchar *dir, *conf, *module_conf;

static gint
setup (const gchar *root, const gchar *action, const gchar *argument)
{
  GString *said = g_string_new (NULL);
  gint status = mc_setup (action, argument, root, conf, said);

  /* who fails says why */
  g_assert_true (status == 0 || said->len > 0);
  g_string_free (said, TRUE);
  return status;
}

static gchar *
commands (void)
{
  gchar *path = g_build_filename (dir, "commands", NULL), *text = NULL;

  g_file_get_contents (path, &text, NULL, NULL);
  g_unlink (path);
  g_free (path);
  return text != NULL ? text : g_strdup ("");
}

int
main (void)
{
  gchar *root = fake_machine (), *etc, *fail, *text, *mine;
  McConfig *config;
  guint i;

  dir = g_dir_make_tmp ("manzolo-cooling-setup-XXXXXX", NULL);
  etc = g_build_filename (dir, "etc", NULL);
  conf = g_build_filename (etc, "manzolo-cooling.conf", NULL);
  module_conf = g_build_filename (etc, "modules-load.d", "manzolo-cooling-drivetemp.conf", NULL);
  fail = g_build_filename (dir, "fail", NULL);
  g_assert_cmpint (g_mkdir (etc, 0755), ==, 0);
  g_setenv ("MANZOLO_COOLING_SETUP_TEST", dir, TRUE);
  g_setenv ("MANZOLO_COOLING_ETC", etc, TRUE);

  /* --- the regulator on, on a machine nobody has described: the draft is
   *     written, where a pump can live, and the service enabled --- */
  g_assert_cmpint (setup (root, "regulator-on", NULL), ==, 0);
  config = mc_config_load (conf, NULL);
  g_assert_nonnull (config);
  g_assert_cmpuint (config->channels->len, ==, 4);
  for (i = 0; i < config->channels->len; i++)
    g_assert_cmpint (((McChannel *) config->channels->pdata[i])->min, >=, MC_PUMP_FLOOR);
  mc_config_free (config);
  text = commands ();
  g_assert_cmpstr (text, ==, "systemctl enable --now manzolo-cooling.service\n");
  g_free (text);

  /* --- again, with a file somebody has written: it is not touched --- */
  g_assert_true (g_file_set_contents (conf, "# mine\n[daemon]\nprofile=quiet\n", -1, NULL));
  g_assert_cmpint (setup (root, "regulator-on", NULL), ==, 0);
  g_assert_true (g_file_get_contents (conf, &mine, NULL, NULL));
  g_assert_cmpstr (mine, ==, "# mine\n[daemon]\nprofile=quiet\n");
  g_free (mine);
  g_free (commands ());

  /* --- a machine with no fan to drive: no file, no service --- */
  g_assert_cmpint (g_unlink (conf), ==, 0);
  g_assert_cmpint (setup ("/nonexistent/hwmon", "regulator-on", NULL), ==, 1);
  g_assert_false (g_file_test (conf, G_FILE_TEST_EXISTS));
  text = commands ();
  g_assert_cmpstr (text, ==, "");
  g_free (text);

  /* --- the service that cannot be started is told, not hidden --- */
  g_assert_true (g_file_set_contents (fail, "systemctl", -1, NULL));
  g_assert_cmpint (setup (root, "regulator-on", NULL), ==, 1);
  g_assert_cmpint (g_unlink (fail), ==, 0);
  g_free (commands ());

  /* --- off --- */
  g_assert_cmpint (setup (root, "regulator-off", NULL), ==, 0);
  text = commands ();
  g_assert_cmpstr (text, ==, "systemctl disable --now manzolo-cooling.service\n");
  g_free (text);

  /* --- a module: loaded now, and at every start --- */
  g_assert_cmpint (setup (root, "module-on", "drivetemp"), ==, 0);
  text = commands ();
  g_assert_cmpstr (text, ==, "modprobe drivetemp\n");
  g_free (text);
  g_assert_true (g_file_get_contents (module_conf, &mine, NULL, NULL));
  g_assert_cmpstr (mine, ==, "drivetemp\n");
  g_free (mine);

  /* --- and off: not at the next start, and out of the kernel --- */
  g_assert_cmpint (setup (root, "module-off", "drivetemp"), ==, 0);
  g_assert_false (g_file_test (module_conf, G_FILE_TEST_EXISTS));
  text = commands ();
  g_assert_cmpstr (text, ==, "modprobe -r drivetemp\n");
  g_free (text);

  /* --- a module the machine refuses is not asked for at every start --- */
  g_assert_true (g_file_set_contents (fail, "modprobe", -1, NULL));
  g_assert_cmpint (setup (root, "module-on", "drivetemp"), ==, 1);
  g_assert_false (g_file_test (module_conf, G_FILE_TEST_EXISTS));
  g_assert_cmpint (g_unlink (fail), ==, 0);
  g_free (commands ());

  /* --- nothing else is done as root: other modules, other words --- */
  g_assert_cmpint (setup (root, "module-on", "loop"), ==, 2);
  g_assert_cmpint (setup (root, "module-on", "../../tmp/x"), ==, 2);
  g_assert_cmpint (setup (root, "module-on", "drivetemp; reboot"), ==, 2);
  g_assert_cmpint (setup (root, "module-on", NULL), ==, 2);
  g_assert_cmpint (setup (root, "reboot", NULL), ==, 2);
  g_assert_cmpint (setup (root, "regulator-off", "now"), ==, 2);
  g_assert_cmpint (setup (root, NULL, NULL), ==, 2);
  text = commands ();
  g_assert_cmpstr (text, ==, "");
  g_free (text);

  fake_remove (root);
  fake_remove (dir);
  return 0;
}
