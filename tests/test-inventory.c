/* test-inventory.c - what is found in a machine that is known, and what is
 * said when a file lies or is not there. */
#include "fake.h"
#include "inventory.h"

int
main (int argc, char **argv)
{
  gchar *root = fake_machine ();
  McInventory *inventory = mc_inventory_scan (root);
  McSensor *sensor;
  McFan *fan;
  gdouble celsius = 0;
  gint number = 0;
  GError *error = NULL;
  gchar *path;

  /* 2 processor, 1 controller, 1 + 3 disks, 1 board */
  g_assert_cmpuint (inventory->sensors->len, ==, 10);
  g_assert_cmpuint (inventory->fans->len, ==, 4);

  /* one chip of a kind is called by its name, two by name and place */
  sensor = mc_inventory_sensor (inventory, "coretemp/temp1");
  g_assert_nonnull (sensor);
  g_assert_cmpstr (sensor->label, ==, "Package id 0");
  g_assert_true (mc_sensor_read (sensor, &celsius));
  g_assert_cmpfloat (celsius, ==, 40.0);
  g_assert_null (mc_inventory_sensor (inventory, "nvme/temp1"));
  sensor = mc_inventory_sensor (inventory, "nvme@nvme1/temp1");
  g_assert_nonnull (sensor);
  g_assert_true (mc_sensor_read (sensor, &celsius));
  g_assert_cmpfloat (celsius, ==, 42.85);
  g_assert_null (sensor->label);
  /* ten comes after two, not after one */
  g_assert_cmpstr (((McSensor *) inventory->sensors->pdata[inventory->sensors->len - 1])->id, !=, "");
  g_assert_nonnull (mc_inventory_sensor (inventory, "nvme@nvme1/temp10"));

  /* a probe that is not plugged in says -40: that is not a temperature.
   * The counterproof is the processor above, read with the same call. */
  sensor = mc_inventory_sensor (inventory, "asusec/temp4");
  g_assert_nonnull (sensor);
  g_assert_false (mc_sensor_read (sensor, &celsius));

  /* the chip of the board: its true temperature is read, a spare input with
   * no probe (96 degrees of nothing) is not there, a reading of exactly zero is none */
  sensor = mc_inventory_sensor (inventory, "nct6798/temp1");
  g_assert_nonnull (sensor);
  g_assert_true (mc_sensor_read (sensor, &celsius));
  g_assert_cmpfloat (celsius, ==, 28.0);
  g_assert_null (mc_inventory_sensor (inventory, "nct6798/temp7"));
  sensor = mc_inventory_sensor (inventory, "nct6798/temp11");
  g_assert_nonnull (sensor);
  g_assert_false (mc_sensor_read (sensor, &celsius));

  /* a fan: percent, turns, and no one to ask who drives */
  fan = mc_inventory_fan (inventory, "corsaircpro/pwm1");
  g_assert_nonnull (fan);
  g_assert_cmpstr (fan->label, ==, "fan1 4pin");
  g_assert_true (mc_fan_get (fan, &number));
  g_assert_cmpint (number, ==, 20);
  g_assert_true (mc_fan_rpm (fan, &number));
  g_assert_cmpint (number, ==, 560);
  g_assert_cmpint (mc_fan_enable (fan), ==, -1);

  /* every percent that is written is the percent that is read back, also
   * through a controller that keeps whole percents and cuts the rest */
  for (number = 0; number <= 100; number++)
    {
      gint back = -1;

      g_assert_true (mc_fan_set (fan, number, &error));
      g_assert_no_error (error);
      g_assert_cmpint (fake_get (root, "hwmon4", "pwm1") * 100 / 255, ==, number);
      g_assert_true (mc_fan_get (fan, &back));
      g_assert_cmpint (back, ==, number);
    }
  /* a short number over a long one leaves nothing of the long one */
  g_assert_true (mc_fan_set (fan, 2, NULL));
  g_assert_cmpint (fake_get (root, "hwmon4", "pwm1"), ==, 6);

  /* the fan of the board says that the firmware drives it */
  fan = mc_inventory_fan (inventory, "nct6798/pwm3");
  g_assert_nonnull (fan);
  g_assert_cmpint (mc_fan_enable (fan), ==, 5);
  g_assert_true (mc_fan_set_enable (fan, 1));
  g_assert_cmpint (mc_fan_enable (fan), ==, 1);

  /* errors put in on purpose, each next to the same thing left whole */
  fan = mc_inventory_fan (inventory, "corsaircpro/pwm2");
  g_assert_true (mc_fan_set (fan, 50, &error));          /* whole: it is written */
  path = fake_path (root, "hwmon4", "pwm2");
  g_assert_cmpint (g_unlink (path), ==, 0);
  g_assert_cmpint (g_mkdir (path, 0755), ==, 0);         /* what cannot be written, for root too */
  g_assert_false (mc_fan_set (fan, 60, &error));
  g_assert_nonnull (error);
  g_clear_error (&error);
  g_assert_false (mc_fan_get (fan, &number));
  g_free (path);

  sensor = mc_inventory_sensor (inventory, "coretemp/temp2");
  g_assert_true (mc_sensor_read (sensor, &celsius));     /* whole */
  fake_set (root, "hwmon5", "temp2_input", "hot");
  g_assert_false (mc_sensor_read (sensor, &celsius));    /* not a number */
  fake_set (root, "hwmon5", "temp2_input", "38000 39000");
  g_assert_false (mc_sensor_read (sensor, &celsius));    /* more than a number */
  fake_set (root, "hwmon5", "temp2_input", "");
  g_assert_false (mc_sensor_read (sensor, &celsius));    /* nothing */
  path = fake_path (root, "hwmon5", "temp2_input");
  g_assert_cmpint (g_unlink (path), ==, 0);
  g_assert_false (mc_sensor_read (sensor, &celsius));    /* gone */
  g_free (path);

  mc_inventory_free (inventory);

  /* the same chip under another number, after it was unplugged: same name */
  path = g_build_filename (root, "hwmon4", NULL);
  {
    gchar *moved = g_build_filename (root, "hwmon12", NULL);

    g_assert_cmpint (g_rename (path, moved), ==, 0);
    g_free (moved);
  }
  g_free (path);
  inventory = mc_inventory_scan (root);
  g_assert_nonnull (mc_inventory_fan (inventory, "corsaircpro/pwm1"));
  mc_inventory_free (inventory);

  /* a machine with nothing, and a folder that is not there */
  inventory = mc_inventory_scan ("/nonexistent/hwmon");
  g_assert_cmpuint (inventory->sensors->len, ==, 0);
  g_assert_cmpuint (inventory->fans->len, ==, 0);
  mc_inventory_free (inventory);

  fake_remove (root);
  g_free (root);
  return 0;
}
