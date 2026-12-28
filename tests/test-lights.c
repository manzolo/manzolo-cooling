/* test-lights.c - the lights: which devices are taken for one, what is
 * written to them byte by byte, what the configuration and the panel may
 * say. The device is a file. */
#include <glib.h>
#include <glib/gstdio.h>
#include <string.h>

#include "control.h"
#include "fake.h"
#include "lights.h"

static gchar *node;

/* What was written to the device since the last look, and forgotten. */
static guint8 *
written (gsize *length)
{
  gchar *bytes = NULL;

  g_assert_true (g_file_get_contents (node, &bytes, length, NULL));
  g_assert_true (g_file_set_contents (node, "", 0, NULL));
  return (guint8 *) bytes;
}

int
main (void)
{
  gchar *root = fake_machine (), *path = g_build_filename (root, "cooling.conf", NULL), *answer, *file;
  GPtrArray *ports;
  const McLightPort *port;
  McConfig *config;
  McEngine *engine;
  GError *error = NULL;
  guint8 *bytes;
  gsize length;

  node = g_build_filename (root, "dev", "hidraw4", NULL);

  /* --- the Lighting Node Pro has two channels; the Commander Pro, which
   *     the kernel talks to for the fans, is not taken --- */
  ports = mc_lights_scan ();
  g_assert_cmpuint (ports->len, ==, 4);
  /* the Commander Pro says no serial number: named by its kind alone */
  g_assert_cmpstr (((McLightPort *) ports->pdata[0])->id, ==, "corsair-cpro/led1");
  g_assert_true (g_str_has_suffix (((McLightPort *) ports->pdata[1])->node, "/hidraw3"));
  port = mc_lights_find (ports, "corsair-lnp@FAKE01/led2");
  g_assert_nonnull (port);
  g_assert_cmpint (port->channel, ==, 1);
  g_assert_cmpstr (port->node, ==, node);
  g_assert_cmpstr (((McLightPort *) ports->pdata[2])->id, ==, "corsair-lnp@FAKE01/led1");
  g_assert_null (mc_lights_find (ports, "corsair-lnp@FAKE01/led3"));

  /* --- what the file may say --- */
  config = mc_config_parse ("[light corsair-lnp@FAKE01/led2]\nmode=pulse\ncolor=#ff8000\ncolor2=#0000ff\nspeed=slow\nleds=20\nbrightness=40\n", &error);
  g_assert_no_error (error);
  g_assert_cmpuint (config->lights->len, ==, 1);

  /* --- and what is written to the device for it: five reports of 65
   *     bytes, the first always 0 --- */
  g_assert_true (mc_light_apply (port, config->lights->pdata[0], &error));
  bytes = written (&length);
  g_assert_cmpuint (length, ==, 6 * 65);
  {
    static const guint8 reset[] = { 0x00, 0x37, 0x01 }, begin[] = { 0x00, 0x34, 0x01 }, state[] = { 0x00, 0x38, 0x01, 0x01 };
    static const guint8 effect[] = { 0x00, 0x35, 0x01, 0x00, 20, 0x02, 0x02, 0x01, 0x00, 0xff,
                                     0x66, 0x33, 0x00, 0x00, 0x00, 0x66, 0x00 };   /* the colours at 40% */
    static const guint8 commit[] = { 0x00, 0x33, 0xff, 0x00 };
    /* the brightness of the device itself is full: it is on or off, the colours do the rest */
    static const guint8 bright[] = { 0x00, 0x39, 0x01, 100 };

    g_assert_cmpmem (bytes, sizeof reset, reset, sizeof reset);
    g_assert_cmpmem (bytes + 65, sizeof begin, begin, sizeof begin);
    g_assert_cmpmem (bytes + 130, sizeof state, state, sizeof state);
    g_assert_cmpmem (bytes + 195, sizeof effect, effect, sizeof effect);
    g_assert_cmpmem (bytes + 260, sizeof bright, bright, sizeof bright);
    g_assert_cmpmem (bytes + 325, sizeof commit, commit, sizeof commit);
  }
  g_free (bytes);
  mc_config_free (config);

  /* a rainbow has colours of its own; off is a fixed black */
  config = mc_config_parse ("[light corsair-lnp@FAKE01/led1]\nmode=rainbow\n[light corsair-lnp@FAKE01/led2]\nmode=off\ncolor=#ff0000\n", &error);
  g_assert_no_error (error);
  g_assert_true (mc_light_apply (ports->pdata[2], config->lights->pdata[0], &error));
  bytes = written (&length);
  g_assert_cmpint (bytes[195 + 2], ==, 0x00);     /* the first channel */
  g_assert_cmpint (bytes[195 + 5], ==, 0x00);     /* rainbow */
  g_assert_cmpint (bytes[195 + 8], ==, 0x01);     /* its own colours */
  g_free (bytes);
  g_assert_true (mc_light_apply (port, config->lights->pdata[1], &error));
  bytes = written (&length);
  g_assert_cmpint (bytes[195 + 5], ==, 0x04);     /* fixed */
  g_assert_cmpint (bytes[195 + 8], ==, 0x00);
  g_assert_cmpint (bytes[195 + 10] + bytes[195 + 11] + bytes[195 + 12], ==, 0);   /* and no colour sent */
  g_free (bytes);
  mc_config_free (config);

  /* what the file may not say */
  g_assert_null (mc_config_parse ("[light x]\nmode=disco\n", NULL));
  g_assert_null (mc_config_parse ("[light x]\nmode=fixed\ncolor=red\n", NULL));
  g_assert_null (mc_config_parse ("[light x]\nmode=fixed\ncolor=#ff00\n", NULL));
  g_assert_null (mc_config_parse ("[light x]\nmode=fixed\nspeed=ludicrous\n", NULL));
  g_assert_null (mc_config_parse ("[light x]\nmode=fixed\nleds=500\n", NULL));
  /* the rainbow has no colours of ours to dim: the brightness of the device is all there is;
   * and nothing at all is nothing for both */
  {
    McConfig *other = mc_config_parse ("[light corsair-lnp@FAKE01/led2]\nmode=rainbow\nbrightness=40\n", NULL);
    guint8 *told;
    gsize told_length;

    g_free (written (&told_length));
    g_assert_true (mc_light_apply (port, other->lights->pdata[0], NULL));
    told = written (&told_length);
    g_assert_cmpint (told[260 + 1], ==, 0x39);
    g_assert_cmpint (told[260 + 3], ==, 40);
    g_free (told);
    mc_config_free (other);
    other = mc_config_parse ("[light corsair-lnp@FAKE01/led2]\nmode=fixed\ncolor=#ff0000\nbrightness=0\n", NULL);
    g_assert_true (mc_light_apply (port, other->lights->pdata[0], NULL));
    told = written (&told_length);
    g_assert_cmpint (told[260 + 3], ==, 0);
    g_assert_cmpint (told[195 + 10], ==, 0);
    g_free (told);
    mc_config_free (other);
  }
  g_assert_null (mc_config_parse ("[light x]\nmode=fixed\nbrightness=300\n", NULL));
  g_assert_null (mc_config_parse ("[light x]\nmode=fixed\nshine=3\n", NULL));

  /* --- from the panel: written in the file, told to the device, shown --- */
  g_assert_true (g_file_set_contents (path, "# mine\n[daemon]\nprofile=quiet\n", -1, NULL));
  engine = mc_engine_new (mc_config_load (path, NULL), root, FALSE);
  answer = mc_command (engine, path, "status", TRUE, 1);
  g_assert_nonnull (strstr (answer, "[light corsair-lnp@FAKE01/led1]\nlabel=Corsair Lighting Node PRO, channel 1\nset=false"));
  g_free (answer);
  g_free (written (&length));
  g_assert_cmpuint (length, ==, 0);               /* looking tells the device nothing */

  answer = mc_command (engine, path, "light corsair-lnp@FAKE01/led1 fixed #00ff00", TRUE, 2);
  g_assert_cmpstr (answer, ==, "ok");
  g_free (answer);
  bytes = written (&length);
  g_assert_cmpuint (length, ==, 6 * 65);
  g_assert_cmpint (bytes[195 + 10], ==, 0x00);
  g_assert_cmpint (bytes[195 + 11], ==, 0xff);
  g_assert_cmpint (bytes[260 + 1], ==, 0x39);     /* nothing said: full brightness, never the one of the device */
  g_assert_cmpint (bytes[260 + 3], ==, 100);
  g_free (bytes);
  g_assert_true (g_file_get_contents (path, &file, NULL, NULL));
  g_assert_nonnull (strstr (file, "# mine"));
  g_assert_nonnull (strstr (file, "[light corsair-lnp@FAKE01/led1]"));
  g_assert_nonnull (strstr (file, "color=#00ff00"));
  g_free (file);
  answer = mc_command (engine, path, "status", TRUE, 3);
  g_assert_nonnull (strstr (answer, "set=true\nmode=fixed\ncolor=#00ff00"));
  g_free (answer);

  /* a name: written, shown, the device told nothing; and it stays when the effect changes */
  g_free (written (&length));
  answer = mc_command (engine, path, "light-name corsair-lnp@FAKE01/led1 Front strip", TRUE, 3);
  g_assert_cmpstr (answer, ==, "ok");
  g_free (answer);
  answer = mc_command (engine, path, "light-name corsair-lnp@FAKE01/led2 Back strip", TRUE, 3);
  g_assert_cmpstr (answer, ==, "ok");
  g_free (answer);
  g_free (written (&length));
  g_assert_cmpuint (length, ==, 0);
  answer = mc_command (engine, path, "light corsair-lnp@FAKE01/led1 fixed #0000ff", TRUE, 3);
  g_assert_cmpstr (answer, ==, "ok");
  g_free (answer);
  answer = mc_command (engine, path, "status", TRUE, 3);
  g_assert_nonnull (strstr (answer, "name=Front strip"));
  /* the one only named is still as its device has it */
  g_assert_nonnull (strstr (answer, "channel 2\nset=false\nname=Back strip"));
  g_free (answer);
  /* a drawing: one of those there are */
  answer = mc_command (engine, path, "light-icon corsair-lnp@FAKE01/led2 strip", TRUE, 3);
  g_assert_cmpstr (answer, ==, "ok");
  g_free (answer);
  answer = mc_command (engine, path, "light-icon corsair-lnp@FAKE01/led2 unicorn", TRUE, 3);
  g_assert_true (g_str_has_prefix (answer, "error "));
  g_free (answer);
  answer = mc_command (engine, path, "status", TRUE, 3);
  g_assert_nonnull (strstr (answer, "name=Back strip\nicon=strip"));
  g_free (answer);
  /* how many lights: written, shown, and the effect told again with that count */
  g_free (written (&length));
  answer = mc_command (engine, path, "light-leds corsair-lnp@FAKE01/led1 48", TRUE, 3);
  g_assert_cmpstr (answer, ==, "ok");
  g_free (answer);
  {
    guint8 *told = written (&length);

    g_assert_cmpuint (length, ==, 6 * 65);
    g_assert_cmpint (told[195 + 1], ==, 0x35);
    g_assert_cmpint (told[195 + 4], ==, 48);
    g_free (told);
  }
  answer = mc_command (engine, path, "status", TRUE, 3);
  g_assert_nonnull (strstr (answer, "leds=48"));
  g_assert_nonnull (strstr (answer, "leds=40"));     /* the other channel: nobody has counted it */
  g_assert_nonnull (strstr (answer, "name=Front strip"));
  g_free (answer);
  answer = mc_command (engine, path, "light-leds corsair-lnp@FAKE01/led1 0", TRUE, 3);
  g_assert_true (g_str_has_prefix (answer, "error "));
  g_free (answer);
  answer = mc_command (engine, path, "light-leds corsair-lnp@FAKE01/led1 205", TRUE, 3);
  g_assert_true (g_str_has_prefix (answer, "error "));
  g_free (answer);
  answer = mc_command (engine, path, "light-leds corsair-lnp@FAKE01/led1 many", TRUE, 3);
  g_assert_true (g_str_has_prefix (answer, "error "));
  g_free (answer);
  /* the memory: not looked for until somebody says so */
  answer = mc_command (engine, path, "status", TRUE, 3);
  g_assert_nonnull (strstr (answer, "[hint memory]\non=false\nmodules=0"));
  g_assert_null (strstr (answer, "corsair-dimm"));
  g_free (answer);
  answer = mc_command (engine, path, "light corsair-dimm/1 fixed #ff0000", TRUE, 3);
  g_assert_true (g_str_has_prefix (answer, "error "));
  g_free (answer);
  answer = mc_command (engine, path, "memory-lights on", TRUE, 3);
  g_assert_cmpstr (answer, ==, "ok");
  g_free (answer);
  answer = mc_command (engine, path, "status", TRUE, 3);
  /* two modules in the tree (0x50 and 0x52): a light each, the first and the third */
  g_assert_nonnull (strstr (answer, "[light corsair-dimm/1]\nlabel=Corsair memory with lights, module 1\nkind=memory\nset=false"));
  g_assert_nonnull (strstr (answer, "[light corsair-dimm/3]"));
  g_assert_null (strstr (answer, "[light corsair-dimm/2]"));
  g_assert_nonnull (strstr (answer, "[hint memory]\non=true\nmodules=2"));
  g_free (answer);
  {
    gchar *bus = g_build_filename (root, "dev", "i2c-0", NULL);
    guint8 *told = NULL;
    gsize told_length = 0;

    /* finding them wrote nothing */
    g_assert_true (g_file_get_contents (bus, (gchar **) &told, &told_length, NULL));
    g_assert_cmpuint (told_length, ==, 0);
    g_free (told);
    /* an effect the memory has not */
    answer = mc_command (engine, path, "light corsair-dimm/1 blink #ff0000", TRUE, 3);
    g_assert_true (g_str_has_prefix (answer, "error "));
    g_free (answer);
    /* the wave of the rainbow, as the program of the maker writes it: only the effect, to that module alone */
    answer = mc_command (engine, path, "light corsair-dimm/1 rainbow #000000 #000000 medium 100", TRUE, 3);
    g_assert_cmpstr (answer, ==, "ok");
    g_free (answer);
    g_assert_true (g_file_get_contents (bus, (gchar **) &told, &told_length, NULL));
    g_assert_cmpuint (told_length, ==, 22);
    {
      static const guint8 known[] = { 0x58, 0x01, 0x03, 0x01, 0x01, 0x03, 0x00, 0x00, 0x00, 0xff, 0x00, 0x00, 0x00, 0xff,
                                      0, 0, 0, 0, 0, 0, 0, 0 };

      g_assert_cmpmem (told, told_length, known, sizeof known);
    }
    g_free (told);
    /* an effect with two colours at 40%: dimmed in the colours, the byte after each left full */
    g_assert_true (g_file_set_contents (bus, "", 0, NULL));
    answer = mc_command (engine, path, "light corsair-dimm/1 pulse #ff8000 #0000ff medium 40", TRUE, 3);
    g_assert_cmpstr (answer, ==, "ok");
    g_free (answer);
    g_assert_true (g_file_get_contents (bus, (gchar **) &told, &told_length, NULL));
    g_assert_cmpuint (told_length, ==, 22);
    {
      static const guint8 dimmed[] = { 0x66, 0x33, 0x00, 0xff, 0x00, 0x00, 0x66, 0xff };

      g_assert_cmpmem (told + 2 + 4, 8, dimmed, sizeof dimmed);
    }
    g_free (told);
    /* one colour at half brightness on the third: its ten colours first, then the effect */
    g_assert_true (g_file_set_contents (bus, "", 0, NULL));
    answer = mc_command (engine, path, "light corsair-dimm/3 fixed #0000ff #000000 slow 50", TRUE, 3);
    g_assert_cmpstr (answer, ==, "ok");
    g_free (answer);
    g_assert_true (g_file_get_contents (bus, (gchar **) &told, &told_length, NULL));
    g_assert_cmpuint (told_length, ==, 42 + 22);
    g_assert_cmpint (told[0], ==, 0x5a);
    g_assert_cmpint (told[1], ==, 0x02);
    g_assert_cmpint (told[2 + 2], ==, 0x7f);
    g_assert_cmpint (told[2 + 3], ==, 0xff);
    g_assert_cmpint (told[2 + 38], ==, 0x7f);
    g_assert_cmpint (told[42], ==, 0x5a);
    g_assert_cmpint (told[43], ==, 0x01);
    g_assert_cmpint (told[44], ==, 0x10);     /* fixed */
    g_assert_cmpint (told[45], ==, 0x00);     /* slow: 0 here, the other way round from the strips */
    g_free (told);
    /* told again at a start: what is saved there already is not written again */
    g_assert_true (g_file_set_contents (bus, "", 0, NULL));
    mc_lights_apply_all (mc_engine_config (engine));
    g_assert_true (g_file_get_contents (bus, (gchar **) &told, &told_length, NULL));
    g_assert_cmpuint (told_length, ==, 0);
    g_free (told);
    /* all the lights off: the memory goes black, the strips are told "off", every effect stays in the file */
    g_free (written (&length));
    answer = mc_command (engine, path, "lights off", TRUE, 3);
    g_assert_cmpstr (answer, ==, "ok");
    g_free (answer);
    g_assert_true (g_file_get_contents (bus, (gchar **) &told, &told_length, NULL));
    g_assert_cmpuint (told_length, ==, 2 * (42 + 22));
    g_assert_cmpint (told[2 + 2], ==, 0x00);
    g_free (told);
    {
      guint8 *strip = written (&length);

      g_assert_cmpuint (length, >=, 6 * 65);
      g_assert_cmpint (strip[195 + 5], ==, 0x04);     /* a fixed colour... */
      g_assert_cmpint (strip[195 + 10], ==, 0x00);    /* ...which is black */
      g_free (strip);
    }
    answer = mc_command (engine, path, "status", TRUE, 3);
    g_assert_nonnull (strstr (answer, "lights-off=true"));
    g_assert_nonnull (strstr (answer, "mode=pulse"));
    g_free (answer);
    /* chosen while they are off: kept, not shown */
    g_assert_true (g_file_set_contents (bus, "", 0, NULL));
    answer = mc_command (engine, path, "light corsair-dimm/1 fixed #00ff00", TRUE, 3);
    g_assert_cmpstr (answer, ==, "ok");
    g_free (answer);
    g_assert_true (g_file_get_contents (bus, (gchar **) &told, &told_length, NULL));
    g_assert_cmpuint (told_length, ==, 0);
    g_free (told);
    /* on again: each as it was given */
    answer = mc_command (engine, path, "lights on", TRUE, 3);
    g_assert_cmpstr (answer, ==, "ok");
    g_free (answer);
    g_assert_true (g_file_get_contents (bus, (gchar **) &told, &told_length, NULL));
    g_assert_cmpuint (told_length, ==, 2 * (42 + 22));
    g_assert_cmpint (told[0], ==, 0x58);
    g_assert_cmpint (told[2 + 1], ==, 0xff);          /* the green chosen in the dark */
    g_free (told);
    g_free (written (&length));
    g_assert_true (g_file_set_contents (bus, "", 0, NULL));
    g_free (bus);
  }
  answer = mc_command (engine, path, "memory-lights off", TRUE, 3);
  g_assert_cmpstr (answer, ==, "ok");
  g_free (answer);
  answer = mc_command (engine, path, "status", TRUE, 3);
  g_assert_null (strstr (answer, "[light corsair-dimm/1]\nlabel"));
  g_free (answer);
  answer = mc_command (engine, path, "light-name corsair-lnp@FAKE01/led9 x", TRUE, 3);
  g_assert_true (g_str_has_prefix (answer, "error "));
  g_free (answer);
  g_free (written (&length));
  mc_lights_apply_all (mc_engine_config (engine));
  g_free (written (&length));
  g_assert_cmpuint (length, ==, 6 * 65);          /* one light told, not the one only named */

  /* refused, the device told nothing: a light that is not there, a mode
   * that is none, a colour that is none, who may only look */
  {
    static const gchar *const wrong[] = { "light corsair-lnp@FAKE01/led9 fixed #00ff00", "light corsair-lnp@FAKE01/led1 disco",
                                          "light corsair-lnp@FAKE01/led1 fixed green", NULL };
    guint i;

    g_free (written (&length));
    for (i = 0; wrong[i] != NULL; i++)
      {
        answer = mc_command (engine, path, wrong[i], TRUE, 4);
        g_assert_true (g_str_has_prefix (answer, "error "));
        g_free (answer);
      }
    answer = mc_command (engine, path, "light corsair-lnp@FAKE01/led1 off", FALSE, 4);
    g_assert_true (g_str_has_prefix (answer, "error "));
    g_free (answer);
    g_free (written (&length));
    g_assert_cmpuint (length, ==, 0);
  }

  /* --- at the start the regulator tells the lights of the file again --- */
  mc_lights_apply_all (mc_engine_config (engine));
  g_free (written (&length));
  g_assert_cmpuint (length, ==, 6 * 65);

  mc_engine_free (engine);
  g_ptr_array_free (ports, TRUE);
  fake_remove (root);
  return 0;
}
