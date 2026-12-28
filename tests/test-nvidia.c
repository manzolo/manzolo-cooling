/* test-nvidia.c - the module of the NVIDIA cards with a library that says
 * what a file tells it to: a temperature that is known, a card that stops
 * answering, a driver that is not there. */
#include "engine.h"
#include "fake.h"

static gchar *state;

static void
gpu (const gchar *word)
{
  g_assert_true (g_file_set_contents (state, word, -1, NULL));
}

int
main (int argc, char **argv)
{
  const gchar *library = g_getenv ("FAKE_NVML");
  gchar *root = fake_machine ();
  McInventory *inventory;
  McSensor *sensor;
  McEngine *engine;
  gdouble celsius = 0;
  guint without;

  g_assert_nonnull (library);
  mc_log_quiet (TRUE);
  state = g_build_filename (root, "nvml-state", NULL);
  g_setenv ("FAKE_NVML_STATE", state, TRUE);
  gpu ("46");

  /* no library named: the machine of the other tests, and nothing more */
  g_unsetenv ("MANZOLO_COOLING_NVML");
  inventory = mc_inventory_scan (root);
  without = inventory->sensors->len;
  g_assert_null (mc_inventory_sensor (inventory, "nvidia0/temp1"));
  mc_inventory_free (inventory);

  /* the library: one sensor more, with the name of the card */
  g_setenv ("MANZOLO_COOLING_NVML", library, TRUE);
  inventory = mc_inventory_scan (root);
  g_assert_cmpuint (inventory->sensors->len, ==, without + 1);
  sensor = mc_inventory_sensor (inventory, "nvidia0/temp1");
  g_assert_nonnull (sensor);
  g_assert_cmpstr (sensor->label, ==, "Fake GPU");
  g_assert_true (mc_sensor_read (sensor, &celsius));
  g_assert_cmpfloat (celsius, ==, 46.0);
  gpu ("71");
  g_assert_true (mc_sensor_read (sensor, &celsius));
  g_assert_cmpfloat (celsius, ==, 71.0);
  /* the card stops answering: not a temperature, and not the one of before */
  gpu ("lost");
  celsius = -1;
  g_assert_false (mc_sensor_read (sensor, &celsius));
  g_assert_cmpfloat (celsius, ==, -1.0);
  mc_inventory_free (inventory);

  /* a library that is not there, a driver that is not loaded: no sensor,
   * and the rest of the machine as it was */
  g_setenv ("MANZOLO_COOLING_NVML", "/nonexistent/libnvidia-ml.so.1", TRUE);
  inventory = mc_inventory_scan (root);
  g_assert_cmpuint (inventory->sensors->len, ==, without);
  mc_inventory_free (inventory);
  g_setenv ("MANZOLO_COOLING_NVML", library, TRUE);
  gpu ("down");
  inventory = mc_inventory_scan (root);
  g_assert_cmpuint (inventory->sensors->len, ==, without);
  mc_inventory_free (inventory);
  g_setenv ("MANZOLO_COOLING_NVML", "", TRUE);
  gpu ("46");
  inventory = mc_inventory_scan (root);
  g_assert_cmpuint (inventory->sensors->len, ==, without);
  mc_inventory_free (inventory);
  g_setenv ("MANZOLO_COOLING_NVML", library, TRUE);

  /* the regulator: a fan on the card and on the processor, the hotter wins */
  engine = mc_engine_new (mc_config_parse (
      "[curve cpu]\nsensors=coretemp/temp1\npoints=50:20 85:100\n"
      "[curve gpu]\nsensors=nvidia0/temp1\npoints=60:20 80:80\n"
      "[channel corsaircpro/pwm1]\nname=Case\ncurves=cpu;gpu\nmin=20\n"
      "[channel corsaircpro/pwm2]\nname=Radiator\ncurves=cpu\nmin=20\n", NULL), root, FALSE);
  mc_engine_tick (engine, 0);
  g_assert_cmpint (mc_engine_duty (engine, "corsaircpro/pwm1"), ==, 20);
  gpu ("70");
  mc_engine_tick (engine, 5);
  g_assert_cmpint (mc_engine_duty (engine, "corsaircpro/pwm1"), ==, 50);
  g_assert_cmpint (mc_engine_duty (engine, "corsaircpro/pwm2"), ==, 20);   /* not its business */
  /* the card is lost: safe speed for who looks at it, and only for it */
  gpu ("lost");
  mc_engine_tick (engine, 10);
  g_assert_cmpint (mc_engine_duty (engine, "corsaircpro/pwm1"), ==, 60);
  g_assert_cmpint (mc_engine_duty (engine, "corsaircpro/pwm2"), ==, 20);
  mc_engine_tick (engine, 15);
  g_assert_cmpint (mc_engine_duty (engine, "corsaircpro/pwm1"), ==, 60);
  /* it answers again: it is asked anew, and the fan comes down after the delay */
  gpu ("46");
  mc_engine_tick (engine, 20);
  mc_engine_tick (engine, 25);
  mc_engine_tick (engine, 60);
  g_assert_cmpint (mc_engine_duty (engine, "corsaircpro/pwm1"), ==, 20);
  gpu ("80");
  mc_engine_tick (engine, 65);
  g_assert_cmpint (mc_engine_duty (engine, "corsaircpro/pwm1"), ==, 80);
  mc_engine_free (engine);

  g_free (state);
  fake_remove (root);
  g_free (root);
  return 0;
}
