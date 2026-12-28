/* test-config.c - the curves, and a configuration that is right next to the
 * same one with one thing wrong: the wrong one is refused, each time. */
#include <string.h>

#include "config.h"
#include "fake.h"

static const gchar *good =
  "[daemon]\nprofile=quiet\ninterval=5\nfailsafe=60\ndown-deadband=5\ndown-delay=30\n"
  "[curve cpu]\nsensors=coretemp/temp1; coretemp/temp2\npoints=50:20 65:45 78:75 85:100\ncritical=90\n"
  "[curve pump]\nsensors=coretemp/temp1\npoints=50:40 85:100\n"
  "[channel corsaircpro/pwm1]\nname=Front\nmode=auto\ncurves=cpu\nmin=20\n"
  "[channel corsaircpro/pwm6]\nname=Pump\nmode=manual\nmanual=70\ncurves=pump;cpu\npump=true\n";

/* The good one with `from` turned into `to`: it must be refused, and the
 * reason must name `about`. */
static void
refused (const gchar *from, const gchar *to, const gchar *about)
{
  GString *text = g_string_new (good);
  GError *error = NULL;
  McConfig *config;

  g_assert_cmpuint (g_string_replace (text, from, to, 1), ==, 1);
  config = mc_config_parse (text->str, &error);
  if (config != NULL)
    g_error ("taken with \"%s\" in place of \"%s\"", to, from);
  g_assert_nonnull (error);
  if (strstr (error->message, about) == NULL)
    g_error ("\"%s\" does not name \"%s\"", error->message, about);
  g_clear_error (&error);
  g_string_free (text, TRUE);
}

int
main (int argc, char **argv)
{
  GError *error = NULL;
  GArray *points = mc_points_parse ("50:20 65:45 78:75 85:100", &error);
  McConfig *config;
  McChannel *channel;
  McCurve *curve;
  McProfile profile;

  /* the curve this machine has had since 2026-07-20, with numbers that are known */
  g_assert_no_error (error);
  g_assert_cmpuint (points->len, ==, 4);
  g_assert_cmpint (mc_points_duty (points, 20), ==, 20);
  g_assert_cmpint (mc_points_duty (points, 50), ==, 20);
  g_assert_cmpint (mc_points_duty (points, 58), ==, 33);    /* 20 + 8 * 25 / 15 */
  g_assert_cmpint (mc_points_duty (points, 65), ==, 45);
  g_assert_cmpint (mc_points_duty (points, 71.5), ==, 60);
  g_assert_cmpint (mc_points_duty (points, 85), ==, 100);
  g_assert_cmpint (mc_points_duty (points, 99), ==, 100);
  g_array_free (points, TRUE);

  /* one point is one speed; commas and more spaces are spaces */
  points = mc_points_parse (" 60:35 ", NULL);
  g_assert_cmpint (mc_points_duty (points, 10), ==, 35);
  g_assert_cmpint (mc_points_duty (points, 90), ==, 35);
  g_array_free (points, TRUE);
  points = mc_points_parse ("40:20,  60:20", NULL);
  g_assert_nonnull (points);
  g_array_free (points, TRUE);

  g_assert_null (mc_points_parse ("", NULL));
  g_assert_null (mc_points_parse ("50", NULL));
  g_assert_null (mc_points_parse ("50:20 x", NULL));
  g_assert_null (mc_points_parse ("50:20 40:30", NULL));    /* temperatures going down */
  g_assert_null (mc_points_parse ("50:20 50:30", NULL));    /* the same temperature twice */
  g_assert_null (mc_points_parse ("50:40 60:30", NULL));    /* hotter and slower */
  g_assert_null (mc_points_parse ("50:120", NULL));
  g_assert_null (mc_points_parse ("50:-1", NULL));
  g_assert_null (mc_points_parse ("50:20%", NULL));

  /* profiles */
  g_assert_true (mc_profile_parse ("quiet", &profile));
  g_assert_cmpint (profile, ==, MC_PROFILE_QUIET);
  g_assert_cmpstr (mc_profile_name (MC_PROFILE_FULL), ==, "full");
  g_assert_false (mc_profile_parse ("loud", &profile));
  g_assert_false (mc_profile_parse (NULL, &profile));
  g_assert_cmpint (mc_profile_shift (MC_PROFILE_QUIET), >, 0);
  g_assert_cmpint (mc_profile_shift (MC_PROFILE_BALANCED), ==, 0);
  g_assert_cmpint (mc_profile_shift (MC_PROFILE_PERFORMANCE), <, 0);

  /* the good one */
  config = mc_config_parse (good, &error);
  g_assert_no_error (error);
  g_assert_nonnull (config);
  g_assert_cmpint (config->profile, ==, MC_PROFILE_QUIET);
  g_assert_cmpint (config->interval, ==, 5);
  g_assert_cmpuint (config->curves->len, ==, 2);
  g_assert_cmpuint (config->channels->len, ==, 2);
  curve = mc_config_curve (config, "cpu");
  g_assert_nonnull (curve);
  g_assert_cmpstr (curve->sensors[1], ==, "coretemp/temp2");
  g_assert_null (curve->sensors[2]);
  g_assert_cmpint (curve->critical, ==, 90);
  g_assert_cmpint (mc_config_curve (config, "pump")->critical, ==, 0);
  g_assert_null (mc_config_curve (config, "disk"));
  channel = config->channels->pdata[0];
  g_assert_cmpstr (channel->id, ==, "corsaircpro/pwm1");
  g_assert_cmpstr (channel->name, ==, "Front");
  g_assert_false (channel->manual);
  g_assert_false (channel->pump);
  g_assert_cmpint (channel->min, ==, 20);
  channel = config->channels->pdata[1];
  g_assert_true (channel->manual);
  g_assert_true (channel->pump);
  g_assert_cmpint (channel->manual_duty, ==, 70);
  g_assert_cmpstr (channel->curves[1], ==, "cpu");
  mc_config_free (config);

  /* nothing written: the defaults, and nothing to drive */
  config = mc_config_parse ("", &error);
  g_assert_no_error (error);
  g_assert_cmpint (config->profile, ==, MC_PROFILE_BALANCED);
  g_assert_cmpint (config->failsafe, ==, 60);
  g_assert_cmpuint (config->channels->len, ==, 0);
  mc_config_free (config);

  /* one thing wrong at a time */
  refused ("profile=quiet", "profile=loud", "profile");
  refused ("interval=5", "interval=0", "interval");
  refused ("interval=5", "interval=five", "interval");
  refused ("failsafe=60", "failsafe=10", "failsafe");          /* a safe speed that is not safe */
  refused ("down-delay=30", "down-dealy=30", "down-dealy");     /* a key written wrong */
  refused ("points=50:40 85:100", "points=85:100 50:40", "pump");
  refused ("points=50:40 85:100\n", "", "pump");                /* no points */
  refused ("sensors=coretemp/temp1\n", "sensors= ; \n", "sensors");
  refused ("critical=90", "critical=hot", "critical");
  refused ("mode=auto", "mode=automatic", "mode");
  refused ("curves=cpu\nmin=20", "curves=gpu\nmin=20", "gpu");  /* a curve that is not there */
  refused ("curves=cpu\nmin=20", "min=20", "automatic needs a curve");
  refused ("min=20", "min=200", "min");
  refused ("manual=70", "manual=-5", "manual");
  refused ("[channel corsaircpro/pwm6]", "[channel corsaircpro/pwm1]", "twice");
  refused ("[curve pump]", "[curves pump]", "curves pump");
  refused ("[daemon]", "[daemon", "");

  /* a machine nobody has described: every fan on the package of the processor */
  {
    gchar *root = fake_machine ();
    McInventory *inventory = mc_inventory_scan (root);
    gchar *text = mc_config_default_text (inventory);

    config = mc_config_parse (text, &error);
    g_assert_no_error (error);
    g_assert_cmpuint (config->channels->len, ==, 4);
    g_assert_cmpstr (mc_config_curve (config, "cpu")->sensors[0], ==, "coretemp/temp1");
    g_assert_cmpstr (((McChannel *) config->channels->pdata[0])->name, ==, "fan1 4pin");
    /* nobody knows which one is a pump: none of them goes below what a pump needs */
    for (guint i = 0; i < config->channels->len; i++)
      g_assert_cmpint (((McChannel *) config->channels->pdata[i])->min, >=, MC_PUMP_FLOOR);
    g_assert_cmpint (mc_points_duty (mc_config_curve (config, "cpu")->points, 20), >=, MC_PUMP_FLOOR);
    mc_config_free (config);
    g_free (text);
    mc_inventory_free (inventory);
    fake_remove (root);
    g_free (root);

    /* and one with nothing at all: a configuration that drives nothing */
    inventory = mc_inventory_scan ("/nonexistent/hwmon");
    text = mc_config_default_text (inventory);
    config = mc_config_parse (text, &error);
    g_assert_no_error (error);
    g_assert_cmpuint (config->channels->len, ==, 0);
    mc_config_free (config);
    g_free (text);
    mc_inventory_free (inventory);
  }
  return 0;
}
