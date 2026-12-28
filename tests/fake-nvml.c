/* fake-nvml.c - what the library of the NVIDIA driver answers, decided by
 * the file named in FAKE_NVML_STATE: a temperature, "lost" (the card does
 * not answer) or "down" (the driver is not loaded). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int
state (char *word, size_t size)
{
  const char *path = getenv ("FAKE_NVML_STATE");
  FILE *file = path != NULL ? fopen (path, "r") : NULL;
  int ok;

  if (file == NULL)
    return 0;
  ok = fgets (word, (int) size, file) != NULL;
  fclose (file);
  if (ok)
    word[strcspn (word, "\n")] = '\0';
  return ok;
}

int
nvmlInit_v2 (void)
{
  char word[32];

  return state (word, sizeof word) && strcmp (word, "down") != 0 ? 0 : 9;
}

int
nvmlShutdown (void)
{
  return 0;
}

int
nvmlDeviceGetCount_v2 (unsigned int *count)
{
  *count = 1;
  return 0;
}

int
nvmlDeviceGetHandleByIndex_v2 (unsigned int index, void **device)
{
  *device = (void *) 0x1;
  return index == 0 ? 0 : 2;
}

int
nvmlDeviceGetName (void *device, char *name, unsigned int length)
{
  snprintf (name, length, "Fake GPU");
  return 0;
}

int
nvmlDeviceGetTemperature (void *device, int kind, unsigned int *degrees)
{
  char word[32];

  if (!state (word, sizeof word) || strcmp (word, "lost") == 0 || strcmp (word, "down") == 0)
    return 15;
  *degrees = (unsigned int) atoi (word);
  return 0;
}

int
nvmlDeviceGetFanSpeed (void *device, unsigned int *percent)
{
  *percent = 30;
  return 0;
}

int
nvmlDeviceGetPowerUsage (void *device, unsigned int *milliwatts)
{
  *milliwatts = 25500;
  return 0;
}

int
nvmlDeviceGetUtilizationRates (void *device, unsigned int *both)
{
  char word[32];
  const char *second;

  /* "70 95" in the state: 70 degrees, 95 percent busy */
  both[0] = 7;
  both[1] = 3;
  if (state (word, sizeof word) && (second = strchr (word, ' ')) != NULL)
    both[0] = (unsigned int) atoi (second + 1);
  return 0;
}
