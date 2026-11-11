/*
 * commands: JSON command dispatcher for creo-bridge. See commands.h.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

#include "ProToolkit.h"
#include "ProMdl.h"

#include "commands.h"
#include "model_ops.h"
#include "server_win.h"

/* ------------------------------------------------------------------------ */
/* Small JSON helpers                                                       */
/* ------------------------------------------------------------------------ */

typedef struct {
    const char *msg;      /* set on failure */
    char buf[512];
    ProError code;
} cmd_err;

static int fail(cmd_err *e, ProError code, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(e->buf, sizeof e->buf, fmt, ap);
    va_end(ap);
    e->msg = e->buf;
    e->code = code;
    return 0;
}

static int pro_fail(cmd_err *e, ProError code, const char *what)
{
    if (mo_last_error[0]) return fail(e, code, "%s: %s", what, mo_last_error);
    return fail(e, code, "%s", what);
}

static const char *get_str(const cJSON *o, const char *key, const char *def)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsString(v) ? v->valuestring : def;
}

static int get_num(const cJSON *o, const char *key, double *out, int required, cmd_err *e)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    if (cJSON_IsNumber(v)) { *out = v->valuedouble; return 1; }
    if (required) return fail(e, PRO_TK_BAD_INPUTS, "missing number '%s'", key);
    return 1;
}

static int get_bool(const cJSON *o, const char *key, int def)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    if (cJSON_IsBool(v)) return cJSON_IsTrue(v);
    if (cJSON_IsNumber(v)) return v->valueint != 0;
    return def;
}

static int get_vec3(const cJSON *o, const char *key, double out[3], cmd_err *e, int index)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    int i;
    if (!cJSON_IsArray(v) || cJSON_GetArraySize(v) != 3)
        return fail(e, PRO_TK_BAD_INPUTS, "entity %d: '%s' must be [x,y,z]", index, key);
    for (i = 0; i < 3; i++) {
        const cJSON *c = cJSON_GetArrayItem(v, i);
        if (!cJSON_IsNumber(c)) return fail(e, PRO_TK_BAD_INPUTS, "entity %d: '%s' must be numbers", index, key);
        out[i] = c->valuedouble;
    }
    return 1;
}

static cJSON *vec3_json(const double v[3])
{
    return cJSON_CreateDoubleArray(v, 3);
}

static int resolve_part(const cJSON *p, ProMdl *part, cmd_err *e)
{
    ProError err = mo_find_part(get_str(p, "part", NULL), part);
    if (err != PRO_TK_NO_ERROR) return pro_fail(e, err, "part lookup");
    return 1;
}

/* Parses a sketch object. ents must be freed by the caller. */
static int parse_sketch(const cJSON *p, mo_sketch *sk, mo_entity **ents, cmd_err *e)
{
    const cJSON *s = cJSON_GetObjectItemCaseSensitive(p, "sketch");
    const cJSON *arr, *it;
    int n, i = 0;

    *ents = NULL;
    memset(sk, 0, sizeof *sk);
    if (!cJSON_IsObject(s)) return fail(e, PRO_TK_BAD_INPUTS, "missing 'sketch' object");
    get_num(s, "epsilon", &sk->epsilon, 0, e);
    get_num(s, "max_shift", &sk->max_shift, 0, e);
    {
        const char *mode = get_str(s, "solve_mode", "rigid");
        if (strcmp(mode, "autodim") == 0) sk->solve_mode = MO_SOLVE_AUTODIM;
        else if (strcmp(mode, "rigid") == 0) sk->solve_mode = MO_SOLVE_RIGID;
        else if (strcmp(mode, "rigid_autodim") == 0) sk->solve_mode = MO_SOLVE_RIGID_AUTODIM;
        else return fail(e, PRO_TK_BAD_INPUTS, "unknown solve_mode '%s' (autodim|rigid|rigid_autodim)", mode);
    }
    sk->plane = get_str(s, "plane", NULL);
    if (!sk->plane) return fail(e, PRO_TK_BAD_INPUTS, "sketch needs 'plane'");
    {
        const cJSON *refs = cJSON_GetObjectItemCaseSensitive(s, "refs");
        if (refs) {
            if (!cJSON_IsArray(refs) || cJSON_GetArraySize(refs) != 2 ||
                !cJSON_IsString(cJSON_GetArrayItem(refs, 0)) || !cJSON_IsString(cJSON_GetArrayItem(refs, 1)))
                return fail(e, PRO_TK_BAD_INPUTS, "sketch 'refs' must be two plane names");
            sk->refs[0] = cJSON_GetArrayItem(refs, 0)->valuestring;
            sk->refs[1] = cJSON_GetArrayItem(refs, 1)->valuestring;
        }
    }
    arr = cJSON_GetObjectItemCaseSensitive(s, "entities");
    if (!cJSON_IsArray(arr) || (n = cJSON_GetArraySize(arr)) == 0)
        return fail(e, PRO_TK_BAD_INPUTS, "sketch needs a non-empty 'entities' array");

    *ents = (mo_entity *)calloc((size_t)n, sizeof(mo_entity));
    cJSON_ArrayForEach(it, arr) {
        mo_entity *m = &(*ents)[i];
        const char *t = get_str(it, "type", "");
        if (strcmp(t, "line") == 0 || strcmp(t, "centerline") == 0) {
            m->type = t[0] == 'l' ? MO_LINE : MO_CENTERLINE;
            if (!get_vec3(it, "p1", m->p1, e, i) || !get_vec3(it, "p2", m->p2, e, i)) return 0;
        } else if (strcmp(t, "arc") == 0) {
            m->type = MO_ARC3;
            if (!get_vec3(it, "start", m->p1, e, i) || !get_vec3(it, "mid", m->p2, e, i) ||
                !get_vec3(it, "end", m->p3, e, i)) return 0;
        } else if (strcmp(t, "circle") == 0) {
            m->type = MO_CIRCLE;
            if (!get_vec3(it, "center", m->p1, e, i) || !get_num(it, "radius", &m->radius, 1, e)) return 0;
        } else {
            return fail(e, PRO_TK_BAD_INPUTS, "entity %d: unknown type '%s'", i, t);
        }
        i++;
    }
    sk->ents = *ents;
    sk->n_ents = n;
    return 1;
}

static cJSON *sketch_info_json(const mo_sketch_info *info)
{
    cJSON *o = cJSON_CreateObject(), *refs = cJSON_AddArrayToObject(o, "refs");
    int i;
    for (i = 0; i < info->n_refs; i++) cJSON_AddItemToArray(refs, cJSON_CreateString(info->refs[i]));
    cJSON_AddBoolToObject(o, "transform_ok", info->transform_ok);
    cJSON_AddNumberToObject(o, "max_ref_error", info->max_ref_error);
    cJSON_AddNumberToObject(o, "max_point_shift", info->max_point_shift);
    cJSON_AddNumberToObject(o, "worst_entity", info->worst_entity);
    cJSON_AddNumberToObject(o, "creo_default_epsilon", info->default_epsilon);
    cJSON_AddItemToObject(o, "dims", cJSON_CreateDoubleArray(info->dims, info->n_dims));
    return o;
}

/* ------------------------------------------------------------------------ */
/* Commands                                                                 */
/* ------------------------------------------------------------------------ */

static const char *COMMAND_NAMES[] = {
    "bridge.ping", "part.create", "part.close", "part.measure", "part.features",
    "datum.offset_plane", "datum.plane_info",
    "feature.extrude", "feature.revolve", "feature.status", "feature.delete", NULL };

static int cmd_ping(const cJSON *p, cJSON *r, cmd_err *e)
{
    cJSON *cmds = cJSON_AddArrayToObject(r, "commands");
    int i;
    cJSON_AddStringToObject(r, "creo_bridge", BRIDGE_VERSION);
    for (i = 0; COMMAND_NAMES[i]; i++) cJSON_AddItemToArray(cmds, cJSON_CreateString(COMMAND_NAMES[i]));
    return 1;
}

static int cmd_part_create(const cJSON *p, cJSON *r, cmd_err *e)
{
    ProMdl part; char actual[80]; ProError err;
    err = mo_create_part(get_str(p, "name", NULL), get_str(p, "template", NULL), &part, actual);
    if (err != PRO_TK_NO_ERROR) return pro_fail(e, err, "create part");
    cJSON_AddStringToObject(r, "part", actual);
    return 1;
}

static int cmd_part_close(const cJSON *p, cJSON *r, cmd_err *e)
{
    ProMdl part; ProError err;
    if (!get_str(p, "part", NULL)) return fail(e, PRO_TK_BAD_INPUTS, "part.close needs an explicit 'part'");
    if (!resolve_part(p, &part, e)) return 0;
    err = mo_close_part(part);
    if (err != PRO_TK_NO_ERROR) return pro_fail(e, err, "close part");
    cJSON_AddBoolToObject(r, "closed", 1);
    return 1;
}

static int cmd_part_measure(const cJSON *p, cJSON *r, cmd_err *e)
{
    ProMdl part; double vol, bbox[6]; ProError err;
    if (!resolve_part(p, &part, e)) return 0;
    err = mo_measure(part, &vol, bbox);
    if (err != PRO_TK_NO_ERROR) return pro_fail(e, err, "measure");
    cJSON_AddNumberToObject(r, "volume", vol);
    cJSON_AddItemToObject(r, "bbox_min", vec3_json(bbox));
    cJSON_AddItemToObject(r, "bbox_max", vec3_json(bbox + 3));
    return 1;
}

static void feature_cb(int id, const char *name, int type, const char *status, void *data)
{
    cJSON *f = cJSON_CreateObject();
    cJSON_AddNumberToObject(f, "id", id);
    cJSON_AddStringToObject(f, "name", name);
    cJSON_AddNumberToObject(f, "type", type);
    cJSON_AddStringToObject(f, "status", status);
    cJSON_AddItemToArray((cJSON *)data, f);
}

static int cmd_part_features(const cJSON *p, cJSON *r, cmd_err *e)
{
    ProMdl part; ProError err;
    cJSON *arr;
    if (!resolve_part(p, &part, e)) return 0;
    arr = cJSON_AddArrayToObject(r, "features");
    err = mo_visit_features(part, feature_cb, arr);
    if (err != PRO_TK_NO_ERROR && err != PRO_TK_E_NOT_FOUND) return pro_fail(e, err, "visit features");
    return 1;
}

static int cmd_offset_plane(const cJSON *p, cJSON *r, cmd_err *e)
{
    ProMdl part; double dist = 0, o[3], n[3]; int id = -1; ProError err;
    const char *ref = get_str(p, "ref", NULL);
    if (!resolve_part(p, &part, e)) return 0;
    if (!ref) return fail(e, PRO_TK_BAD_INPUTS, "missing 'ref'");
    if (!get_num(p, "distance", &dist, 1, e)) return 0;
    err = mo_datum_offset_plane(part, ref, dist, get_str(p, "name", NULL), &id, o, n);
    if (err != PRO_TK_NO_ERROR) return pro_fail(e, err, "offset datum plane");
    cJSON_AddNumberToObject(r, "feature_id", id);
    cJSON_AddItemToObject(r, "origin", vec3_json(o));
    cJSON_AddItemToObject(r, "normal", vec3_json(n));
    return 1;
}

static int cmd_plane_info(const cJSON *p, cJSON *r, cmd_err *e)
{
    ProMdl part; double o[3], n[3]; ProError err;
    const char *plane = get_str(p, "plane", NULL);
    if (!resolve_part(p, &part, e)) return 0;
    if (!plane) return fail(e, PRO_TK_BAD_INPUTS, "missing 'plane'");
    err = mo_plane_info(part, plane, o, n);
    if (err != PRO_TK_NO_ERROR) return pro_fail(e, err, "plane info");
    cJSON_AddItemToObject(r, "origin", vec3_json(o));
    cJSON_AddItemToObject(r, "normal", vec3_json(n));
    return 1;
}

static int sketched(const cJSON *p, cJSON *r, cmd_err *e, int revolve)
{
    ProMdl part; mo_sketch sk; mo_entity *ents = NULL; mo_sketch_info info;
    mo_solid_opts o; double amount = revolve ? 360.0 : 0.0, mside = 0, dir = 0;
    int id = -1, ok = 0; ProError err;
    char status[64];

    memset(&o, 0, sizeof o);
    memset(&info, 0, sizeof info);
    if (!resolve_part(p, &part, e)) return 0;
    if (!parse_sketch(p, &sk, &ents, e)) goto out;
    if (!get_num(p, revolve ? "angle" : "depth", &amount, !revolve, e)) goto out;
    get_num(p, "material_side", &mside, 0, e);
    get_num(p, "direction", &dir, 0, e);
    o.cut = get_bool(p, "cut", 0);
    o.material_side = (int)mside;
    o.direction = (int)dir;

    err = revolve ? mo_revolve(part, get_str(p, "name", NULL), &sk, amount, &o, &id, &info)
                  : mo_extrude(part, get_str(p, "name", NULL), &sk, amount, &o, &id, &info);
    if (err != PRO_TK_NO_ERROR) {
        cJSON_AddItemToObject(r, "sketch", sketch_info_json(&info));   /* diagnostics, sent as "partial" */
        pro_fail(e, err, revolve ? "revolve" : "extrude");
        goto out;
    }

    mo_feature_status(part, id, status, sizeof status);
    cJSON_AddNumberToObject(r, "feature_id", id);
    cJSON_AddStringToObject(r, "status", status);
    cJSON_AddItemToObject(r, "sketch", sketch_info_json(&info));
    ok = 1;
out:
    free(ents);
    return ok;
}

static int cmd_extrude(const cJSON *p, cJSON *r, cmd_err *e) { return sketched(p, r, e, 0); }
static int cmd_revolve(const cJSON *p, cJSON *r, cmd_err *e) { return sketched(p, r, e, 1); }

static int cmd_feature_status(const cJSON *p, cJSON *r, cmd_err *e)
{
    ProMdl part; double id; char st[64];
    if (!resolve_part(p, &part, e) || !get_num(p, "id", &id, 1, e)) return 0;
    mo_feature_status(part, (int)id, st, sizeof st);
    cJSON_AddStringToObject(r, "status", st);
    return 1;
}

static int cmd_feature_delete(const cJSON *p, cJSON *r, cmd_err *e)
{
    ProMdl part; double id; ProError err;
    if (!resolve_part(p, &part, e) || !get_num(p, "id", &id, 1, e)) return 0;
    err = mo_feature_delete(part, (int)id);
    if (err != PRO_TK_NO_ERROR) return pro_fail(e, err, "delete feature");
    cJSON_AddBoolToObject(r, "deleted", 1);
    return 1;
}

typedef int (*cmd_fn)(const cJSON *params, cJSON *result, cmd_err *e);
static const struct { const char *name; cmd_fn fn; } COMMANDS[] = {
    { "bridge.ping", cmd_ping },
    { "part.create", cmd_part_create },
    { "part.close", cmd_part_close },
    { "part.measure", cmd_part_measure },
    { "part.features", cmd_part_features },
    { "datum.offset_plane", cmd_offset_plane },
    { "datum.plane_info", cmd_plane_info },
    { "feature.extrude", cmd_extrude },
    { "feature.revolve", cmd_revolve },
    { "feature.status", cmd_feature_status },
    { "feature.delete", cmd_feature_delete },
};

/* ------------------------------------------------------------------------ */

static void write_reply(cJSON *reply, char *resp, size_t cap)
{
    if (!cJSON_PrintPreallocated(reply, resp, (int)cap, 0))
        snprintf(resp, cap, "{\"ok\":false,\"error\":\"reply too large\"}");
}

void commands_handle(const char *req, char *resp, size_t cap)
{
    double t0 = bridge_now_ms();
    cJSON *in = cJSON_Parse(req), *reply = cJSON_CreateObject(), *result = NULL;
    const cJSON *params, *id;
    const char *cmd;
    cmd_err e;
    size_t i;
    int ok = 0, found = 0;

    memset(&e, 0, sizeof e);
    if (!in || !cJSON_IsObject(in)) {
        cJSON_AddBoolToObject(reply, "ok", 0);
        cJSON_AddStringToObject(reply, "error", "request is not a JSON object");
        write_reply(reply, resp, cap);
        cJSON_Delete(reply); cJSON_Delete(in);
        return;
    }
    id = cJSON_GetObjectItemCaseSensitive(in, "id");
    if (id) cJSON_AddItemToObject(reply, "id", cJSON_Duplicate(id, 1));
    cmd = get_str(in, "cmd", "");
    params = cJSON_GetObjectItemCaseSensitive(in, "params");
    if (!cJSON_IsObject(params)) params = in;      /* allow flat requests */

    mo_last_error[0] = 0;
    result = cJSON_CreateObject();
    for (i = 0; i < sizeof COMMANDS / sizeof COMMANDS[0]; i++) {
        if (strcmp(cmd, COMMANDS[i].name) == 0) {
            found = 1;
            ok = COMMANDS[i].fn(params, result, &e);
            break;
        }
    }
    if (!found) fail(&e, PRO_TK_BAD_INPUTS, "unknown cmd '%s'", cmd);

    cJSON_AddBoolToObject(reply, "ok", ok);
    if (ok) {
        cJSON_AddItemToObject(reply, "result", result);
        result = NULL;
    } else {
        cJSON_AddStringToObject(reply, "error", e.msg ? e.msg : "failed");
        cJSON_AddStringToObject(reply, "code", mo_err_name(e.code));
        if (result->child) {                  /* diagnostics gathered before the failure */
            cJSON_AddItemToObject(reply, "partial", result);
            result = NULL;
        }
    }
    cJSON_AddNumberToObject(reply, "ms", bridge_now_ms() - t0);
    bridge_log("%s %s in %.1f ms%s%s", cmd, ok ? "ok" : "FAILED", bridge_now_ms() - t0,
               ok ? "" : ": ", ok ? "" : (e.msg ? e.msg : ""));

    write_reply(reply, resp, cap);
    cJSON_Delete(result);
    cJSON_Delete(reply);
    cJSON_Delete(in);
}
