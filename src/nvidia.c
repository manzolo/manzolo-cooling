/* nvidia.c - the module of the NVIDIA cards: the temperature of each GPU,
 * asked to the library of the driver (NVML). The library is opened when the
 * program runs, not when it is built: a machine without the driver simply
 * has no such sensors. */
#include "inventory.h"

#include <dlfcn.h>
#include <string.h>

typedef struct
{
  void  *library;
  gchar *name;
  gboolean broken;    /* a card stopped answering: start over at the next look */
  int (*init) (void);
  int (*shutdown) (void);
  int (*count) (unsigned int *);
  int (*handle) (unsigned int, void **);
  int (*device_name) (void *, char *, unsigned int);
  int (*temperature) (void *, int, unsigned int *);
  int (*fan) (void *, unsigned int *);
  int (*power) (void *, unsigned int *);
  int (*load) (void *, unsigned int *);
} Nvml;

static Nvml nvml;

static void
nvml_close (void)
{
  if (nvml.library == NULL)
    return;
  if (nvml.shutdown != NULL)
    nvml.shutdown ();
  dlclose (nvml.library);
  g_free (nvml.name);
  memset (&nvml, 0, sizeof nvml);
}

static gboolean
nvml_open (const gchar *name)
{
  if (nvml.library != NULL && !nvml.broken && strcmp (nvml.name, name) == 0)
    return TRUE;
  nvml_close ();

  nvml.library = dlopen (name, RTLD_NOW | RTLD_LOCAL);
  if (nvml.library == NULL)
    return FALSE;
  nvml.name = g_strdup (name);
  nvml.init = dlsym (nvml.library, "nvmlInit_v2");
  nvml.shutdown = dlsym (nvml.library, "nvmlShutdown");
  nvml.count = dlsym (nvml.library, "nvmlDeviceGetCount_v2");
  nvml.handle = dlsym (nvml.library, "nvmlDeviceGetHandleByIndex_v2");
  nvml.device_name = dlsym (nvml.library, "nvmlDeviceGetName");
  nvml.temperature = dlsym (nvml.library, "nvmlDeviceGetTemperature");
  nvml.fan = dlsym (nvml.library, "nvmlDeviceGetFanSpeed");
  nvml.power = dlsym (nvml.library, "nvmlDeviceGetPowerUsage");
  nvml.load = dlsym (nvml.library, "nvmlDeviceGetUtilizationRates");
  if (nvml.init == NULL || nvml.count == NULL || nvml.handle == NULL || nvml.temperature == NULL
      || nvml.init () != 0)
    {
      /* a driver that is not loaded yet: asked again at the next look */
      nvml.shutdown = NULL;
      nvml_close ();
      return FALSE;
    }
  return TRUE;
}

static gboolean
read_temperature (const McSensor *sensor, gdouble *celsius)
{
  unsigned int degrees = 0;

  if (nvml.library == NULL || nvml.broken)
    return FALSE;
  if (nvml.temperature (sensor->data, 0, &degrees) != 0 || degrees == 0 || degrees >= 150)
    {
      nvml.broken = TRUE;
      return FALSE;
    }
  *celsius = degrees;
  return TRUE;
}

void
mc_nvidia_scan (McInventory *inventory, const gchar *library)
{
  unsigned int count = 0, i;

  if (!nvml_open (library) || nvml.count (&count) != 0)
    return;
  for (i = 0; i < count && i < 16; i++)
    {
      McSensor *sensor;
      void *device = NULL;
      char name[96] = "";

      if (nvml.handle (i, &device) != 0)
        continue;
      if (nvml.device_name != NULL && nvml.device_name (device, name, sizeof name) != 0)
        name[0] = '\0';
      sensor = g_new0 (McSensor, 1);
      sensor->id = g_strdup_printf ("nvidia%u/temp1", i);
      sensor->label = name[0] != '\0' ? g_strdup (name) : NULL;
      sensor->read = read_temperature;
      sensor->data = device;
      g_ptr_array_add (inventory->sensors, sensor);
    }
}

gboolean
mc_nvidia_details (const McSensor *sensor, gint *fan, gdouble *watts, gint *load)
{
  unsigned int value = 0, both[2] = { 0, 0 };

  if (sensor->read != read_temperature || nvml.library == NULL || nvml.broken)
    return FALSE;
  *fan = nvml.fan != NULL && nvml.fan (sensor->data, &value) == 0 ? (gint) value : -1;
  *watts = nvml.power != NULL && nvml.power (sensor->data, &value) == 0 ? value / 1000.0 : -1;
  /* the answer is two numbers: how busy the card is, and its memory */
  *load = nvml.load != NULL && nvml.load (sensor->data, both) == 0 ? (gint) both[0] : -1;
  return TRUE;
}
