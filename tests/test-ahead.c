/* test-ahead.c - what the regulator does beyond following a curve: looking
 * ahead when the processor or the card is busy, telling a fan apart,
 * finding the slowest speed at which a fan turns, taking new points. */
#include <string.h>

#include "control.h"
#include "fake.h"

static const gchar *text =
  "[daemon]\nprofile=balanced\nload-ahead=8\n"
  "[curve cpu]\nsensors=coretemp/temp1\npoints=50:20 65:45 78:75 85:100\ncritical=90\nload=cpu\n"
  "[curve gpu]\nsensors=nvidia0/temp1\npoints=60:20 80:80\nload=gpu\n"
  "[curve plain]\nsensors=coretemp/temp1\npoints=50:20 65:45 78:75 85:100\n"
  "[channel corsaircpro/pwm1]\nname=Front\ncurves=cpu\nmin=20\n"
  "[channel corsaircpro/pwm2]\nname=Case\ncurves=gpu\nmin=20\n"
  "[channel corsaircpro/pwm6]\nname=Pump\ncurves=plain\npump=true\n";

static gchar *root, *stat_path, *nvml_state, *conf;
static McEngine *engine;

/* The counters of the processor after `busy` and `idle` more ticks of it. */
static void
processor (guint busy, guint idle)
{
  static guint64 all_busy = 1000, all_idle = 1000;
  gchar *line;

  all_busy += busy;
  all_idle += idle;
  line = g_strdup_printf ("cpu  %" G_GUINT64_FORMAT " 0 0 %" G_GUINT64_FORMAT " 0 0 0 0 0 0\ncpu0 1 2 3 4\n",
                          all_busy, all_idle);
  g_assert_true (g_file_set_contents (stat_path, line, -1, NULL));
  g_free (line);
}

static gint
written (const gchar *pwm)
{
  return (gint) (fake_get (root, "hwmon4", pwm) * 100 / 255);
}

/* A fan made of files does not turn by itself: this one stops below 15%. */
static void
turn (void)
{
  gchar *rpm = g_strdup_printf ("%d", written ("pwm1") >= 15 ? written ("pwm1") * 28 : 0);

  fake_set (root, "hwmon4", "fan1_input", rpm);
  g_free (rpm);
}

static gint
min_of (const gchar *id)
{
  const McConfig *config = mc_engine_config (engine);
  guint i;

  for (i = 0; i < config->channels->len; i++)
    if (strcmp (((McChannel *) config->channels->pdata[i])->id, id) == 0)
      return ((McChannel *) config->channels->pdata[i])->min;
  return -1;
}

int
main (int argc, char **argv)
{
  GError *error = NULL;
  gchar *answer, *file;
  gint64 now;

  mc_log_quiet (TRUE);
  root = fake_machine ();
  stat_path = g_build_filename (root, "stat", NULL);
  nvml_state = g_build_filename (root, "nvml-state", NULL);
  conf = g_build_filename (root, "cooling.conf", NULL);
  g_setenv ("MANZOLO_COOLING_NVML", g_getenv ("FAKE_NVML"), TRUE);
  g_setenv ("FAKE_NVML_STATE", nvml_state, TRUE);
  g_assert_true (g_file_set_contents (nvml_state, "65 10", -1, NULL));
  g_assert_true (g_file_set_contents (conf, text, -1, NULL));

  /* a curve can look ahead on the processor or on the card, nothing else */
  g_assert_null (mc_config_parse ("[curve a]\nsensors=x\npoints=50:20\nload=disk\n", &error));
  g_assert_nonnull (strstr (error->message, "load"));
  g_clear_error (&error);

  engine = mc_engine_new (mc_config_load (conf, &error), root, FALSE);
  g_assert_no_error (error);
  mc_engine_set_proc_stat (engine, stat_path);
  fake_set (root, "hwmon5", "temp1_input", "58000");

  /* --- a calm processor: the curve as it is. The first tick has nothing
   *     to compare with. --- */
  processor (0, 0);
  mc_engine_tick (engine, 0);
  g_assert_cmpint (mc_engine_cpu_load (engine), ==, -1);
  processor (10, 90);
  mc_engine_tick (engine, 5);
  g_assert_cmpint (mc_engine_cpu_load (engine), ==, 10);
  g_assert_cmpint (written ("pwm1"), ==, 33);             /* 58 degrees */
  g_assert_cmpint (written ("pwm2"), ==, 35);             /* the card at 65 */
  g_assert_cmpint (written ("pwm6"), ==, 33);

  /* --- busy: the same 58 degrees are taken as 66, before they are.
   *     The curve with the same points and no "load" does not move. --- */
  processor (95, 5);
  mc_engine_tick (engine, 10);
  g_assert_cmpint (mc_engine_cpu_load (engine), ==, 95);
  g_assert_cmpint (written ("pwm1"), ==, 47);             /* 45 + 1 * 30 / 13 */
  g_assert_cmpint (written ("pwm6"), ==, 33);
  g_assert_cmpstr (mc_engine_why (engine, "corsaircpro/pwm1"), ==, "cpu 58°C, busy");
  /* a little less busy: still ahead */
  processor (75, 25);
  mc_engine_tick (engine, 15);
  g_assert_cmpint (written ("pwm1"), ==, 47);
  /* calm: back to the curve, after the delay of every slowing down */
  processor (20, 80);
  mc_engine_tick (engine, 20);
  g_assert_cmpint (written ("pwm1"), ==, 47);
  processor (20, 80);
  mc_engine_tick (engine, 50);
  g_assert_cmpint (written ("pwm1"), ==, 33);
  /* the counters cannot be read: no looking ahead, and no harm */
  processor (99, 1);
  g_assert_cmpint (g_unlink (stat_path), ==, 0);
  mc_engine_tick (engine, 55);
  g_assert_cmpint (mc_engine_cpu_load (engine), ==, -1);
  g_assert_cmpint (written ("pwm1"), ==, 33);
  processor (0, 300);       /* back, and calm on the whole since it was last read */

  /* --- the card is busy: its fans look ahead, the others do not --- */
  g_assert_true (g_file_set_contents (nvml_state, "65 97", -1, NULL));
  mc_engine_tick (engine, 60);
  g_assert_cmpint (written ("pwm2"), ==, 59);             /* as 73 degrees */
  g_assert_cmpint (written ("pwm1"), ==, 33);
  g_assert_true (g_file_set_contents (nvml_state, "65 10", -1, NULL));
  mc_engine_tick (engine, 65);
  mc_engine_tick (engine, 95);
  g_assert_cmpint (written ("pwm2"), ==, 35);

  /* --- which fan is it: full speed for ten seconds, then back at once --- */
  answer = mc_command (engine, conf, "identify corsaircpro/pwm1", TRUE, 100);
  g_assert_cmpstr (answer, ==, "ok");
  g_free (answer);
  g_assert_cmpint (written ("pwm1"), ==, 100);
  g_assert_cmpint (written ("pwm2"), ==, 35);             /* only that one */
  mc_engine_tick (engine, 105);
  g_assert_cmpint (written ("pwm1"), ==, 100);
  mc_engine_tick (engine, 110);
  g_assert_cmpint (written ("pwm1"), ==, 33);             /* without the wait of a slowing down */
  answer = mc_command (engine, conf, "identify corsaircpro/pwm9", TRUE, 110);
  g_assert_true (g_str_has_prefix (answer, "error "));
  g_free (answer);

  /* --- the slowest speed at which it turns. The fan of this test stops
   *     below 15%: it turns at 15, so its minimum becomes 20. --- */
  turn ();
  answer = mc_command (engine, conf, "calibrate corsaircpro/pwm1", TRUE, 200);
  g_assert_cmpstr (answer, ==, "ok");
  g_free (answer);
  g_assert_true (mc_engine_calibrating (engine, "corsaircpro/pwm1"));
  g_assert_cmpint (written ("pwm1"), ==, 30);
  for (now = 205; now <= 255; now += 5)
    {
      turn ();
      mc_engine_tick (engine, now);
      mc_control_after_tick (engine, conf, now);
    }
  /* 30, 25, 20, 15 turned; 10 did not */
  g_assert_false (mc_engine_calibrating (engine, "corsaircpro/pwm1"));
  g_assert_cmpint (min_of ("corsaircpro/pwm1"), ==, 20);
  g_assert_cmpint (written ("pwm1"), ==, 33);             /* back to its curve, at once */
  g_assert_true (g_file_get_contents (conf, &file, NULL, NULL));
  g_assert_nonnull (strstr (file, "min=20"));
  g_free (file);

  /* a fan that stops earlier gets a higher minimum: the same search, the
   * fan stuck from 25% down */
  answer = mc_command (engine, conf, "calibrate corsaircpro/pwm1", TRUE, 300);
  g_free (answer);
  for (now = 305; now <= 345; now += 5)
    {
      fake_set (root, "hwmon4", "fan1_input", written ("pwm1") > 25 ? "800" : "0");
      mc_engine_tick (engine, now);
      mc_control_after_tick (engine, conf, now);
    }
  g_assert_cmpint (min_of ("corsaircpro/pwm1"), ==, 35);  /* it turned at 30 only */

  /* one that does not turn at all: nothing is changed */
  fake_set (root, "hwmon4", "fan1_input", "0");
  answer = mc_command (engine, conf, "calibrate corsaircpro/pwm1", TRUE, 400);
  g_free (answer);
  for (now = 405; now <= 425; now += 5)
    {
      mc_engine_tick (engine, now);
      mc_control_after_tick (engine, conf, now);
    }
  g_assert_false (mc_engine_calibrating (engine, "corsaircpro/pwm1"));
  g_assert_cmpint (min_of ("corsaircpro/pwm1"), ==, 35);

  /* a critical temperature ends the search and takes the fan */
  fake_set (root, "hwmon4", "fan1_input", "800");
  answer = mc_command (engine, conf, "calibrate corsaircpro/pwm1", TRUE, 500);
  g_free (answer);
  fake_set (root, "hwmon5", "temp1_input", "95000");
  mc_engine_tick (engine, 505);
  g_assert_false (mc_engine_calibrating (engine, "corsaircpro/pwm1"));
  g_assert_cmpint (written ("pwm1"), ==, 100);
  fake_set (root, "hwmon5", "temp1_input", "58000");

  /* never a pump, and never a fan that does not say how fast it turns */
  answer = mc_command (engine, conf, "calibrate corsaircpro/pwm6", TRUE, 600);
  g_assert_true (g_str_has_prefix (answer, "error "));
  g_free (answer);
  g_assert_false (mc_engine_calibrating (engine, "corsaircpro/pwm6"));
  {
    gchar *rpm = fake_path (root, "hwmon4", "fan2_input");

    g_assert_cmpint (g_unlink (rpm), ==, 0);
    g_free (rpm);
  }
  mc_engine_tick (engine, 605);
  answer = mc_command (engine, conf, "calibrate corsaircpro/pwm2", TRUE, 610);
  g_assert_true (g_str_has_prefix (answer, "error "));
  g_free (answer);

  /* --- new points for a curve: on the fans and in the file; wrong ones
   *     are refused and the file stays --- */
  answer = mc_command (engine, conf, "points plain 40:50 80:100", TRUE, 700);
  g_assert_cmpstr (answer, ==, "ok");
  g_free (answer);
  g_assert_cmpint (written ("pwm6"), ==, 73);             /* 50 + 18 * 50 / 40, rounded */
  answer = mc_command (engine, conf, "points plain 80:100 40:50", TRUE, 705);
  g_assert_true (g_str_has_prefix (answer, "error "));
  g_free (answer);
  answer = mc_command (engine, conf, "points nothing 40:50", TRUE, 705);
  g_assert_true (g_str_has_prefix (answer, "error "));
  g_free (answer);
  g_assert_true (g_file_get_contents (conf, &file, NULL, NULL));
  g_assert_nonnull (strstr (file, "points=40:50 80:100"));
  g_free (file);

  mc_engine_free (engine);
  fake_remove (root);
  return 0;
}
