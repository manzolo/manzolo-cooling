/* setup.h - the few things of the system that the panel asks an
 * administrator to do, so that nobody has to type them: the regulator on
 * and off, a module of the kernel loaded now and at every start.
 *
 *   regulator-on        writes a first configuration when there is none
 *                       (the draft of --print-config), then enables and
 *                       starts the service
 *   regulator-off       stops and disables it
 *   module-on NAME      modprobe NAME, and a file in /etc/modules-load.d
 *   module-off NAME     the other way round
 *
 * NAME is one of the modules this program knows what to do with, nothing
 * else. It is run as root (the panel goes through pkexec). */
#ifndef MANZOLO_COOLING_SETUP_H
#define MANZOLO_COOLING_SETUP_H

#include <glib.h>

/* 0 when done; else what went wrong is in `said`, in words for a person.
 * For the tests: with MANZOLO_COOLING_SETUP_TEST=DIR the commands are
 * written in DIR/commands and not run (one whose program is named in
 * DIR/fail fails), and /etc is MANZOLO_COOLING_ETC. pkexec hands no such
 * variable over. */
gint mc_setup (const gchar *action, const gchar *argument, const gchar *hwmon_root,
               const gchar *config_path, GString *said);

/* The modules mc_setup accepts, NULL at the end. */
extern const gchar *const mc_setup_modules[];

/* /etc, or the folder that takes its place in a test. */
const gchar *mc_etc (void);

#endif
