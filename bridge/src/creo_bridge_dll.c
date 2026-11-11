/*
 * creo-bridge: Pro/TOOLKIT DLL that Creo loads (via protk.dat).
 *
 * Starts a localhost server (default 127.0.0.1:47950, env CREO_BRIDGE_PORT)
 * that executes JSON-line commands on Creo's main thread. Command set and
 * protocol: see commands.h.
 */
#include <stdio.h>
#include <stdlib.h>

#include "ProToolkit.h"
#include "ProCore.h"
#include "ProUtil.h"

#include "commands.h"
#include "server_win.h"

#define BRIDGE_DEFAULT_PORT 47950

int user_initialize(int argc, char *argv[], char *version, char *build, wchar_t errbuf[80])
{
    const char *p = getenv("CREO_BRIDGE_PORT");
    unsigned short port = (unsigned short)(p ? atoi(p) : BRIDGE_DEFAULT_PORT);
    int rc;

    bridge_log("creo-bridge %s loading in Creo %s (build %s)", BRIDGE_VERSION, version, build);
    rc = bridge_server_start(port, commands_handle);
    if (rc != 0) {
        char msg[80];
        snprintf(msg, sizeof msg, "creo-bridge: cannot listen on port %u (%d)", port, rc);
        ProStringToWstring(errbuf, msg);
        return -1;   /* Creo shows errbuf and unloads the DLL */
    }
    return 0;
}

void user_terminate(void)
{
    bridge_server_stop();
    bridge_log("creo-bridge unloaded");
}
