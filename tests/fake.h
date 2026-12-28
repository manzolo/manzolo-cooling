/* fake.h - a folder made like /sys/class/hwmon, for the tests: the chips of
 * the machine this program was born on, with numbers that are known. */
#ifndef MANZOLO_COOLING_FAKE_H
#define MANZOLO_COOLING_FAKE_H

#include <glib.h>
#include <glib/gstdio.h>
#include <stdlib.h>
#include <unistd.h>

static inline gchar *
fake_path (const gchar *root, const gchar *chip, const gchar *file)
{
  return g_build_filename (root, chip, file, NULL);
}

static inline void
fake_set (const gchar *root, const gchar *chip, const gchar *file, const gchar *text)
{
  gchar *path = fake_path (root, chip, file);
  gchar *line = g_strdup_printf ("%s\n", text);

  g_assert_true (g_file_set_contents (path, line, -1, NULL));
  g_free (line);
  g_free (path);
}

static inline glong
fake_get (const gchar *root, const gchar *chip, const gchar *file)
{
  gchar *path = fake_path (root, chip, file);
  gchar *text = NULL;
  glong value;

  g_assert_true (g_file_get_contents (path, &text, NULL, NULL));
  value = strtol (text, NULL, 10);
  g_free (text);
  g_free (path);
  return value;
}

/* A chip: its folder, its name, and the device it sits on. */
static inline void
fake_chip (const gchar *root, const gchar *chip, const gchar *name, const gchar *where)
{
  gchar *dir = g_build_filename (root, chip, NULL);
  gchar *device = g_build_filename (root, "devices", where, NULL);
  gchar *link = g_build_filename (dir, "device", NULL);

  g_assert_cmpint (g_mkdir_with_parents (dir, 0755), ==, 0);
  g_assert_cmpint (g_mkdir_with_parents (device, 0755), ==, 0);
  g_assert_cmpint (symlink (device, link), ==, 0);
  fake_set (root, chip, "name", name);
  g_free (link);
  g_free (device);
  g_free (dir);
}

/* The machine: processor at 40, a controller with two fans and a pump at
 * 20%, two disks, a chip of the board that the firmware drives, a probe
 * that is not plugged in. */
static inline gchar *
fake_machine (void)
{
  gchar *root = g_dir_make_tmp ("manzolo-cooling-XXXXXX", NULL);

  g_assert_nonnull (root);
  fake_chip (root, "hwmon5", "coretemp", "coretemp.0");
  fake_set (root, "hwmon5", "temp1_input", "40000");
  fake_set (root, "hwmon5", "temp1_label", "Package id 0");
  fake_set (root, "hwmon5", "temp2_input", "38000");
  fake_set (root, "hwmon5", "temp2_label", "Core 0");

  fake_chip (root, "hwmon4", "corsaircpro", "0003:1B1C:0C10.0004");
  fake_set (root, "hwmon4", "pwm1", "51");
  fake_set (root, "hwmon4", "pwm2", "51");
  fake_set (root, "hwmon4", "pwm6", "51");
  fake_set (root, "hwmon4", "fan1_input", "560");
  fake_set (root, "hwmon4", "fan1_label", "fan1 4pin");
  fake_set (root, "hwmon4", "fan2_input", "570");
  fake_set (root, "hwmon4", "fan6_input", "800");
  fake_set (root, "hwmon4", "temp1_input", "25800");

  fake_chip (root, "hwmon1", "nvme", "nvme0");
  fake_set (root, "hwmon1", "temp1_input", "31850");
  fake_set (root, "hwmon1", "temp1_label", "Composite");
  {
    gchar *model = g_build_filename (root, "devices", "nvme0", "model", NULL);

    g_assert_true (g_file_set_contents (model, "Fake Disk 1TB   \n", -1, NULL));
    g_free (model);
  }
  fake_chip (root, "hwmon2", "nvme", "nvme1");
  fake_set (root, "hwmon2", "temp1_input", "42850");
  fake_set (root, "hwmon2", "temp10_input", "50000");
  fake_set (root, "hwmon2", "temp2_input", "46850");

  fake_chip (root, "hwmon6", "asusec", "asus-ec-sensors");
  fake_set (root, "hwmon6", "temp4_input", "-40000");
  fake_set (root, "hwmon6", "temp4_label", "T_Sensor");

  /* a /sys with one disk on a SATA port, one on USB, and the name of the board */
  {
    gchar *sys = g_build_filename (root, "sys", NULL);
    gchar *blocks = g_build_filename (sys, "block", NULL);
    gchar *dmi = g_build_filename (sys, "class", "dmi", "id", NULL);
    gchar *sda = g_build_filename (blocks, "sda", NULL), *sdd = g_build_filename (blocks, "sdd", NULL);
    gchar *vendor = g_build_filename (dmi, "board_vendor", NULL);

    g_assert_cmpint (g_mkdir_with_parents (blocks, 0755), ==, 0);
    g_assert_cmpint (g_mkdir_with_parents (dmi, 0755), ==, 0);
    g_assert_cmpint (symlink ("../devices/pci0000:00/0000:00:17.0/ata1/host0/target0:0:0/0:0:0:0/block/sda", sda), ==, 0);
    g_assert_cmpint (symlink ("../devices/pci0000:00/0000:00:14.0/usb2/2-5/host6/block/sdd", sdd), ==, 0);
    g_assert_true (g_file_set_contents (vendor, "Fake Boards Inc.\n", -1, NULL));
    g_setenv ("MANZOLO_COOLING_SYS", sys, TRUE);
    /* lights: a Lighting Node Pro, and a Commander Pro, which is not driven as one */
    {
      gchar *dev = g_build_filename (root, "dev", NULL);
      gchar *node = g_build_filename (dev, "hidraw4", NULL);
      gchar *lnp = g_build_filename (sys, "class", "hidraw", "hidraw4", "device", NULL);
      gchar *cpro = g_build_filename (sys, "class", "hidraw", "hidraw3", "device", NULL);
      gchar *lnp_file = g_build_filename (lnp, "uevent", NULL), *cpro_file = g_build_filename (cpro, "uevent", NULL);

      g_assert_cmpint (g_mkdir_with_parents (dev, 0755), ==, 0);
      g_assert_cmpint (g_mkdir_with_parents (lnp, 0755), ==, 0);
      g_assert_cmpint (g_mkdir_with_parents (cpro, 0755), ==, 0);
      g_assert_true (g_file_set_contents (node, "", 0, NULL));
      {
        gchar *other = g_build_filename (dev, "hidraw3", NULL);

        g_assert_true (g_file_set_contents (other, "", 0, NULL));
        g_free (other);
      }
      g_assert_true (g_file_set_contents (lnp_file, "DRIVER=hid-generic\nHID_ID=0003:00001B1C:00000C0B\n"
                                          "HID_NAME=Corsair Lighting Node PRO\nHID_UNIQ=FAKE01\n", -1, NULL));
      g_assert_true (g_file_set_contents (cpro_file, "DRIVER=corsair-cpro\nHID_ID=0003:00001B1C:00000C10\n"
                                          "HID_NAME=Corsair Commander PRO\nHID_UNIQ=\n", -1, NULL));
      /* the SMBus of an Intel board with two modules of memory, and a bus that is not one */
      {
        gchar *i2c = g_build_filename (sys, "bus", "i2c", "devices", NULL);
        gchar *bus = g_build_filename (i2c, "i2c-0", NULL), *other_bus = g_build_filename (i2c, "i2c-1", NULL);
        gchar *said = g_build_filename (bus, "name", NULL), *other_said = g_build_filename (other_bus, "name", NULL);
        gchar *first = g_build_filename (i2c, "0-0050", NULL), *third = g_build_filename (i2c, "0-0052", NULL);
        gchar *stray = g_build_filename (i2c, "1-0051", NULL), *file = g_build_filename (dev, "i2c-0", NULL);

        g_assert_cmpint (g_mkdir_with_parents (bus, 0755), ==, 0);
        g_assert_cmpint (g_mkdir_with_parents (other_bus, 0755), ==, 0);
        g_assert_cmpint (g_mkdir_with_parents (first, 0755), ==, 0);
        g_assert_cmpint (g_mkdir_with_parents (third, 0755), ==, 0);
        g_assert_cmpint (g_mkdir_with_parents (stray, 0755), ==, 0);
        g_assert_true (g_file_set_contents (said, "SMBus I801 adapter at efa0\n", -1, NULL));
        g_assert_true (g_file_set_contents (other_said, "NVIDIA i2c adapter 1 at 1:00.0\n", -1, NULL));
        g_assert_true (g_file_set_contents (file, "", 0, NULL));
        g_free (file);
        g_free (stray);
        g_free (third);
        g_free (first);
        g_free (other_said);
        g_free (said);
        g_free (other_bus);
        g_free (bus);
        g_free (i2c);
      }
      {
        gchar *state = g_build_filename (root, "state", NULL);

        g_setenv ("MANZOLO_COOLING_STATE", state, TRUE);
        g_free (state);
      }
      g_setenv ("MANZOLO_COOLING_DEV", dev, TRUE);
      g_free (cpro_file);
      g_free (lnp_file);
      g_free (cpro);
      g_free (lnp);
      g_free (node);
      g_free (dev);
    }
    g_free (vendor);
    g_free (sda);
    g_free (sdd);
    g_free (dmi);
    g_free (blocks);
    g_free (sys);
  }
  fake_chip (root, "hwmon7", "nct6798", "nct6775.656");
  fake_set (root, "hwmon7", "pwm3", "70");
  fake_set (root, "hwmon7", "pwm3_enable", "5");
  fake_set (root, "hwmon7", "fan3_input", "650");
  /* its temperatures: one that is true, a spare input with nothing on it, one that says nothing */
  fake_set (root, "hwmon7", "temp1_input", "28000");
  fake_set (root, "hwmon7", "temp1_label", "SYSTIN");
  fake_set (root, "hwmon7", "temp7_input", "96000");
  fake_set (root, "hwmon7", "temp7_label", "AUXTIN4");
  fake_set (root, "hwmon7", "temp11_input", "0");
  fake_set (root, "hwmon7", "temp11_label", "PCH_CHIP_TEMP");
  return root;
}

static inline void
fake_remove (const gchar *root)
{
  gchar *argv[] = { "rm", "-rf", "--", (gchar *) root, NULL };

  g_assert_true (g_str_has_prefix (root, g_get_tmp_dir ()));
  g_spawn_sync (NULL, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL);
}

#endif
