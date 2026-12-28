/* setup.c - see setup.h. */
#include "setup.h"

#include <glib/gstdio.h>
#include <string.h>
#include <unistd.h>

#include "config.h"
#include "inventory.h"

#define SERVICE "manzolo-cooling.service"

const gchar *const mc_setup_modules[] = { "drivetemp", "nct6775", "it87", NULL };

const gchar *
mc_etc (void)
{
  const gchar *told = g_getenv ("MANZOLO_COOLING_ETC");

  return told != NULL ? told : "/etc";
}

static const gchar *
test_dir (void)
{
  return g_getenv ("MANZOLO_COOLING_SETUP_TEST");
}

/* Runs a program and waits. What it says when it fails goes to `said`. */
static gboolean
run (GString *said, const gchar *program, ...)
{
  GPtrArray *argv = g_ptr_array_new ();
  const gchar *word;
  gchar *errors = NULL, *line;
  gint status = 0;
  gboolean ok;
  va_list words;

  g_ptr_array_add (argv, (gpointer) program);
  va_start (words, program);
  while ((word = va_arg (words, const gchar *)) != NULL)
    g_ptr_array_add (argv, (gpointer) word);
  va_end (words);
  g_ptr_array_add (argv, NULL);

  if (test_dir () != NULL)
    {
      gchar *log = g_build_filename (test_dir (), "commands", NULL);
      gchar *fail = g_build_filename (test_dir (), "fail", NULL);
      gchar *before = NULL, *failing = NULL, *after;

      line = g_strjoinv (" ", (gchar **) argv->pdata);
      g_file_get_contents (log, &before, NULL, NULL);
      after = g_strconcat (before != NULL ? before : "", line, "\n", NULL);
      g_file_set_contents (log, after, -1, NULL);
      ok = !g_file_get_contents (fail, &failing, NULL, NULL) || strstr (failing, program) == NULL;
      if (!ok)
        g_string_append_printf (said, "%s: it failed, as the test wanted", program);
      g_free (after);
      g_free (before);
      g_free (failing);
      g_free (fail);
      g_free (log);
      g_free (line);
      g_ptr_array_free (argv, TRUE);
      return ok;
    }

  ok = g_spawn_sync (NULL, (gchar **) argv->pdata, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL,
                     NULL, NULL, NULL, &errors, &status, NULL)
       && g_spawn_check_wait_status (status, NULL);
  if (!ok)
    {
      if (errors != NULL && *g_strstrip (errors) != '\0')
        g_string_append (said, errors);
      else
        g_string_append_printf (said, "%s did not work", program);
    }
  g_free (errors);
  g_ptr_array_free (argv, TRUE);
  return ok;
}

static gchar *
module_file (const gchar *name)
{
  gchar *file = g_strdup_printf ("manzolo-cooling-%s.conf", name);
  gchar *path = g_build_filename (mc_etc (), "modules-load.d", file, NULL);

  g_free (file);
  return path;
}

static gint
regulator_on (const gchar *hwmon_root, const gchar *config_path, GString *said)
{
  if (!g_file_test (config_path, G_FILE_TEST_EXISTS))
    {
      /* nobody has described this machine: the draft, which keeps every
       * channel where a pump can live */
      McInventory *inventory = mc_inventory_scan (hwmon_root);
      gchar *text = mc_config_default_text (inventory);
      GError *error = NULL;
      gboolean nothing = strstr (text, "[channel ") == NULL;

      mc_inventory_free (inventory);
      if (nothing)
        {
          g_string_append (said, "This computer shows no fan that can be driven: there is nothing for the regulator to do.");
          g_free (text);
          return 1;
        }
      if (!g_file_set_contents (config_path, text, -1, &error))
        {
          g_string_append (said, error->message);
          g_clear_error (&error);
          g_free (text);
          return 1;
        }
      g_chmod (config_path, 0644);
      g_free (text);
    }
  return run (said, "systemctl", "enable", "--now", SERVICE, NULL) ? 0 : 1;
}

gint
mc_setup (const gchar *action, const gchar *argument, const gchar *hwmon_root,
          const gchar *config_path, GString *said)
{
  gchar *file;
  gint status = 0;

  if (geteuid () != 0 && test_dir () == NULL)
    {
      g_string_append (said, "This takes the rights of the administrator.");
      return 1;
    }
  if (g_strcmp0 (action, "regulator-on") == 0 && argument == NULL)
    return regulator_on (hwmon_root, config_path, said);
  if (g_strcmp0 (action, "regulator-off") == 0 && argument == NULL)
    return run (said, "systemctl", "disable", "--now", SERVICE, NULL) ? 0 : 1;
  if ((g_strcmp0 (action, "module-on") != 0 && g_strcmp0 (action, "module-off") != 0) || argument == NULL)
    {
      g_string_append (said, "Not something that is done here: regulator-on, regulator-off, module-on NAME, module-off NAME.");
      return 2;
    }
  if (!g_strv_contains (mc_setup_modules, argument))
    {
      g_string_append_printf (said, "%s is not a module this program deals with.", argument);
      return 2;
    }

  file = module_file (argument);
  if (strcmp (action, "module-on") == 0)
    {
      /* loaded first: a module the machine refuses is not asked for again
       * at every start */
      gchar *folder = g_path_get_dirname (file), *line = g_strconcat (argument, "\n", NULL);
      GError *error = NULL;

      if (!run (said, "modprobe", argument, NULL))
        status = 1;
      else if (g_mkdir_with_parents (folder, 0755) != 0 || !g_file_set_contents (file, line, -1, &error))
        {
          g_string_append_printf (said, "%s: %s", file, error != NULL ? error->message : "cannot be written");
          g_clear_error (&error);
          status = 1;
        }
      g_free (line);
      g_free (folder);
    }
  else
    {
      /* not at the next start, whatever the kernel says now */
      g_unlink (file);
      if (!run (said, "modprobe", "-r", argument, NULL))
        status = 1;
    }
  g_free (file);
  return status;
}
