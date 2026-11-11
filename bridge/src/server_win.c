/*
 * server_win: localhost TCP server for creo-bridge. See server_win.h.
 * Kept free of Toolkit headers so winsock2.h/windows.h don't clash with them.
 */
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "server_win.h"

#define WM_BRIDGE_REQUEST (WM_APP + 1)
#define REQ_MAX  (1 << 20)   /* 1 MB per request line */
#define RESP_MAX (1 << 20)

typedef struct {
    const char *req;
    char *resp;
    size_t resp_cap;
    HANDLE done;          /* signalled by the main thread when the reply is ready */
} bridge_call;

#define BRIDGE_WND_CLASS "CreoBridgeMsgWindow"

static HINSTANCE         g_inst;
static HWND              g_hwnd;
static SOCKET            g_listen = INVALID_SOCKET;
static HANDLE            g_thread;
static volatile LONG     g_stop;
static bridge_handler_fn g_handler;
static CRITICAL_SECTION  g_log_cs;
static int               g_log_init;

/* ------------------------------------------------------------------------ */

void bridge_log(const char *fmt, ...)
{
    char path[MAX_PATH], line[2048];
    FILE *f;
    va_list ap;
    SYSTEMTIME st;

    if (!g_log_init) { InitializeCriticalSection(&g_log_cs); g_log_init = 1; }
    GetLocalTime(&st);
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);

    EnterCriticalSection(&g_log_cs);
    if (GetTempPathA(sizeof path, path)) {
        strncat(path, "creo_bridge.log", sizeof path - strlen(path) - 1);
        if ((f = fopen(path, "a")) != NULL) {
            fprintf(f, "%02d:%02d:%02d.%03d %s\n", st.wHour, st.wMinute, st.wSecond,
                    st.wMilliseconds, line);
            fclose(f);
        }
    }
    LeaveCriticalSection(&g_log_cs);
}

double bridge_now_ms(void)
{
    static LARGE_INTEGER freq;
    LARGE_INTEGER t;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * 1000.0 / (double)freq.QuadPart;
}

/* ------------------------------------------------------------------------ */
/* Main-thread side: hidden message window                                   */
/* ------------------------------------------------------------------------ */

/*
 * Requests arrive as POSTED messages (PostMessage, not SendMessage): a posted
 * message is only dispatched when Creo's own message loop fetches it, i.e.
 * between Creo operations. A cross-thread SendMessage can be delivered while the
 * main thread waits inside Creo's own processing, which ran Toolkit calls
 * re-entrantly in the middle of a feature regeneration and deadlocked Creo.
 * If Creo ever pumps messages from inside our own handler (nested loop), the
 * request is re-posted instead of running nested.
 */
static volatile int g_in_handler;

static LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_BRIDGE_REQUEST) {
        bridge_call *c = (bridge_call *)lp;
        if (g_in_handler) {
            PostMessageA(h, WM_BRIDGE_REQUEST, wp, lp);   /* try again later */
            return 0;
        }
        g_in_handler = 1;
        g_handler(c->req, c->resp, c->resp_cap);
        g_in_handler = 0;
        SetEvent(c->done);
        return 1;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

/* ------------------------------------------------------------------------ */
/* Worker thread: accept + read lines + dispatch                             */
/* ------------------------------------------------------------------------ */

static int send_all(SOCKET s, const char *buf, int len)
{
    while (len > 0) {
        int n = send(s, buf, len, 0);
        if (n <= 0) return -1;
        buf += n; len -= n;
    }
    return 0;
}

static HANDLE done;     /* worker-owned completion event */

static void serve_client(SOCKET c, char *req, char *resp)
{
    int used = 0;
    for (;;) {
        char *nl;
        int n = recv(c, req + used, REQ_MAX - 1 - used, 0);
        if (n <= 0 || g_stop) return;
        used += n;
        req[used] = 0;

        while ((nl = memchr(req, '\n', used)) != NULL) {
            bridge_call call;
            int line_len = (int)(nl - req);
            *nl = 0;
            if (line_len > 0 && req[line_len - 1] == '\r') req[line_len - 1] = 0;

            resp[0] = 0;
            call.req = req; call.resp = resp; call.resp_cap = RESP_MAX - 2;
            call.done = done;
            ResetEvent(done);
            if (PostMessageA(g_hwnd, WM_BRIDGE_REQUEST, 0, (LPARAM)&call)) {
                /* Wait for the main thread. On shutdown, bridge_server_stop runs ON the
                 * main thread and destroys the window, so the posted message is
                 * discarded and can't touch this stack frame after we return. */
                while (WaitForSingleObject(done, 250) == WAIT_TIMEOUT)
                    if (g_stop) return;
            }
            if (!resp[0])
                strcpy(resp, "{\"ok\":false,\"error\":\"request not handled by Creo main thread\"}");
            strcat(resp, "\n");
            if (send_all(c, resp, (int)strlen(resp)) != 0) return;

            used -= line_len + 1;
            memmove(req, nl + 1, used);
            req[used] = 0;
        }
        if (used >= REQ_MAX - 1) {
            const char *e = "{\"ok\":false,\"error\":\"request too large\"}\n";
            send_all(c, e, (int)strlen(e));
            return;
        }
    }
}

static DWORD WINAPI server_thread(LPVOID arg)
{
    char *req = (char *)malloc(REQ_MAX);
    char *resp = (char *)malloc(RESP_MAX);
    (void)arg;
    done = CreateEventA(NULL, TRUE, FALSE, NULL);    /* manual reset */
    while (!g_stop) {
        SOCKET c = accept(g_listen, NULL, NULL);
        if (c == INVALID_SOCKET) break;
        bridge_log("client connected");
        serve_client(c, req, resp);
        closesocket(c);
        bridge_log("client disconnected");
    }
    free(req);
    free(resp);
    CloseHandle(done);
    return 0;
}

/* ------------------------------------------------------------------------ */

int bridge_server_start(unsigned short port, bridge_handler_fn handler)
{
    WSADATA wsa;
    WNDCLASSA wc;
    struct sockaddr_in addr;

    g_handler = handler;
    g_stop = 0;

    /* Register the window class under THIS DLL's module handle (not Creo's exe).
     * Creo unloads the DLL on Stop. A class left registered would point its
     * window procedure into freed memory and crash Creo on the next Start.
     * So drop any stale registration first; bridge_server_stop() unregisters too. */
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                       GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCSTR)&wndproc, &g_inst);
    UnregisterClassA(BRIDGE_WND_CLASS, g_inst);

    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = wndproc;
    wc.hInstance = g_inst;
    wc.lpszClassName = BRIDGE_WND_CLASS;
    if (!RegisterClassA(&wc)) { bridge_log("RegisterClass failed: %lu", GetLastError()); return -1; }
    g_hwnd = CreateWindowExA(0, BRIDGE_WND_CLASS, "creo-bridge", 0, 0, 0, 0, 0,
                             HWND_MESSAGE, NULL, g_inst, NULL);
    if (!g_hwnd) { bridge_log("CreateWindow failed: %lu", GetLastError()); return -1; }

    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) { bridge_log("WSAStartup failed"); return -2; }
    g_listen = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (g_listen == INVALID_SOCKET) { bridge_log("socket failed"); return -3; }

    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);     /* localhost only */
    if (bind(g_listen, (struct sockaddr *)&addr, sizeof addr) != 0 || listen(g_listen, 1) != 0) {
        bridge_log("bind/listen on 127.0.0.1:%u failed: %d", port, WSAGetLastError());
        closesocket(g_listen); g_listen = INVALID_SOCKET;
        return -4;
    }

    g_thread = CreateThread(NULL, 0, server_thread, NULL, 0, NULL);
    if (!g_thread) return -5;
    bridge_log("listening on 127.0.0.1:%u", port);
    return 0;
}

void bridge_server_stop(void)
{
    g_stop = 1;
    if (g_listen != INVALID_SOCKET) { closesocket(g_listen); g_listen = INVALID_SOCKET; }
    if (g_thread) {
        /* The worker may be blocked in SendMessage to us - don't wait forever. */
        WaitForSingleObject(g_thread, 2000);
        CloseHandle(g_thread); g_thread = NULL;
    }
    if (g_hwnd) { DestroyWindow(g_hwnd); g_hwnd = NULL; }
    UnregisterClassA(BRIDGE_WND_CLASS, g_inst);   /* see bridge_server_start */
    WSACleanup();
    bridge_log("server stopped");
}
