/* test-engine.c - the regulator on a machine that is known: what it writes
 * as the temperature moves, and what it does when something breaks. Every
 * break is next to the same step with nothing broken. */
#include "engine.h"
#include "fake.h"

static const gchar *text =
  "[daemon]\nprofile=balanced\ninterval=5\nfailsafe=60\ndown-deadband=5\ndown-delay=30\n"
  "[curve cpu]\nsensors=coretemp/temp1\npoints=50:20 65:45 78:75 85:100\ncritical=90\n"
  "[curve disk]\nsensors=nvme@nvme0/temp1;nvme@nvme1/temp1\npoints=60:20 80:80\n"
  "[curve pump]\nsensors=coretemp/temp1\npoints=50:40 85:100\n"
  "[channel corsaircpro/pwm1]\nname=Front\nmode=auto\ncurves=cpu\nmin=20\n"
  "[channel corsaircpro/pwm2]\nname=Case\nmode=auto\ncurves=cpu;disk\nmin=20\n"
  "[channel corsaircpro/pwm6]\nname=Pump\nmode=auto\ncurves=pump\npump=true\n";

static gchar *root;

static McEngine *
engine_with (const gchar *from, const gchar *to)
{
  GString *changed = g_string_new (text);
  GError *error = NULL;
  McConfig *config;

  if (from != NULL)
    g_assert_cmpuint (g_string_replace (changed, from, to, 1), ==, 1);
  config = mc_config_parse (changed->str, &error);
  g_assert_no_error (error);
  g_string_free (changed, TRUE);
  return mc_engine_new (config, root, FALSE);
}

static void
cpu (const gchar *milli)
{
  fake_set (root, "hwmon5", "temp1_input", milli);
}

/* What is in the file of the fan, in percent. */
static gint
written (const gchar *chip, const gchar *pwm)
{
  return (gint) (fake_get (root, chip, pwm) * 100 / 255);
}

#define FRONT written ("hwmon4", "pwm1")
#define CASE  written ("hwmon4", "pwm2")
#define PUMP  written ("hwmon4", "pwm6")

int
main (int argc, char **argv)
{
  McEngine *engine;
  gchar *path, *moved;

  mc_log_quiet (TRUE);
  root = fake_machine ();

  /* --- cool machine: the first speed, the pump on its own curve --- */
  engine = engine_with (NULL, NULL);
  fake_set (root, "hwmon4", "pwm1", "255");     /* whatever was there before */
  mc_engine_tick (engine, 0);
  g_assert_cmpint (FRONT, ==, 20);
  g_assert_cmpint (CASE, ==, 20);
  g_assert_cmpint (PUMP, ==, 40);
  g_assert_cmpint (mc_engine_duty (engine, "corsaircpro/pwm1"), ==, 20);
  /* the fan of the board is not in the configuration: it is not touched */
  g_assert_cmpint (fake_get (root, "hwmon7", "pwm3"), ==, 70);
  g_assert_cmpint (fake_get (root, "hwmon7", "pwm3_enable"), ==, 5);

  /* --- up at once --- */
  cpu ("58000");
  mc_engine_tick (engine, 5);
  g_assert_cmpint (FRONT, ==, 33);
  g_assert_cmpint (PUMP, ==, 54);               /* 40 + 8 * 60 / 35 */
  /* one point more is not worth a write */
  cpu ("58500");                                /* asks for 34 */
  mc_engine_tick (engine, 10);
  g_assert_cmpint (FRONT, ==, 33);

  /* --- down only when it has lasted --- */
  cpu ("40000");
  mc_engine_tick (engine, 15);
  g_assert_cmpint (FRONT, ==, 33);
  mc_engine_tick (engine, 40);                  /* 25 s: not yet */
  g_assert_cmpint (FRONT, ==, 33);
  mc_engine_tick (engine, 45);                  /* 30 s */
  g_assert_cmpint (FRONT, ==, 20);
  g_assert_cmpint (PUMP, ==, 40);

  /* a moment of cool in the middle of the warm does not count */
  cpu ("58000");
  mc_engine_tick (engine, 50);
  g_assert_cmpint (FRONT, ==, 33);
  cpu ("40000");
  mc_engine_tick (engine, 55);
  cpu ("58000");
  mc_engine_tick (engine, 70);                  /* warm again: the count starts over */
  cpu ("40000");
  mc_engine_tick (engine, 75);
  mc_engine_tick (engine, 100);                 /* 25 s from the second cooling */
  g_assert_cmpint (FRONT, ==, 33);
  mc_engine_tick (engine, 105);
  g_assert_cmpint (FRONT, ==, 20);

  /* slowing down by less than the deadband is not worth it, however long */
  cpu ("58000");
  mc_engine_tick (engine, 110);
  cpu ("56000");                                /* asks for 30, three less */
  mc_engine_tick (engine, 115);
  mc_engine_tick (engine, 400);
  g_assert_cmpint (FRONT, ==, 33);

  /* --- the one that asks for more counts: the second disk warms up --- */
  cpu ("40000");
  mc_engine_tick (engine, 405);
  mc_engine_tick (engine, 440);
  g_assert_cmpint (CASE, ==, 20);
  fake_set (root, "hwmon2", "temp1_input", "70000");
  mc_engine_tick (engine, 445);
  g_assert_cmpint (CASE, ==, 50);
  g_assert_cmpint (FRONT, ==, 20);              /* not its business */
  fake_set (root, "hwmon2", "temp1_input", "42850");
  mc_engine_tick (engine, 450);
  mc_engine_tick (engine, 480);
  g_assert_cmpint (CASE, ==, 20);

  /* --- a speed that someone else changed comes back within a minute --- */
  fake_set (root, "hwmon4", "pwm1", "0");
  mc_engine_tick (engine, 485);
  mc_engine_tick (engine, 545);
  g_assert_cmpint (FRONT, ==, 20);

  /* --- the sensor of the processor is gone: safe speed. The disk curve
   *     still sees, and the counterproof is every step above. --- */
  path = fake_path (root, "hwmon5", "temp1_input");
  moved = fake_path (root, "hwmon5", "gone");
  g_assert_cmpint (g_rename (path, moved), ==, 0);
  mc_engine_tick (engine, 550);
  g_assert_cmpint (FRONT, ==, 60);
  g_assert_cmpint (CASE, ==, 60);
  g_assert_cmpint (PUMP, ==, 60);
  /* it says nonsense: the same */
  g_assert_cmpint (g_rename (moved, path), ==, 0);
  cpu ("-40000");
  mc_engine_tick (engine, 555);
  g_assert_cmpint (FRONT, ==, 60);
  /* it is back: down again, after the delay */
  cpu ("40000");
  mc_engine_tick (engine, 560);
  g_assert_cmpint (FRONT, ==, 60);
  mc_engine_tick (engine, 590);
  g_assert_cmpint (FRONT, ==, 20);
  g_assert_cmpint (PUMP, ==, 40);
  g_free (path);
  g_free (moved);

  /* --- critical: everything on that curve at full speed, at once --- */
  cpu ("89000");
  mc_engine_tick (engine, 595);
  g_assert_cmpint (FRONT, ==, 100);
  cpu ("91000");
  mc_engine_tick (engine, 600);
  g_assert_cmpint (FRONT, ==, 100);
  g_assert_cmpint (CASE, ==, 100);
  cpu ("40000");
  mc_engine_tick (engine, 605);
  mc_engine_tick (engine, 640);
  g_assert_cmpint (FRONT, ==, 20);

  /* --- a fan that refuses the speed does not stop the others, and is
   *     written again when it takes it --- */
  path = fake_path (root, "hwmon4", "pwm1");
  moved = fake_path (root, "hwmon4", "pwm1.aside");
  g_assert_cmpint (g_rename (path, moved), ==, 0);
  g_assert_cmpint (g_mkdir (path, 0755), ==, 0);
  cpu ("65000");
  mc_engine_tick (engine, 645);
  g_assert_cmpint (CASE, ==, 45);               /* whole: written */
  g_assert_cmpint (mc_engine_duty (engine, "corsaircpro/pwm1"), ==, -1);
  g_assert_cmpint (g_rmdir (path), ==, 0);
  g_assert_cmpint (g_rename (moved, path), ==, 0);
  g_assert_cmpint (FRONT, ==, 20);              /* what it had before */
  mc_engine_tick (engine, 650);
  g_assert_cmpint (FRONT, ==, 45);
  g_free (path);
  g_free (moved);

  /* --- the controller is unplugged and comes back under another number --- */
  path = g_build_filename (root, "hwmon4", NULL);
  moved = g_build_filename (root, "hwmon4.away", NULL);
  g_assert_cmpint (g_rename (path, moved), ==, 0);
  mc_engine_tick (engine, 655);                 /* nothing to write on: no crash */
  g_assert_cmpint (mc_engine_duty (engine, "corsaircpro/pwm1"), ==, -1);
  g_free (path);
  path = g_build_filename (root, "hwmon12", NULL);
  g_assert_cmpint (g_rename (moved, path), ==, 0);
  fake_set (root, "hwmon12", "pwm1", "153");    /* it woke up with its own idea */
  mc_engine_tick (engine, 660);
  g_assert_cmpint (written ("hwmon12", "pwm1"), ==, 45);
  g_assert_cmpint (written ("hwmon12", "pwm6"), ==, 66);    /* 40 + 15 * 60 / 35 */
  g_assert_cmpint (g_rename (path, moved), ==, 0);
  g_free (path);
  path = g_build_filename (root, "hwmon4", NULL);
  g_assert_cmpint (g_rename (moved, path), ==, 0);
  g_free (path);
  g_free (moved);
  mc_engine_tick (engine, 665);
  mc_engine_tick (engine, 670);
  g_assert_cmpint (FRONT, ==, 45);

  /* --- leaving: the safe speed on every channel --- */
  mc_engine_failsafe (engine);
  g_assert_cmpint (FRONT, ==, 60);
  g_assert_cmpint (CASE, ==, 60);
  g_assert_cmpint (PUMP, ==, 60);
  mc_engine_free (engine);

  /* --- profiles: quiet starts 5 degrees later, performance 10 earlier,
   *     full is full; the same 58 degrees gave 33 above --- */
  cpu ("58000");
  engine = engine_with ("profile=balanced", "profile=quiet");
  mc_engine_tick (engine, 0);
  g_assert_cmpint (FRONT, ==, 25);              /* as 53 degrees */
  mc_engine_free (engine);
  engine = engine_with ("profile=balanced", "profile=performance");
  mc_engine_tick (engine, 0);
  g_assert_cmpint (FRONT, ==, 52);              /* as 68 degrees: 45 + 3 * 30 / 13 */
  mc_engine_free (engine);
  engine = engine_with ("profile=balanced", "profile=full");
  mc_engine_tick (engine, 0);
  g_assert_cmpint (FRONT, ==, 100);
  g_assert_cmpint (PUMP, ==, 100);
  mc_engine_free (engine);
  /* quiet does not move the critical temperature */
  cpu ("90000");
  engine = engine_with ("profile=balanced", "profile=quiet");
  mc_engine_tick (engine, 0);
  g_assert_cmpint (FRONT, ==, 100);
  mc_engine_free (engine);

  /* --- by hand: the speed that was asked, at once, up and down --- */
  cpu ("70000");
  engine = engine_with ("name=Front\nmode=auto", "name=Front\nmode=manual\nmanual=35");
  mc_engine_tick (engine, 0);
  g_assert_cmpint (FRONT, ==, 35);
  g_assert_cmpint (CASE, ==, 57);               /* automatic: 45 + 5 * 30 / 13 */
  /* by hand does not mean blind: critical wins, and gives back after */
  cpu ("92000");
  mc_engine_tick (engine, 5);
  g_assert_cmpint (FRONT, ==, 100);
  cpu ("70000");
  mc_engine_tick (engine, 10);
  g_assert_cmpint (FRONT, ==, 35);
  mc_engine_free (engine);
  /* never below its minimum */
  engine = engine_with ("name=Front\nmode=auto", "name=Front\nmode=manual\nmanual=5");
  mc_engine_tick (engine, 0);
  g_assert_cmpint (FRONT, ==, 20);
  mc_engine_free (engine);

  /* --- a pump is never stopped: by hand at zero, with no minimum written.
   *     The same request on a fan (minimum taken away) does stop it. --- */
  engine = engine_with ("curves=pump\npump=true", "mode=manual\nmanual=0\npump=true");
  mc_engine_tick (engine, 0);
  g_assert_cmpint (PUMP, ==, MC_PUMP_FLOOR);
  mc_engine_free (engine);
  engine = engine_with ("curves=pump\npump=true", "mode=manual\nmanual=0\npump=false");
  mc_engine_tick (engine, 0);
  g_assert_cmpint (PUMP, ==, 0);
  mc_engine_free (engine);

  /* --- a new configuration: the new speed, and the channel that is no
   *     longer in it goes to the safe speed --- */
  cpu ("40000");
  engine = engine_with (NULL, NULL);
  mc_engine_tick (engine, 0);
  g_assert_cmpint (CASE, ==, 20);
  {
    GString *changed = g_string_new (text);
    gchar *cut = strstr (changed->str, "[channel corsaircpro/pwm2]");
    gchar *next = strstr (cut + 1, "[channel");

    g_string_erase (changed, cut - changed->str, next - cut);
    g_string_replace (changed, "profile=balanced", "profile=full", 1);
    mc_engine_set_config (engine, mc_config_parse (changed->str, NULL));
    g_string_free (changed, TRUE);
  }
  g_assert_cmpint (CASE, ==, 60);
  mc_engine_tick (engine, 5);
  g_assert_cmpint (FRONT, ==, 100);
  g_assert_cmpint (CASE, ==, 60);
  mc_engine_free (engine);

  /* --- a curve of a card that is not in this computer (no NVIDIA, or a
   *     driver that does not answer): the fan that has another curve
   *     follows that one, the fan that has only it goes to the safe speed.
   *     The counterproof is above: a sensor of a chip that IS here and
   *     cannot be read puts both at the safe speed. --- */
  cpu ("40000");
  engine = engine_with ("[curve disk]\nsensors=nvme@nvme0/temp1;nvme@nvme1/temp1",
                        "[curve disk]\nsensors=nvidia0/temp1");
  mc_engine_tick (engine, 0);
  g_assert_cmpint (FRONT, ==, 20);
  g_assert_cmpint (CASE, ==, 20);
  cpu ("58000");
  mc_engine_tick (engine, 5);
  g_assert_cmpint (CASE, ==, 33);
  cpu ("40000");
  mc_engine_free (engine);
  {
    GString *changed = g_string_new (text);
    McConfig *config;

    g_string_replace (changed, "sensors=nvme@nvme0/temp1;nvme@nvme1/temp1", "sensors=nvidia0/temp1", 1);
    g_string_replace (changed, "curves=cpu;disk", "curves=disk", 1);
    config = mc_config_parse (changed->str, NULL);
    g_assert_nonnull (config);
    engine = mc_engine_new (config, root, FALSE);
    g_string_free (changed, TRUE);
    mc_engine_tick (engine, 0);
    g_assert_cmpint (FRONT, ==, 20);
    g_assert_cmpint (CASE, ==, 60);
    mc_engine_free (engine);
  }

  /* --- a fan the firmware drives: taken when it is in the configuration,
   *     given back on leaving --- */
  engine = engine_with ("[channel corsaircpro/pwm1]", "[channel nct6798/pwm3]");
  mc_engine_tick (engine, 0);
  g_assert_cmpint (fake_get (root, "hwmon7", "pwm3_enable"), ==, 1);
  g_assert_cmpint (written ("hwmon7", "pwm3"), ==, 20);
  mc_engine_failsafe (engine);
  g_assert_cmpint (written ("hwmon7", "pwm3"), ==, 60);
  g_assert_cmpint (fake_get (root, "hwmon7", "pwm3_enable"), ==, 5);
  mc_engine_free (engine);

  /* --- a dry run writes nothing --- */
  fake_set (root, "hwmon4", "pwm1", "7");
  {
    McConfig *config = mc_config_parse (text, NULL);

    engine = mc_engine_new (config, root, TRUE);
    mc_engine_tick (engine, 0);
    mc_engine_failsafe (engine);
    g_assert_cmpint (fake_get (root, "hwmon4", "pwm1"), ==, 7);
    mc_engine_free (engine);
  }

  /* --- the regulator died without a word: who comes after puts the safe
   *     speed, with the configuration and without --- */
  {
    McConfig *config = mc_config_parse (text, NULL);

    fake_set (root, "hwmon4", "pwm6", "0");
    mc_failsafe_now (config, root);
    g_assert_cmpint (FRONT, ==, 60);
    g_assert_cmpint (PUMP, ==, 60);
    mc_config_free (config);
    fake_set (root, "hwmon4", "pwm2", "0");
    fake_set (root, "hwmon7", "pwm3", "70");
    mc_failsafe_now (NULL, root);
    g_assert_cmpint (CASE, ==, 60);
    g_assert_cmpint (fake_get (root, "hwmon7", "pwm3"), ==, 70);   /* the firmware has it */
  }

  fake_remove (root);
  g_free (root);
  return 0;
}
