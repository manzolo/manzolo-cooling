/* test-control.c - what the regulator answers to the panel, and what a
 * change leaves in the file and on the fans. */
#include <string.h>

#include "control.h"
#include "fake.h"

static const gchar *text =
  "# the comment of who wrote the file\n"
  "[daemon]\nprofile=balanced\n"
  "[curve cpu]\nsensors=coretemp/temp1\npoints=50:20 65:45 78:75 85:100\ncritical=90\n"
  "# the front one\n"
  "[channel corsaircpro/pwm1]\nname=Front\nmode=auto\ncurves=cpu\nmin=20\n"
  "[channel corsaircpro/pwm6]\nname=Pump\nmode=manual\nmanual=50\npump=true\n";

static McEngine *engine;
static gchar *root, *path;

static gchar *
ask (const gchar *line, gint64 now)
{
  return mc_command (engine, path, line, TRUE, now);
}

static void
ok (const gchar *line, gint64 now)
{
  gchar *answer = ask (line, now);

  g_assert_cmpstr (answer, ==, "ok");
  g_free (answer);
}

/* Refused, the file as it was. */
static void
refused (const gchar *line, gboolean may_write)
{
  gchar *before = NULL, *after = NULL;
  gchar *answer;

  g_assert_true (g_file_get_contents (path, &before, NULL, NULL));
  answer = mc_command (engine, path, line, may_write, 100);
  if (!g_str_has_prefix (answer, "error "))
    g_error ("\"%s\" answered \"%s\"", line, answer);
  g_assert_true (g_file_get_contents (path, &after, NULL, NULL));
  g_assert_cmpstr (before, ==, after);
  g_free (answer);
  g_free (before);
  g_free (after);
}

static gint
written (const gchar *pwm)
{
  return (gint) (fake_get (root, "hwmon4", pwm) * 100 / 255);
}

int
main (int argc, char **argv)
{
  GKeyFile *status = g_key_file_new ();
  gchar *answer, *file;
  GError *error = NULL;

  mc_log_quiet (TRUE);
  root = fake_machine ();
  path = g_build_filename (root, "cooling.conf", NULL);
  g_assert_true (g_file_set_contents (path, text, -1, NULL));
  engine = mc_engine_new (mc_config_load (path, &error), root, FALSE);
  g_assert_no_error (error);
  fake_set (root, "hwmon5", "temp1_input", "58000");
  mc_engine_tick (engine, 0);
  mc_engine_tick (engine, 5);

  /* --- how things are --- */
  answer = ask ("status", 5);
  g_assert_true (g_key_file_load_from_data (status, answer, -1, G_KEY_FILE_NONE, &error));
  g_assert_no_error (error);
  g_free (answer);
  g_assert_cmpstr (g_key_file_get_string (status, "daemon", "profile", NULL), ==, "balanced");
  g_assert_true (g_key_file_get_boolean (status, "daemon", "may-write", NULL));
  g_assert_cmpstr (g_key_file_get_string (status, "sensor coretemp/temp1", "label", NULL), ==, "Package id 0");
  g_assert_cmpstr (g_key_file_get_string (status, "sensor coretemp/temp1", "celsius", NULL), ==, "58.0");
  /* a probe that is not plugged in is there, with no temperature */
  g_assert_true (g_key_file_has_group (status, "sensor asusec/temp4"));
  g_assert_false (g_key_file_has_key (status, "sensor asusec/temp4", "celsius", NULL));
  g_assert_cmpstr (g_key_file_get_string (status, "curve cpu", "points", NULL), ==, "50:20 65:45 78:75 85:100");
  g_assert_cmpstr (g_key_file_get_string (status, "curve cpu", "celsius", NULL), ==, "58.0");
  g_assert_cmpstr (g_key_file_get_string (status, "channel corsaircpro/pwm1", "name", NULL), ==, "Front");
  g_assert_cmpint (g_key_file_get_integer (status, "channel corsaircpro/pwm1", "duty", NULL), ==, 33);
  g_assert_cmpint (g_key_file_get_integer (status, "channel corsaircpro/pwm1", "rpm", NULL), ==, 560);
  g_assert_cmpstr (g_key_file_get_string (status, "channel corsaircpro/pwm1", "why", NULL), ==, "cpu 58°C");
  g_assert_cmpstr (g_key_file_get_string (status, "channel corsaircpro/pwm6", "mode", NULL), ==, "manual");
  g_assert_cmpint (g_key_file_get_integer (status, "channel corsaircpro/pwm6", "min", NULL), ==, MC_PUMP_FLOOR);
  /* what could be driven and is not: the second fan, and the one of the board */
  g_assert_true (g_key_file_has_group (status, "fan corsaircpro/pwm2"));
  g_assert_false (g_key_file_get_boolean (status, "fan corsaircpro/pwm2", "firmware", NULL));
  g_assert_true (g_key_file_get_boolean (status, "fan nct6798/pwm3", "firmware", NULL));
  g_assert_false (g_key_file_has_group (status, "fan corsaircpro/pwm1"));
  /* a disk says which one it is, without the spaces of its label */
  g_assert_cmpstr (g_key_file_get_string (status, "sensor nvme@nvme0/temp1", "device", NULL), ==, "Fake Disk 1TB");
  g_assert_false (g_key_file_has_key (status, "sensor coretemp/temp1", "device", NULL));
  /* what the regulator cannot see yet: the disk on a SATA port (not the
   * one on USB); the chip of the board is there, so nothing about it */
  g_assert_cmpstr (g_key_file_get_string (status, "hint drivetemp", "disks", NULL), ==, "sda");
  g_assert_false (g_key_file_has_group (status, "hint board"));
  g_key_file_free (status);

  /* who may only look is told so in the answer */
  answer = mc_command (engine, path, "status", FALSE, 5);
  g_assert_nonnull (strstr (answer, "may-write=false"));
  g_free (answer);

  /* --- the last half hour: two ticks, the oldest first --- */
  answer = ask ("history", 5);
  g_assert_nonnull (strstr (answer, "samples=5:58.0 0:58.0"));
  g_free (answer);
  /* what is older than half an hour is forgotten */
  mc_engine_tick (engine, 1803);
  answer = ask ("history", 1803);
  g_assert_nonnull (strstr (answer, "samples=1798:58.0 0:58.0"));
  g_free (answer);

  /* --- a profile: on the fans at once (up), and in the file --- */
  ok ("profile performance", 1805);
  g_assert_cmpint (written ("pwm1"), ==, 52);
  ok ("profile full", 1810);
  g_assert_cmpint (written ("pwm1"), ==, 100);
  g_assert_cmpint (written ("pwm6"), ==, 50);            /* by hand: the profile is not its business */
  g_assert_true (g_file_get_contents (path, &file, NULL, NULL));
  g_assert_nonnull (strstr (file, "profile=full"));
  g_assert_nonnull (strstr (file, "# the comment of who wrote the file"));
  g_assert_nonnull (strstr (file, "# the front one"));
  g_free (file);

  /* --- by hand: the speed, then the mode; down at once --- */
  ok ("manual corsaircpro/pwm1 40", 1815);
  g_assert_cmpint (written ("pwm1"), ==, 100);           /* still automatic */
  ok ("mode corsaircpro/pwm1 manual", 1820);
  g_assert_cmpint (written ("pwm1"), ==, 40);
  ok ("manual corsaircpro/pwm1 5", 1825);
  g_assert_cmpint (written ("pwm1"), ==, 20);            /* its minimum */
  ok ("manual corsaircpro/pwm6 0", 1830);
  g_assert_cmpint (written ("pwm6"), ==, MC_PUMP_FLOOR); /* a pump is not stopped */
  ok ("mode corsaircpro/pwm1 auto", 1835);
  g_assert_cmpint (written ("pwm1"), ==, 100);
  /* given back after a fast speed by hand: down to what the temperature asks at once,
   * not after the wait that keeps a cooling machine from going up and down */
  ok ("profile balanced", 1836);
  g_assert_cmpint (written ("pwm1"), ==, 100);           /* the machine itself slows down later */
  ok ("manual corsaircpro/pwm1 90", 1836);
  ok ("mode corsaircpro/pwm1 manual", 1836);
  g_assert_cmpint (written ("pwm1"), ==, 90);
  ok ("mode corsaircpro/pwm1 auto", 1837);
  g_assert_cmpint (written ("pwm1"), ==, 33);
  ok ("profile full", 1838);
  g_assert_cmpint (written ("pwm1"), ==, 100);
  /* --- its place in the list: the sections change place in the file, comments and the rest stay --- */
  {
    gchar *before = NULL, *after = NULL;

    g_assert_true (g_file_get_contents (path, &before, NULL, NULL));
    g_assert_true (strstr (before, "[channel corsaircpro/pwm1]") < strstr (before, "[channel corsaircpro/pwm6]"));
    ok ("move corsaircpro/pwm6 up", 1839);
    g_assert_true (g_file_get_contents (path, &after, NULL, NULL));
    g_assert_true (strstr (after, "[channel corsaircpro/pwm6]") < strstr (after, "[channel corsaircpro/pwm1]"));
    g_assert_cmpuint (strlen (after), ==, strlen (before));
    g_assert_nonnull (strstr (after, "# the front one"));
    g_assert_cmpstr (((McChannel *) mc_engine_config (engine)->channels->pdata[0])->id, ==, "corsaircpro/pwm6");
    g_free (after);
    ok ("move corsaircpro/pwm6 up", 1839);                 /* already the first: nothing to do */
    ok ("move corsaircpro/pwm6 down", 1839);
    g_assert_true (g_file_get_contents (path, &after, NULL, NULL));
    g_assert_cmpstr (after, ==, before);                   /* there and back: the file as it was */
    g_free (after);
    g_free (before);
    refused ("move corsaircpro/pwm9 up", TRUE);
    refused ("move corsaircpro/pwm1 sideways", TRUE);
  }
  ok ("name corsaircpro/pwm1 Davanti in alto", 1840);
  answer = ask ("status", 1840);
  g_assert_nonnull (strstr (answer, "name=Davanti in alto"));
  g_free (answer);

  /* a new regulator on the same file finds everything as it was left */
  mc_engine_free (engine);
  engine = mc_engine_new (mc_config_load (path, &error), root, FALSE);
  g_assert_no_error (error);
  g_assert_cmpint (mc_engine_config (engine)->profile, ==, MC_PROFILE_FULL);
  g_assert_cmpstr (((McChannel *) mc_engine_config (engine)->channels->pdata[0])->name, ==, "Davanti in alto");
  g_assert_cmpint (((McChannel *) mc_engine_config (engine)->channels->pdata[1])->manual_duty, ==, 0);

  /* the same machine with the two things turned around: drivetemp loaded,
   * the chip of the board not shown */
  fake_chip (root, "hwmon8", "drivetemp", "0:0:0:0");
  fake_set (root, "hwmon8", "temp1_input", "33000");
  {
    gchar *board = g_build_filename (root, "hwmon7", NULL), *aside = g_build_filename (root, "aside7", NULL);

    g_assert_cmpint (g_rename (board, aside), ==, 0);
    mc_engine_tick (engine, 2000);
    answer = mc_command (engine, path, "status", FALSE, 2000);
    g_assert_null (strstr (answer, "[hint drivetemp]"));
    g_assert_nonnull (strstr (answer, "[hint board]\nvendor=Fake Boards Inc."));
    g_assert_nonnull (strstr (answer, "[sensor drivetemp/temp1]"));
    g_free (answer);
    g_assert_cmpint (g_rename (aside, board), ==, 0);
    g_free (board);
    g_free (aside);
  }
  {
    gchar *argv[] = { "rm", "-rf", "--", g_build_filename (root, "hwmon8", NULL), NULL };

    g_spawn_sync (NULL, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL);
    g_free (argv[3]);
  }

  /* --- a fan nobody drove is taken, told to be a pump, and left again --- */
  mc_engine_tick (engine, 2500);     /* the board is looked at again */
  g_assert_cmpint (fake_get (root, "hwmon7", "pwm3_enable"), ==, 5);
  ok ("adopt nct6798/pwm3", 3000);
  g_assert_true (g_file_get_contents (path, &file, NULL, NULL));
  g_assert_nonnull (strstr (file, "[channel nct6798/pwm3]"));
  g_clear_pointer (&file, g_free);
  {
    McConfig *now_config = mc_config_load (path, NULL);
    const McChannel *taken = NULL;

    for (guint n = 0; n < now_config->channels->len; n++)
      if (strcmp (((McChannel *) now_config->channels->pdata[n])->id, "nct6798/pwm3") == 0)
        taken = now_config->channels->pdata[n];
    g_assert_nonnull (taken);
    g_assert_cmpint (taken->min, ==, MC_PUMP_FLOOR);      /* where a pump can live */
    g_assert_false (taken->pump);
    g_assert_false (taken->manual);
    mc_config_free (now_config);
  }
  g_assert_cmpint (fake_get (root, "hwmon7", "pwm3_enable"), ==, 1);     /* ours now */
  g_assert_cmpint (fake_get (root, "hwmon7", "pwm3"), >=, 30 * 255 / 100);
  ok ("pump nct6798/pwm3 true", 3001);
  g_assert_true (g_file_get_contents (path, &file, NULL, NULL));
  g_assert_nonnull (strstr (file, "pump=true"));
  g_clear_pointer (&file, g_free);
  refused ("adopt nct6798/pwm3", TRUE);                 /* driven already */
  refused ("pump nct6798/pwm3 maybe", TRUE);
  ok ("drop nct6798/pwm3", 3002);
  g_assert_true (g_file_get_contents (path, &file, NULL, NULL));
  g_assert_null (strstr (file, "nct6798"));
  g_clear_pointer (&file, g_free);
  g_assert_cmpint (fake_get (root, "hwmon7", "pwm3_enable"), ==, 5);     /* back to the BIOS */
  refused ("drop nct6798/pwm3", TRUE);                  /* not a channel any more */
  refused ("adopt nct6798/pwm9", TRUE);                 /* no such fan */
  refused ("adopt nct6798/pwm3", FALSE);                /* who may only look */

  /* --- what is refused, the file left as it was. Each is the wrong twin
   *     of a line that was taken above. --- */
  refused ("profile loud", TRUE);
  refused ("profile", TRUE);
  refused ("mode corsaircpro/pwm1 fast", TRUE);
  refused ("mode corsaircpro/pwm9 manual", TRUE);       /* a channel that is not there */
  refused ("mode corsaircpro/pwm6 auto", TRUE);         /* automatic with no curve */
  refused ("manual corsaircpro/pwm1 140", TRUE);
  refused ("manual corsaircpro/pwm1 fast", TRUE);
  refused ("manual corsaircpro/pwm1", TRUE);
  refused ("name corsaircpro/pwm1  ", TRUE);
  refused ("reboot", TRUE);
  refused ("", TRUE);
  refused ("profile quiet", FALSE);                     /* who may only look */
  refused ("manual corsaircpro/pwm1 40", FALSE);

  /* --- no file: the regulator runs on what it made up, and the first
   *     change writes it down --- */
  mc_engine_free (engine);
  g_assert_cmpint (g_unlink (path), ==, 0);
  {
    McInventory *inventory = mc_inventory_scan (root);
    gchar *made_up = mc_config_default_text (inventory);

    engine = mc_engine_new (mc_config_parse (made_up, NULL), root, FALSE);
    g_free (made_up);
    mc_inventory_free (inventory);
  }
  mc_engine_tick (engine, 0);
  ok ("profile quiet", 5);
  g_assert_true (g_file_get_contents (path, &file, NULL, NULL));
  g_assert_nonnull (strstr (file, "profile=quiet"));
  g_assert_nonnull (strstr (file, "[channel corsaircpro/pwm2]"));
  g_free (file);
  mc_engine_free (engine);

  /* --- a file that someone broke by hand is not made worse --- */
  g_assert_true (g_file_set_contents (path, "[daemon]\nprofile=loud\n", -1, NULL));
  g_assert_false (mc_config_set (path, "daemon", "interval", "5", &error));
  g_clear_error (&error);
  g_assert_true (g_file_get_contents (path, &file, NULL, NULL));
  g_assert_cmpstr (file, ==, "[daemon]\nprofile=loud\n");
  g_free (file);

  fake_remove (root);
  g_free (root);
  g_free (path);
  return 0;
}
