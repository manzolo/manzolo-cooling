/* client.h - the panel asking the regulator: one line out, the answer back.
 * See control.h for what can be asked. */
#ifndef MANZOLO_COOLING_CLIENT_H
#define MANZOLO_COOLING_CLIENT_H

#include <gio/gio.h>

typedef struct _McClient McClient;

/* `socket_path` NULL: the one of MANZOLO_COOLING_SOCKET, or of the service. */
McClient *mc_client_new  (const gchar *socket_path);
void      mc_client_free (McClient *client);

/* The answer, without the line that ends it; NULL and an error when the
 * regulator is not there. It waits two seconds at most. */
gchar *mc_client_ask (McClient *client, const gchar *line, GError **error);

#endif
