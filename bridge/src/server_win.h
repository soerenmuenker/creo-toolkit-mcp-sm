/*
 * server_win: localhost TCP server for creo-bridge (Windows only, no Toolkit headers).
 *
 * Protocol: one JSON object per line (UTF-8, '\n'-terminated) in each direction.
 * A background thread accepts connections and reads requests. Each request is
 * handed to Creo's main thread (SendMessage to a hidden window created on that
 * thread) and executed there by the handler. The reply goes back on the socket.
 */
#ifndef CREO_BRIDGE_SERVER_WIN_H
#define CREO_BRIDGE_SERVER_WIN_H

#include <stddef.h>

/* Runs on Creo's main thread. Must write a single-line JSON reply into resp. */
typedef void (*bridge_handler_fn)(const char *req, char *resp, size_t resp_cap);

/* Call from user_initialize (i.e. on Creo's main thread). Returns 0 on success. */
int  bridge_server_start(unsigned short port, bridge_handler_fn handler);
void bridge_server_stop(void);

/* Simple file log: %TEMP%\creo_bridge.log */
void bridge_log(const char *fmt, ...);

/* High-resolution clock in milliseconds. */
double bridge_now_ms(void);

#endif
