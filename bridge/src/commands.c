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
#include "ProSecdimType.h"
#include "ProSurfacedata.h"
#include "ProParameter.h"
#include "ProAnnotation.h"
#include "ProGtol.h"
#include "ProDimension.h"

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

static const struct { const char *name; int type; } DIM_TYPES[] = {
    { "line", PRO_TK_DIM_LINE }, { "line_point", PRO_TK_DIM_LINE_POINT },
    { "rad", PRO_TK_DIM_RAD }, { "dia", PRO_TK_DIM_DIA }, { "line_line", PRO_TK_DIM_LINE_LINE },
    { "pnt_pnt", PRO_TK_DIM_PNT_PNT }, { "pnt_pnt_horiz", PRO_TK_DIM_PNT_PNT_HORIZ },
    { "pnt_pnt_vert", PRO_TK_DIM_PNT_PNT_VERT }, { "arc_angle", PRO_TK_DIM_ARC_ANGLE },
    { "lines_angle", PRO_TK_DIM_LINES_ANGLE }, { "line_aoc", PRO_TK_DIM_LINE_AOC },
    { "dia_linear", PRO_TK_DIM_DIA_LINEAR }, { NULL, 0 } };

static const struct { const char *name; int pt; } POINT_TYPES[] = {
    { "whole", PRO_ENT_WHOLE }, { "start", PRO_ENT_START }, { "end", PRO_ENT_END },
    { "center", PRO_ENT_CENTER }, { NULL, 0 } };

/* "dims": [{type, refs: [{ent: i | ref: k, pt?}], place?: [x,y,z], value?, diameter?}] */
static int parse_dims(const cJSON *s, mo_sketch *sk, mo_dim **dims, cmd_err *e)
{
    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(s, "dims"), *it;
    int n, i = 0;
    *dims = NULL;
    if (!arr) return 1;
    if (!cJSON_IsArray(arr)) return fail(e, PRO_TK_BAD_INPUTS, "sketch 'dims' must be an array");
    if ((n = cJSON_GetArraySize(arr)) == 0) return 1;
    *dims = (mo_dim *)calloc((size_t)n, sizeof(mo_dim));
    cJSON_ArrayForEach(it, arr) {
        mo_dim *d = &(*dims)[i];
        const char *t = get_str(it, "type", "");
        const cJSON *refs = cJSON_GetObjectItemCaseSensitive(it, "refs"), *r;
        int k = 0, j;
        d->type = -1;
        for (j = 0; DIM_TYPES[j].name; j++) if (strcmp(t, DIM_TYPES[j].name) == 0) d->type = DIM_TYPES[j].type;
        if (d->type < 0) return fail(e, PRO_TK_BAD_INPUTS, "dim %d: unknown type '%s' (valid: line, line_point, "
                                     "rad, dia, line_line, pnt_pnt, pnt_pnt_horiz, pnt_pnt_vert, arc_angle, "
                                     "lines_angle, line_aoc, dia_linear)", i, t);
        if (!cJSON_IsArray(refs) || cJSON_GetArraySize(refs) < 1 || cJSON_GetArraySize(refs) > MO_DIM_MAX_REFS)
            return fail(e, PRO_TK_BAD_INPUTS, "dim %d: 'refs' must list 1..3 references", i);
        cJSON_ArrayForEach(r, refs) {
            const cJSON *ent = cJSON_GetObjectItemCaseSensitive(r, "ent");
            const cJSON *ref = cJSON_GetObjectItemCaseSensitive(r, "ref");
            const char *pt = get_str(r, "pt", "whole");
            if (cJSON_IsNumber(ent)) { d->ent[k] = ent->valueint; d->is_ref[k] = 0; }
            else if (cJSON_IsNumber(ref)) { d->ent[k] = ref->valueint; d->is_ref[k] = 1; }
            else return fail(e, PRO_TK_BAD_INPUTS, "dim %d ref %d: needs 'ent' or 'ref'", i, k);
            d->pt[k] = 0;
            for (j = 0; POINT_TYPES[j].name; j++) if (strcmp(pt, POINT_TYPES[j].name) == 0) d->pt[k] = POINT_TYPES[j].pt;
            if (!d->pt[k]) return fail(e, PRO_TK_BAD_INPUTS, "dim %d ref %d: unknown pt '%s' (valid: whole, start, end, center)", i, k, pt);
            k++;
        }
        d->n_refs = k;
        if (cJSON_GetObjectItemCaseSensitive(it, "place")) {
            if (!get_vec3(it, "place", d->place, e, i)) return 0;
            d->has_place = 1;
        }
        if (cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(it, "value"))) {
            d->value = cJSON_GetObjectItemCaseSensitive(it, "value")->valuedouble;
            d->has_value = 1;
        }
        d->diameter = get_bool(it, "diameter", 0);
        i++;
    }
    sk->dims = *dims;
    sk->n_dims = n;
    return 1;
}

/* Parses a sketch object. ents (and dims) must be freed by the caller. */
static int parse_sketch(const cJSON *p, mo_sketch *sk, mo_entity **ents, mo_dim **dims, cmd_err *e)
{
    const cJSON *s = cJSON_GetObjectItemCaseSensitive(p, "sketch");
    const cJSON *arr, *it;
    int n, i = 0;
    double dec = 0;

    *ents = NULL;
    *dims = NULL;
    memset(sk, 0, sizeof *sk);
    if (!cJSON_IsObject(s)) return fail(e, PRO_TK_BAD_INPUTS, "missing 'sketch' object");
    get_num(s, "epsilon", &sk->epsilon, 0, e);
    get_num(s, "max_shift", &sk->max_shift, 0, e);
    get_num(s, "dec_places", &dec, 0, e);
    sk->dec_places = (int)dec;
    if (!parse_dims(s, sk, dims, e)) return 0;
    {
        const char *mode = get_str(s, "solve_mode", "rigid");
        if (strcmp(mode, "autodim") == 0) sk->solve_mode = MO_SOLVE_AUTODIM;
        else if (strcmp(mode, "rigid") == 0) sk->solve_mode = MO_SOLVE_RIGID;
        else if (strcmp(mode, "rigid_autodim") == 0) sk->solve_mode = MO_SOLVE_RIGID_AUTODIM;
        else return fail(e, PRO_TK_BAD_INPUTS, "unknown solve_mode '%s' (autodim|rigid|rigid_autodim)", mode);
        if (sk->n_dims > 0 && sk->solve_mode != MO_SOLVE_AUTODIM)
            return fail(e, PRO_TK_BAD_INPUTS, "sketch 'dims' need solve_mode 'autodim' (rigid sketches get no dimensions)");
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
    cJSON_AddItemToObject(o, "dim_types", cJSON_CreateIntArray(info->dim_types, info->n_dims));
    cJSON_AddNumberToObject(o, "explicit_dims", info->n_explicit);
    return o;
}

static void dim_json_cb(const mo_dim_info *d, void *data)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "id", d->id);
    cJSON_AddNumberToObject(o, "feature_id", d->feat_id);
    cJSON_AddStringToObject(o, "symbol", d->symbol);
    cJSON_AddNumberToObject(o, "value", d->value);
    cJSON_AddNumberToObject(o, "type", d->type);
    cJSON_AddItemToArray((cJSON *)data, o);
}

/* ------------------------------------------------------------------------ */
/* Commands                                                                 */
/* ------------------------------------------------------------------------ */

static const char *COMMAND_NAMES[] = {
    "bridge.ping", "part.create", "part.close", "part.measure", "part.features",
    "datum.offset_plane", "datum.plane_info",
    "feature.extrude", "feature.revolve", "feature.status", "feature.delete",
    "feature.cosmetic_thread", "dimension.list", "dimension.set", "part.relations",
    "view.fit", "session.config", "feature.dump_tree", "geometry.surfaces", "view.snapshot",
    "param.list", "param.set", "param.delete", NULL };
    "view.fit", "session.config", "feature.dump_tree", "geometry.surfaces", "view.snapshot", "selection.get", "annotation.list", NULL };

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
    ProMdl part; mo_sketch sk; mo_entity *ents = NULL; mo_dim *dims = NULL; mo_sketch_info info;
    mo_solid_opts o; double amount = revolve ? 360.0 : 0.0, mside = 0, dir = 0;
    int id = -1, ok = 0; ProError err;
    char status[64];

    memset(&o, 0, sizeof o);
    memset(&info, 0, sizeof info);
    if (!resolve_part(p, &part, e)) return 0;
    if (!parse_sketch(p, &sk, &ents, &dims, e)) goto out;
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
    mo_visit_dims(part, id, dim_json_cb, cJSON_AddArrayToObject(r, "dims"));
    ok = 1;
out:
    free(ents);
    free(dims);
    return ok;
}

static int cmd_cosmetic_thread(const cJSON *p, cJSON *r, cmd_err *e)
{
    ProMdl part; double dia = 0, depth = 0, variant = 0; int id = -1, verified = 0; ProError err;
    const char *hole = get_str(p, "hole", NULL), *start = get_str(p, "start_plane", NULL);
    if (!resolve_part(p, &part, e)) return 0;
    if (!hole || !start) return fail(e, PRO_TK_BAD_INPUTS, "needs 'hole' (feature name) and 'start_plane'");
    if (!get_num(p, "diameter", &dia, 1, e) || !get_num(p, "depth", &depth, 1, e)) return 0;
    get_num(p, "variant", &variant, 0, e);
    err = mo_cosmetic_thread(part, get_str(p, "name", NULL), hole, start, dia, depth, (int)variant, &id, &verified);
    if (err != PRO_TK_NO_ERROR) return pro_fail(e, err, "cosmetic thread");
    cJSON_AddNumberToObject(r, "feature_id", id);
    cJSON_AddBoolToObject(r, "direction_verified", verified);
    mo_visit_dims(part, id, dim_json_cb, cJSON_AddArrayToObject(r, "dims"));
    return 1;
}

/* Writes the feature's element tree to %TEMP%\creo_bridge_tree_<feature>.xml and returns the path. */
static int cmd_dump_tree(const cJSON *p, cJSON *r, cmd_err *e)
{
    ProMdl part; ProError err; char path[600];
    const char *feat = get_str(p, "feature", NULL), *td = getenv("TEMP");
    if (!resolve_part(p, &part, e)) return 0;
    if (!feat) return fail(e, PRO_TK_BAD_INPUTS, "missing 'feature' (name)");
    snprintf(path, sizeof path, "%s\\creo_bridge_tree_%s.xml", td ? td : ".", feat);
    if ((err = mo_feature_dump_tree(part, feat, path)) != PRO_TK_NO_ERROR) return pro_fail(e, err, "dump tree");
    cJSON_AddStringToObject(r, "path", path);
    return 1;
}

static const char *srf_type_name(int t)
{
    switch (t) {
    case PRO_SRF_PLANE: return "plane";
    case PRO_SRF_CYL:   return "cylinder";
    case PRO_SRF_CONE:  return "cone";
    case PRO_SRF_TORUS: return "torus";
    default:            return "other";
    }
}

static void surface_json_cb(const mo_surface_info *s, void *data)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "id", s->id);
    cJSON_AddStringToObject(o, "type", srf_type_name(s->type));
    cJSON_AddItemToObject(o, "origin", vec3_json(s->origin));
    cJSON_AddItemToObject(o, "axis", vec3_json(s->axis));
    if (s->type == PRO_SRF_CYL || s->type == PRO_SRF_TORUS) cJSON_AddNumberToObject(o, "radius", s->radius);
    if (s->type == PRO_SRF_CONE) cJSON_AddNumberToObject(o, "half_angle_deg", s->alpha * 180.0 / 3.14159265358979323846);
    if (s->type == PRO_SRF_TORUS) cJSON_AddNumberToObject(o, "minor_radius", s->alpha);
    cJSON_AddItemToObject(o, "box_min", vec3_json(s->xyz_min));
    cJSON_AddItemToObject(o, "box_max", vec3_json(s->xyz_max));
    cJSON_AddNumberToObject(o, "area", s->area);
    cJSON_AddNumberToObject(o, "feature_id", s->feat_id);
    cJSON_AddStringToObject(o, "feature", s->feat_name);
    cJSON_AddItemToArray((cJSON *)data, o);
}

static int cmd_surfaces(const cJSON *p, cJSON *r, cmd_err *e)
{
    ProMdl part; ProError err;
    if (!resolve_part(p, &part, e)) return 0;
    err = mo_visit_surfaces(part, surface_json_cb, cJSON_AddArrayToObject(r, "surfaces"));
    if (err != PRO_TK_NO_ERROR) return pro_fail(e, err, "surfaces");
    return 1;
}

/* JPEG of the part window; default %TEMP%\creo_bridge_<part>.jpg */
static int cmd_snapshot(const cJSON *p, cJSON *r, cmd_err *e)
{
    ProMdl part; ProError err; char path[600];
    double w = 8, h = 6, dpi = 100;
    const char *view = get_str(p, "view", NULL), *out = get_str(p, "path", NULL), *td = getenv("TEMP");
    if (!resolve_part(p, &part, e)) return 0;
    get_num(p, "width_in", &w, 0, e);
    get_num(p, "height_in", &h, 0, e);
    get_num(p, "dpi", &dpi, 0, e);
    if (out) snprintf(path, sizeof path, "%s", out);
    else snprintf(path, sizeof path, "%s\\creo_bridge_%s%s%s.jpg", td ? td : ".",
                  get_str(p, "part", "current"), view ? "_" : "", view ? view : "");
    if ((err = mo_snapshot(part, view, path, w, h, (int)dpi)) != PRO_TK_NO_ERROR) return pro_fail(e, err, "snapshot");
    cJSON_AddStringToObject(r, "path", path);
    return 1;
}

static const char *sel_type_name(int t)
{
    switch (t) {
    case PRO_SURFACE:       return "surface";
    case PRO_EDGE:          return "edge";
    case PRO_FEATURE:       return "feature";
    case PRO_DIMENSION:     return "dimension";
    case PRO_REF_DIMENSION: return "ref_dimension";
    case PRO_AXIS:          return "axis";
    case PRO_CSYS:          return "csys";
    case PRO_POINT:         return "point";
    case PRO_CURVE:         return "curve";
    case PRO_QUILT:         return "quilt";
    case PRO_GTOL:          return "gtol";
    case PRO_NOTE:          return "note";
    case PRO_SET_DATUM_TAG: return "datum_tag";
    case PRO_SURF_FIN:      return "surface_finish";
    case PRO_SYMBOL_INSTANCE: return "symbol";
    default:                return "other";
    }
}

static const char *gtol_type_name(int t)
{
    switch (t) {
    case PROGTOLTYPE_STRAIGHTNESS:    return "straightness";
    case PROGTOLTYPE_FLATNESS:        return "flatness";
    case PROGTOLTYPE_CIRCULAR:        return "circularity";
    case PROGTOLTYPE_CYLINDRICAL:     return "cylindricity";
    case PROGTOLTYPE_LINE:            return "line_profile";
    case PROGTOLTYPE_SURFACE:         return "surface_profile";
    case PROGTOLTYPE_ANGULAR:         return "angularity";
    case PROGTOLTYPE_PERPENDICULAR:   return "perpendicularity";
    case PROGTOLTYPE_PARALLEL:        return "parallelism";
    case PROGTOLTYPE_POSITION:        return "position";
    case PROGTOLTYPE_CONCENTRICITY:   return "concentricity";
    case PROGTOLTYPE_SYMMETRY:        return "symmetry";
    case PROGTOLTYPE_CIRCULAR_RUNOUT: return "circular_runout";
    case PROGTOLTYPE_TOTAL_RUNOUT:    return "total_runout";
    default:                          return "unknown";
    }
}

static const char *annot_type_name(int t)
{
    switch (t) {
    case PRO_DIMENSION:         return "dimension";
    case PRO_REF_DIMENSION:     return "ref_dimension";
    case PRO_GTOL:              return "gtol";
    case PRO_NOTE:              return "note";
    case PRO_SURF_FIN:          return "surface_finish";
    case PRO_SYMBOL_INSTANCE:   return "symbol";
    case PRO_SET_DATUM_TAG:     return "datum_tag";
    case PRO_CUSTOM_ANNOTATION: return "custom";
    default:                    return "other";
    }
}

static const char *tol_type_name(int t)
{
    switch (t) {
    case PRO_TOL_DEFAULT:             return "nominal";
    case PRO_TOL_PLUS_MINUS:          return "plus_minus";
    case PRO_TOL_LIMITS:              return "limits";
    case PRO_TOL_PLUS_MINUS_SYM:      return "symmetric";
    case PRO_DIM_TOL_SYM_SUPERSCRIPT: return "symmetric_superscript";
    case PRO_DIM_TOL_BASIC:           return "basic";
    default:                          return "other";
    }
}

static const char *designate_name(int d)
{
    switch (d) {
    case PRO_DESIGNATE_NONE:   return "none";
    case PRO_DESIGNATE_SIMPLE: return "designated";
    case PRO_DESIGNATE_CC:     return "control_characteristic";
    default:                   return "unknown";
    }
}

/* One annotation as JSON: type, designation, value/tolerance or gtol frame, references. */
static cJSON *annot_to_json(const mo_annot_info *a)
{
    cJSON *o = cJSON_CreateObject(), *refs;
    int i;
    cJSON_AddStringToObject(o, "type", annot_type_name(a->type));
    cJSON_AddNumberToObject(o, "id", a->id);
    cJSON_AddNumberToObject(o, "element_id", a->elem_id);
    cJSON_AddBoolToObject(o, "in_annotation_element", a->elem_id >= 0);
    if (a->name[0]) cJSON_AddStringToObject(o, "name", a->name);
    cJSON_AddStringToObject(o, "designation", designate_name(a->designate));
    cJSON_AddNumberToObject(o, "feature_id", a->feat_id);
    cJSON_AddStringToObject(o, "feature", a->feat_name);
    if (a->type == PRO_DIMENSION || a->type == PRO_REF_DIMENSION) {
        cJSON_AddStringToObject(o, "symbol", a->symbol);
        cJSON_AddNumberToObject(o, "value", a->value);
        cJSON_AddNumberToObject(o, "nominal", a->nominal);
        if (a->tol_type) {
            cJSON_AddStringToObject(o, "tolerance", tol_type_name(a->tol_type));
            cJSON_AddNumberToObject(o, "tol_upper", a->tol_upper);
            cJSON_AddNumberToObject(o, "tol_lower", a->tol_lower);
        }
    } else if (a->type == PRO_GTOL) {
        cJSON *d = cJSON_CreateArray();
        cJSON_AddStringToObject(o, "gtol", gtol_type_name(a->gtol_type));
        cJSON_AddStringToObject(o, "value", a->gtol_value);
        for (i = 0; i < 3; i++) if (a->datums[i][0]) cJSON_AddItemToArray(d, cJSON_CreateString(a->datums[i]));
        cJSON_AddItemToObject(o, "datums", d);
    }
    if (a->text[0]) cJSON_AddStringToObject(o, "text", a->text);
    refs = cJSON_AddArrayToObject(o, "references");
    for (i = 0; i < a->n_refs; i++) {
        cJSON *r = cJSON_CreateObject();
        cJSON_AddStringToObject(r, "type", sel_type_name(a->refs[i].type));
        cJSON_AddNumberToObject(r, "id", a->refs[i].id);
        cJSON_AddNumberToObject(r, "feature_id", a->refs[i].feat_id);
        cJSON_AddStringToObject(r, "feature", a->refs[i].feat_name);
        cJSON_AddItemToArray(refs, r);
    }
    return o;
}

/* What the user picked in Creo. Surfaces and arc edges carry radius + diameter;
 * dims_of_feature (default true) adds the owning feature's dimensions. */
static void selection_json_cb(const mo_sel_info *s, void *data)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "type", sel_type_name(s->type));
    cJSON_AddNumberToObject(o, "id", s->id);
    cJSON_AddStringToObject(o, "model", s->model);
    cJSON_AddNumberToObject(o, "feature_id", s->feat_id);
    cJSON_AddStringToObject(o, "feature", s->feat_name);
    if (s->type == PRO_SURFACE) {
        cJSON *tmp = cJSON_CreateArray();
        surface_json_cb(&s->srf, tmp);
        cJSON_AddItemToObject(o, "surface", cJSON_DetachItemFromArray(tmp, 0));
        cJSON_Delete(tmp);
        if (s->srf.type == PRO_SRF_CYL) cJSON_AddNumberToObject(o, "diameter", 2 * s->srf.radius);
    } else if (s->type == PRO_EDGE) {
        cJSON_AddStringToObject(o, "curve", s->curve_type == PRO_ENT_LINE ? "line" :
                                            s->curve_type == PRO_ENT_ARC ? "arc" : "other");
        cJSON_AddNumberToObject(o, "length", s->length);
        if (s->curve_type == PRO_ENT_ARC) {
            cJSON_AddNumberToObject(o, "radius", s->radius);
            cJSON_AddNumberToObject(o, "diameter", 2 * s->radius);
            cJSON_AddNumberToObject(o, "arc_angle_deg", s->arc_angle);
            cJSON_AddItemToObject(o, "center", vec3_json(s->center));
        }
    } else if (s->type == PRO_DIMENSION || s->type == PRO_REF_DIMENSION) {
        cJSON_AddStringToObject(o, "symbol", s->dim.symbol);
        cJSON_AddNumberToObject(o, "value", s->dim.value);
        cJSON_AddNumberToObject(o, "dim_type", s->dim.type);
    }
    if (s->has_annot) cJSON_AddItemToObject(o, "annotation", annot_to_json(&s->annot));
    cJSON_AddItemToArray((cJSON *)data, o);
}

static int cmd_selection(const cJSON *p, cJSON *r, cmd_err *e)
{
    ProError err;
    cJSON *arr = cJSON_AddArrayToObject(r, "selection"), *it;
    if ((err = mo_visit_selection(selection_json_cb, arr)) != PRO_TK_NO_ERROR) return pro_fail(e, err, "selection");
    if (!get_bool(p, "dims_of_feature", 1)) return 1;
    cJSON_ArrayForEach(it, arr) {
        int fid = cJSON_GetObjectItemCaseSensitive(it, "feature_id")->valueint;
        ProMdl part;
        if (fid < 0 || mo_find_part(cJSON_GetObjectItemCaseSensitive(it, "model")->valuestring, &part) != PRO_TK_NO_ERROR)
            continue;
        mo_visit_dims(part, fid, dim_json_cb, cJSON_AddArrayToObject(it, "feature_dims"));
    }
    return 1;
}

typedef struct { cJSON *arr; int designated_only; } annot_out;

static void annot_json_cb(const mo_annot_info *a, void *data)
{
    annot_out *out = (annot_out *)data;
    if (out->designated_only && a->designate != PRO_DESIGNATE_SIMPLE && a->designate != PRO_DESIGNATE_CC) return;
    cJSON_AddItemToArray(out->arr, annot_to_json(a));
}

/* PMI of the part. designated_only: keep only annotations designated (simple or as
 * control characteristic). */
static int cmd_annotations(const cJSON *p, cJSON *r, cmd_err *e)
{
    ProMdl part; ProError err;
    annot_out out;
    if (!resolve_part(p, &part, e)) return 0;
    out.arr = cJSON_AddArrayToObject(r, "annotations");
    out.designated_only = get_bool(p, "designated_only", 0);
    if ((err = mo_visit_annotations(part, annot_json_cb, &out)) != PRO_TK_NO_ERROR) return pro_fail(e, err, "annotations");
    cJSON_AddNumberToObject(r, "count", cJSON_GetArraySize(out.arr));
    return 1;
}

static int cmd_dimension_list(const cJSON *p, cJSON *r, cmd_err *e)
{
    ProMdl part; double fid = -1; ProError err;
    if (!resolve_part(p, &part, e)) return 0;
    get_num(p, "feature_id", &fid, 0, e);
    err = mo_visit_dims(part, (int)fid, dim_json_cb, cJSON_AddArrayToObject(r, "dims"));
    if (err != PRO_TK_NO_ERROR) return pro_fail(e, err, "list dimensions");
    return 1;
}

static int cmd_dimension_set(const cJSON *p, cJSON *r, cmd_err *e)
{
    ProMdl part; double v; mo_dim_info d; ProError err;
    const char *sym = get_str(p, "symbol", NULL);
    int has_v = cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(p, "value"));
    if (!resolve_part(p, &part, e)) return 0;
    if (!sym) return fail(e, PRO_TK_BAD_INPUTS, "missing 'symbol'");
    if (has_v) get_num(p, "value", &v, 1, e);
    err = mo_dim_set(part, sym, has_v ? &v : NULL, get_str(p, "rename", NULL), &d);
    if (err != PRO_TK_NO_ERROR) return pro_fail(e, err, "set dimension");
    dim_json_cb(&d, cJSON_AddArrayToObject(r, "dims"));
    return 1;
}

static void line_json_cb(const char *line, void *data)
{
    cJSON_AddItemToArray((cJSON *)data, cJSON_CreateString(line));
}

static int cmd_relations(const cJSON *p, cJSON *r, cmd_err *e)
{
    ProMdl part; ProError err;
    const cJSON *set = cJSON_GetObjectItemCaseSensitive(p, "set"), *it;
    const char **lines = NULL;
    int n = 0;
    if (!resolve_part(p, &part, e)) return 0;
    if (set) {
        if (!cJSON_IsArray(set)) return fail(e, PRO_TK_BAD_INPUTS, "'set' must be an array of relation strings");
        lines = (const char **)calloc((size_t)cJSON_GetArraySize(set) + 1, sizeof(char *));
        cJSON_ArrayForEach(it, set) {
            if (!cJSON_IsString(it)) { free(lines); return fail(e, PRO_TK_BAD_INPUTS, "relations must be strings"); }
            lines[n++] = it->valuestring;
        }
    }
    err = mo_relations(part, set != NULL, lines, n, line_json_cb, cJSON_AddArrayToObject(r, "relations"));
    free(lines);
    if (err != PRO_TK_NO_ERROR) return pro_fail(e, err, "relations");
    return 1;
}

/* ---- parameters --------------------------------------------------------- */

static const struct { const char *name; int type; } PARAM_TYPES[] = {
    { "real", PRO_PARAM_DOUBLE }, { "string", PRO_PARAM_STRING }, { "integer", PRO_PARAM_INTEGER },
    { "bool", PRO_PARAM_BOOLEAN }, { "note", PRO_PARAM_NOTE_ID }, { NULL, 0 } };

static const char *param_type_name(int t)
{
    int j;
    for (j = 0; PARAM_TYPES[j].name; j++) if (PARAM_TYPES[j].type == t) return PARAM_TYPES[j].name;
    return "unset";
}

static cJSON *param_value_json(const mo_param_value *v)
{
    switch (v->type) {
    case PRO_PARAM_DOUBLE:  return cJSON_CreateNumber(v->d);
    case PRO_PARAM_STRING:  return cJSON_CreateString(v->s);
    case PRO_PARAM_INTEGER:
    case PRO_PARAM_NOTE_ID: return cJSON_CreateNumber(v->i);
    case PRO_PARAM_BOOLEAN: return cJSON_CreateBool(v->i);
    default:                return cJSON_CreateNull();
    }
}

/* Creo's limit type as reported (value <op> limit); NULL = unlimited. */
static const char *limit_op(int t, int is_min)
{
    (void)is_min;
    switch (t) {
    case PRO_PARAM_LESS_THAN:                return "<";
    case PRO_PARAM_LESS_THAN_OR_EQUAL:       return "<=";
    case PRO_PARAM_GREATER_THAN:             return ">";
    case PRO_PARAM_GREATER_THAN_OR_EQUAL:    return ">=";
    default:                                 return NULL;
    }
}

static cJSON *param_json(const mo_param_info *p)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "name", p->name);
    cJSON_AddStringToObject(o, "type", param_type_name(p->value.type));
    cJSON_AddItemToObject(o, "value", param_value_json(&p->value));
    if (p->unit[0]) cJSON_AddStringToObject(o, "unit", p->unit);
    if (p->description[0]) cJSON_AddStringToObject(o, "description", p->description);
    cJSON_AddBoolToObject(o, "designated", p->designated);
    if (p->n_enum > 0) {
        cJSON *a = cJSON_AddArrayToObject(o, "allowed_values");
        int i;
        for (i = 0; i < p->n_enum; i++) cJSON_AddItemToArray(a, param_value_json(&p->enum_values[i]));
    }
    if (p->has_range) {
        cJSON *rg = cJSON_AddObjectToObject(o, "range");
        const char *lo = limit_op(p->min_type, 1), *hi = limit_op(p->max_type, 0);
        if (lo) { cJSON_AddNumberToObject(rg, "min", p->min); cJSON_AddStringToObject(rg, "min_op", lo); }
        if (hi) { cJSON_AddNumberToObject(rg, "max", p->max); cJSON_AddStringToObject(rg, "max_op", hi); }
    }
    return o;
}

static void param_json_cb(const mo_param_info *p, void *data)
{
    cJSON_AddItemToArray((cJSON *)data, param_json(p));
}

static int cmd_param_list(const cJSON *p, cJSON *r, cmd_err *e)
{
    ProMdl part; ProError err;
    if (!resolve_part(p, &part, e)) return 0;
    err = mo_visit_params(part, param_json_cb, cJSON_AddArrayToObject(r, "parameters"));
    if (err != PRO_TK_NO_ERROR) return pro_fail(e, err, "list parameters");
    return 1;
}

/* One entry of param.set: {name, value?, type?, unit?, description?, designate?} */
static int parse_param_spec(const cJSON *it, mo_param_spec *s, int create, char *msg, size_t cap)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(it, "value");
    const cJSON *dz = cJSON_GetObjectItemCaseSensitive(it, "designate");
    const char *type = get_str(it, "type", NULL);
    int t = -1, j;

    memset(s, 0, sizeof *s);
    s->name = get_str(it, "name", NULL);
    s->unit = get_str(it, "unit", NULL);
    s->description = get_str(it, "description", NULL);
    s->designate = cJSON_IsBool(dz) ? cJSON_IsTrue(dz) : -1;
    s->create = get_bool(it, "create", create);
    if (!s->name) { snprintf(msg, cap, "entry needs 'name'"); return 0; }
    if (type) {
        for (j = 0; PARAM_TYPES[j].name; j++) if (strcmp(type, PARAM_TYPES[j].name) == 0) t = PARAM_TYPES[j].type;
        if (t < 0) { snprintf(msg, cap, "unknown type '%s' (real|integer|bool|string|note)", type); return 0; }
    }
    if (!v || cJSON_IsNull(v)) {
        if (type) { snprintf(msg, cap, "'type' given without 'value'"); return 0; }
        return 1;
    }
    s->has_value = 1;
    if (cJSON_IsBool(v)) {
        if (t >= 0 && t != PRO_PARAM_BOOLEAN) { snprintf(msg, cap, "value is a bool, type is %s", type); return 0; }
        s->value.type = PRO_PARAM_BOOLEAN; s->value.i = cJSON_IsTrue(v);
    } else if (cJSON_IsNumber(v)) {
        if (t < 0) t = PRO_PARAM_DOUBLE;
        if (t == PRO_PARAM_DOUBLE) { s->value.type = t; s->value.d = v->valuedouble; }
        else if (t == PRO_PARAM_INTEGER || t == PRO_PARAM_NOTE_ID) {
            if (v->valuedouble != (double)(int)v->valuedouble) { snprintf(msg, cap, "%g is not an integer", v->valuedouble); return 0; }
            s->value.type = t; s->value.i = (int)v->valuedouble;
        } else if (t == PRO_PARAM_BOOLEAN) { s->value.type = t; s->value.i = v->valuedouble != 0; }
        else { snprintf(msg, cap, "value is a number, type is %s (quote it for a string)", type); return 0; }
    } else if (cJSON_IsString(v)) {
        if (t >= 0 && t != PRO_PARAM_STRING) { snprintf(msg, cap, "value is a string, type is %s", type); return 0; }
        if (strlen(v->valuestring) >= sizeof s->value.s) { snprintf(msg, cap, "string value too long"); return 0; }
        s->value.type = PRO_PARAM_STRING;
        snprintf(s->value.s, sizeof s->value.s, "%s", v->valuestring);
    } else {
        snprintf(msg, cap, "value must be a number, string or bool");
        return 0;
    }
    return 1;
}

/* {part, params: [...], create = true, regenerate = true}. Applies every entry; a failing
 * entry gets an "error" and does not stop the others. */
static int cmd_param_set(const cJSON *p, cJSON *r, cmd_err *e)
{
    ProMdl part; ProError err;
    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(p, "params"), *it;
    cJSON *results;
    int create = get_bool(p, "create", 1), failed = 0, changed = 0;
    if (!resolve_part(p, &part, e)) return 0;
    if (!cJSON_IsArray(arr) || cJSON_GetArraySize(arr) == 0)
        return fail(e, PRO_TK_BAD_INPUTS, "'params' must be a non-empty array of {name, value, ...}");
    results = cJSON_AddArrayToObject(r, "results");
    cJSON_ArrayForEach(it, arr) {
        mo_param_spec s; mo_param_info info; char msg[256]; int created = 0;
        cJSON *o = cJSON_CreateObject();
        cJSON_AddItemToArray(results, o);
        cJSON_AddStringToObject(o, "name", get_str(it, "name", "?"));
        if (!parse_param_spec(it, &s, create, msg, sizeof msg)) {
            cJSON_AddStringToObject(o, "error", msg); failed++; continue;
        }
        err = mo_param_set(part, &s, &created, &info);
        if (err != PRO_TK_NO_ERROR) {
            snprintf(msg, sizeof msg, "%s [%s]", mo_last_error[0] ? mo_last_error : "failed", mo_err_name(err));
            cJSON_AddStringToObject(o, "error", msg); failed++; continue;
        }
        changed++;
        cJSON_AddBoolToObject(o, "created", created);
        cJSON_AddItemToObject(o, "parameter", param_json(&info));
    }
    cJSON_AddNumberToObject(r, "failed", failed);
    if (changed && get_bool(p, "regenerate", 1)) {
        err = mo_regenerate(part);
        cJSON_AddBoolToObject(r, "regenerated", err == PRO_TK_NO_ERROR);
        if (err != PRO_TK_NO_ERROR) cJSON_AddStringToObject(r, "regenerate_error", mo_err_name(err));
    }
    return 1;
}

static int cmd_param_delete(const cJSON *p, cJSON *r, cmd_err *e)
{
    ProMdl part; ProError err;
    const char *name = get_str(p, "name", NULL);
    if (!resolve_part(p, &part, e)) return 0;
    if (!name) return fail(e, PRO_TK_BAD_INPUTS, "missing 'name'");
    if ((err = mo_param_delete(part, name)) != PRO_TK_NO_ERROR) return pro_fail(e, err, "delete parameter");
    cJSON_AddBoolToObject(r, "deleted", 1);
    return 1;
}

static int cmd_view_fit(const cJSON *p, cJSON *r, cmd_err *e)
{
    ProMdl part; ProError err;
    if (!resolve_part(p, &part, e)) return 0;
    if ((err = mo_fit_view(part)) != PRO_TK_NO_ERROR) return pro_fail(e, err, "fit view");
    cJSON_AddBoolToObject(r, "fitted", 1);
    return 1;
}

static int cmd_config(const cJSON *p, cJSON *r, cmd_err *e)
{
    char val[1024];
    const char *name = get_str(p, "name", NULL), *nv = get_str(p, "value", NULL);
    ProError err;
    if (!name) return fail(e, PRO_TK_BAD_INPUTS, "missing 'name'");
    if (mo_config_get(name, val, sizeof val) == PRO_TK_NO_ERROR) cJSON_AddStringToObject(r, "old_value", val);
    if (nv) {
        if ((err = mo_config_set(name, nv)) != PRO_TK_NO_ERROR) return pro_fail(e, err, "config");
        if ((err = mo_config_get(name, val, sizeof val)) != PRO_TK_NO_ERROR) return pro_fail(e, err, "config");
    } else if ((err = mo_config_get(name, val, sizeof val)) != PRO_TK_NO_ERROR) {
        return pro_fail(e, err, "config");
    }
    cJSON_AddStringToObject(r, "value", val);
    return 1;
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
    { "feature.cosmetic_thread", cmd_cosmetic_thread },
    { "dimension.list", cmd_dimension_list },
    { "dimension.set", cmd_dimension_set },
    { "part.relations", cmd_relations },
    { "view.fit", cmd_view_fit },
    { "session.config", cmd_config },
    { "feature.dump_tree", cmd_dump_tree },
    { "geometry.surfaces", cmd_surfaces },
    { "view.snapshot", cmd_snapshot },
    { "param.list", cmd_param_list },
    { "param.set", cmd_param_set },
    { "param.delete", cmd_param_delete },
    { "selection.get", cmd_selection },
    { "annotation.list", cmd_annotations },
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
