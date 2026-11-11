/*
 * creo-bridge: Pro/TOOLKIT DLL that Creo loads (via protk.dat).
 *
 * Starts a localhost server (default 127.0.0.1:47950, env CREO_BRIDGE_PORT)
 * that accepts one JSON request per line:
 *     {"cmd":"bridge.ping"}
 *     {"cmd":"spike.extrude","name":"SPIKE_BLOCK","w":100,"h":60,"d":40}
 * and replies with one JSON line: {"ok":true,"result":{...}} or
 * {"ok":false,"error":"...","detail":"..."}.
 *
 * Phase 0 spike: minimal hand-rolled JSON. Phase 2 replaces it with a real
 * JSON library and the full command set.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "ProToolkit.h"
#include "ProCore.h"
#include "ProMdl.h"
#include "ProUtil.h"

#include "model_ops.h"
#include "server_win.h"

#define BRIDGE_VERSION      "0.0.1"
#define BRIDGE_DEFAULT_PORT 47950

/* ------------------------------------------------------------------------ */
/* Tiny JSON helpers (flat objects only - enough for the spike)             */
/* ------------------------------------------------------------------------ */

static const char *json_find(const char *json, const char *key)
{
    char pat[96];
    const char *p;
    snprintf(pat, sizeof pat, "\"%s\"", key);
    if (!(p = strstr(json, pat))) return NULL;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t') p++;
    if (*p != ':') return NULL;
    p++;
    while (*p == ' ' || *p == '\t') p++;
    return p;
}

static int json_str(const char *json, const char *key, char *out, size_t cap)
{
    const char *p = json_find(json, key);
    size_t n = 0;
    if (!p || *p != '"') return 0;
    p++;
    while (*p && *p != '"' && n + 1 < cap) {
        if (*p == '\\' && p[1]) p++;
        out[n++] = *p++;
    }
    out[n] = 0;
    return 1;
}

static double json_num(const char *json, const char *key, double def)
{
    const char *p = json_find(json, key);
    return p ? strtod(p, NULL) : def;
}

static void json_escape(const char *in, char *out, size_t cap)
{
    size_t n = 0;
    for (; *in && n + 7 < cap; in++) {
        unsigned char c = (unsigned char)*in;
        if (c == '"' || c == '\\') { out[n++] = '\\'; out[n++] = (char)c; }
        else if (c < 0x20) n += snprintf(out + n, cap - n, "\\u%04x", c);
        else out[n++] = (char)c;
    }
    out[n] = 0;
}

static void reply_error(char *resp, size_t cap, const char *what, ProError err)
{
    char e1[256], e2[600];
    json_escape(what, e1, sizeof e1);
    json_escape(mo_last_error, e2, sizeof e2);
    snprintf(resp, cap, "{\"ok\":false,\"error\":\"%s\",\"code\":\"%s\",\"detail\":\"%s\"}",
             e1, mo_err_name(err), e2);
}

/* ------------------------------------------------------------------------ */
/* Commands                                                                 */
/* ------------------------------------------------------------------------ */

static void cmd_spike_extrude(const char *req, char *resp, size_t cap)
{
    char name_hint[80] = "SPIKE_BLOCK", tmpl[1024] = "", actual[80];
    char fstatus[64], detail[600];
    double w = json_num(req, "w", 100.0), h = json_num(req, "h", 60.0), d = json_num(req, "d", 40.0);
    double t0 = bridge_now_ms(), t1, t2, t3;
    double volume = 0, bbox[6];
    ProMdl part;
    ProError err;
    int feat_id = -1;

    json_str(req, "name", name_hint, sizeof name_hint);
    json_str(req, "template", tmpl, sizeof tmpl);

    if ((err = mo_create_part(name_hint, tmpl[0] ? tmpl : NULL, &part, actual)) != PRO_TK_NO_ERROR)
        { reply_error(resp, cap, "create part failed", err); return; }
    t1 = bridge_now_ms();
    if ((err = mo_extrude_block(part, w, h, d, &feat_id)) != PRO_TK_NO_ERROR)
        { reply_error(resp, cap, "extrude failed", err); return; }
    t2 = bridge_now_ms();
    err = mo_measure(part, &volume, bbox);
    t3 = bridge_now_ms();
    mo_feature_status(part, feat_id, fstatus, sizeof fstatus);
    json_escape(mo_last_error, detail, sizeof detail);

    snprintf(resp, cap,
        "{\"ok\":%s,%s%s%s\"result\":{\"part\":\"%s\",\"feature_id\":%d,\"feature_status\":\"%s\","
        "\"volume\":%.6f,\"expected_volume\":%.6f,"
        "\"bbox\":[%.6f,%.6f,%.6f,%.6f,%.6f,%.6f],"
        "\"ms\":{\"create_part\":%.1f,\"extrude\":%.1f,\"measure\":%.1f,\"total\":%.1f}}}",
        err == PRO_TK_NO_ERROR ? "true" : "false",
        err == PRO_TK_NO_ERROR ? "" : "\"error\":\"measure failed: ",
        err == PRO_TK_NO_ERROR ? "" : detail,
        err == PRO_TK_NO_ERROR ? "" : "\",",
        actual, feat_id, fstatus, volume, w * h * d,
        bbox[0], bbox[1], bbox[2], bbox[3], bbox[4], bbox[5],
        t1 - t0, t2 - t1, t3 - t2, t3 - t0);
}

static void handle_request(const char *req, char *resp, size_t cap)
{
    char cmd[64] = "";
    double t0 = bridge_now_ms();

    if (!json_str(req, "cmd", cmd, sizeof cmd)) {
        snprintf(resp, cap, "{\"ok\":false,\"error\":\"missing \\\"cmd\\\"\"}");
        return;
    }
    bridge_log("request: %s", cmd);

    if (strcmp(cmd, "bridge.ping") == 0)
        snprintf(resp, cap, "{\"ok\":true,\"result\":{\"creo_bridge\":\"%s\"}}", BRIDGE_VERSION);
    else if (strcmp(cmd, "spike.extrude") == 0)
        cmd_spike_extrude(req, resp, cap);
    else {
        char e[128];
        json_escape(cmd, e, sizeof e);
        snprintf(resp, cap, "{\"ok\":false,\"error\":\"unknown cmd '%s'\"}", e);
    }
    bridge_log("done: %s in %.1f ms", cmd, bridge_now_ms() - t0);
}

/* ------------------------------------------------------------------------ */
/* Creo entry points                                                        */
/* ------------------------------------------------------------------------ */

int user_initialize(int argc, char *argv[], char *version, char *build, wchar_t errbuf[80])
{
    const char *p = getenv("CREO_BRIDGE_PORT");
    unsigned short port = (unsigned short)(p ? atoi(p) : BRIDGE_DEFAULT_PORT);
    int rc;

    bridge_log("creo-bridge %s loading in Creo %s (build %s)", BRIDGE_VERSION, version, build);
    rc = bridge_server_start(port, handle_request);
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
