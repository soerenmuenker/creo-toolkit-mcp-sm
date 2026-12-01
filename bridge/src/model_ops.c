/*
 * model_ops: Creo modeling operations used by creo-bridge.
 * Element trees follow PTC's pt_userguide/ptu_featcreat samples
 * (UgSktExtrusion*.c, UgSktRevolve*.c, TestDtmPln.c), but take references
 * by datum name instead of interactive ProSelect picks.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "ProToolkit.h"
#include "ProMdl.h"
#include "ProSolid.h"
#include "ProModelitem.h"
#include "ProSelection.h"
#include "ProElement.h"
#include "ProElempath.h"
#include "ProFeature.h"
#include "ProFeatForm.h"
#include "ProFeatType.h"
#include "ProExtrude.h"
#include "ProRevolve.h"
#include "ProDtmPln.h"
#include "ProStdSection.h"
#include "ProSection.h"
#include "ProGeomitem.h"
#include "ProGeomitemdata.h"
#include "ProWindows.h"
#include "ProUtil.h"
#include "ProArray.h"
#include "ProSecdim.h"
#include "ProDimension.h"
#include "ProRelSet.h"
#include "ProView.h"
#include "ProThread.h"
#include "ProWstring.h"
#include "ProParameter.h"
#include "ProParamval.h"
#include "ProMdlUnits.h"
#include "ProSelbuffer.h"
#include "ProEdge.h"
#include "ProSurface.h"
#include "ProCurvedata.h"
#include "ProAnnotation.h"
#include "ProAnnotationElem.h"
#include "ProGtol.h"
#include "ProNote.h"
#include "ProReference.h"
#include <wchar.h>

#include "model_ops.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

char mo_last_error[512] = "";

#define FAIL(err, ...) \
    do { snprintf(mo_last_error, sizeof mo_last_error, __VA_ARGS__); return (err); } while (0)

static const char *DEFAULT_PLANES[3] = { "RIGHT", "TOP", "FRONT" };
#define PLANE_TOL 1e-4      /* mm, for "point lies on plane" checks */

const char *mo_err_name(ProError e)
{
    switch (e) {
    case PRO_TK_NO_ERROR:        return "PRO_TK_NO_ERROR";
    case PRO_TK_GENERAL_ERROR:   return "PRO_TK_GENERAL_ERROR";
    case PRO_TK_BAD_INPUTS:      return "PRO_TK_BAD_INPUTS";
    case PRO_TK_USER_ABORT:      return "PRO_TK_USER_ABORT";
    case PRO_TK_E_NOT_FOUND:     return "PRO_TK_E_NOT_FOUND";
    case PRO_TK_E_FOUND:         return "PRO_TK_E_FOUND";
    case PRO_TK_NOT_EXIST:       return "PRO_TK_NOT_EXIST";
    case PRO_TK_CANT_MODIFY:     return "PRO_TK_CANT_MODIFY";
    case PRO_TK_COMM_ERROR:      return "PRO_TK_COMM_ERROR";
    case PRO_TK_E_BUSY:          return "PRO_TK_E_BUSY";
    case PRO_TK_NO_LICENSE:      return "PRO_TK_NO_LICENSE";
    case PRO_TK_NO_PERMISSION:   return "PRO_TK_NO_PERMISSION";
    case PRO_TK_INVALID_TYPE:    return "PRO_TK_INVALID_TYPE";
    case PRO_TK_CANT_OPEN:       return "PRO_TK_CANT_OPEN";
    case PRO_TK_UNSUPPORTED:     return "PRO_TK_UNSUPPORTED";
    case PRO_TK_BAD_CONTEXT:     return "PRO_TK_BAD_CONTEXT";
    default:                     return "PRO_TK_OTHER";
    }
}

/* ------------------------------------------------------------------------ */
/* Vector helpers                                                           */
/* ------------------------------------------------------------------------ */

static double dot3(const double a[3], const double b[3]) { return a[0]*b[0] + a[1]*b[1] + a[2]*b[2]; }
static void sub3(const double a[3], const double b[3], double o[3]) { o[0]=a[0]-b[0]; o[1]=a[1]-b[1]; o[2]=a[2]-b[2]; }
static void unit3(double v[3]) { double n = sqrt(dot3(v, v)); if (n > 0) { v[0]/=n; v[1]/=n; v[2]/=n; } }

/* ------------------------------------------------------------------------ */
/* Element tree helpers                                                     */
/* ------------------------------------------------------------------------ */

static ProError add_int(ProElement parent, ProElemId id, int value)
{
    ProElement e; ProError err;
    if ((err = ProElementAlloc(id, &e)) != PRO_TK_NO_ERROR) return err;
    if ((err = ProElementIntegerSet(e, value)) != PRO_TK_NO_ERROR) return err;
    return ProElemtreeElementAdd(parent, NULL, e);
}

static ProError add_double(ProElement parent, ProElemId id, double value)
{
    ProElement e; ProError err;
    if ((err = ProElementAlloc(id, &e)) != PRO_TK_NO_ERROR) return err;
    if ((err = ProElementDoubleSet(e, value)) != PRO_TK_NO_ERROR) return err;
    return ProElemtreeElementAdd(parent, NULL, e);
}

static ProError add_ref(ProElement parent, ProElemId id, ProSelection sel)
{
    ProElement e; ProReference ref; ProError err;
    if ((err = ProElementAlloc(id, &e)) != PRO_TK_NO_ERROR) return err;
    if ((err = ProSelectionToReference(sel, &ref)) != PRO_TK_NO_ERROR) return err;
    if ((err = ProElementReferenceSet(e, ref)) != PRO_TK_NO_ERROR) return err;
    return ProElemtreeElementAdd(parent, NULL, e);
}

static ProError add_compound(ProElement parent, ProElemId id, ProElement *out)
{
    ProError err;
    if ((err = ProElementAlloc(id, out)) != PRO_TK_NO_ERROR) return err;
    return ProElemtreeElementAdd(parent, NULL, *out);
}

static ProError elem_get(ProElement tree, ProElemId id1, ProElemId id2, ProElement *out)
{
    ProElempath path; ProElempathItem items[2]; ProError err;
    int n = (id2 == 0) ? 1 : 2;
    items[0].type = PRO_ELEM_PATH_ITEM_TYPE_ID; items[0].path_item.elem_id = id1;
    items[1].type = PRO_ELEM_PATH_ITEM_TYPE_ID; items[1].path_item.elem_id = id2;
    ProElempathAlloc(&path);
    ProElempathDataSet(path, items, n);
    err = ProElemtreeElementGet(tree, path, out);
    ProElempathFree(&path);
    return err;
}

/* Never let Creo open its interactive feature UI from the bridge: with
 * PRO_FEAT_CR_DEFINE_MISS_ELEMS an invalid tree opens the dashboard and the
 * bridge call blocks until a user cancels it. NO_OPTS returns an error instead. */
#define CREATE_OPT PRO_FEAT_CR_NO_OPTS

/* Appends Creo's per-element errors (element id + error code) to mo_last_error. */
static void note_errorlist(const char *what, const ProErrorlist *el)
{
    size_t n;
    int i;
    snprintf(mo_last_error, sizeof mo_last_error, "%s", what);
    if (!el || el->error_number <= 0 || !el->error_list) return;
    n = strlen(mo_last_error);
    n += snprintf(mo_last_error + n, sizeof mo_last_error - n, "; element errors:");
    for (i = 0; i < el->error_number && n < sizeof mo_last_error - 40; i++)
        n += snprintf(mo_last_error + n, sizeof mo_last_error - n, " [elem %d: %s]",
                      el->error_list[i].err_item_id, mo_err_name(el->error_list[i].error));
}

static ProError model_selection(ProMdl part, ProSelection *sel)
{
    ProModelitem item;
    ProMdlToModelitem(part, &item);
    return ProSelectionAlloc(NULL, &item, sel);
}

static void rename_feature(ProMdl part, int feat_id, const char *name)
{
    ProFeature f; ProName w;
    if (!name || !*name) return;
    if (ProFeatureInit((ProSolid)part, feat_id, &f) != PRO_TK_NO_ERROR) return;
    ProStringToWstring(w, (char *)name);
    ProModelitemNameSet((ProModelitem *)&f, w);
}

/* ------------------------------------------------------------------------ */
/* Datum planes                                                             */
/* ------------------------------------------------------------------------ */

static ProError first_surface_cb(ProGeomitem *item, ProError status, ProAppData data)
{
    *(ProGeomitem *)data = *item;
    return PRO_TK_E_FOUND;
}

static ProError feature_plane_item(ProMdl part, int feat_id, ProGeomitem *item)
{
    ProFeature f;
    ProError err = ProFeatureInit((ProSolid)part, feat_id, &f);
    if (err != PRO_TK_NO_ERROR) return err;
    item->type = PRO_TYPE_UNUSED;
    ProFeatureGeomitemVisit(&f, PRO_SURFACE, first_surface_cb, NULL, (ProAppData)item);
    return item->type == PRO_TYPE_UNUSED ? PRO_TK_E_NOT_FOUND : PRO_TK_NO_ERROR;
}

/* Datum plane geometry item by name (plane name or datum feature name). */
static ProError plane_item(ProMdl part, const char *name, ProGeomitem *item)
{
    ProName w; ProModelitem feat; ProError err;
    ProStringToWstring(w, (char *)name);
    if (ProModelitemByNameInit(part, PRO_SURFACE, w, (ProModelitem *)item) == PRO_TK_NO_ERROR)
        return PRO_TK_NO_ERROR;
    err = ProModelitemByNameInit(part, PRO_FEATURE, w, &feat);
    if (err != PRO_TK_NO_ERROR) FAIL(err, "datum plane '%s' not found", name);
    err = feature_plane_item(part, feat.id, item);
    if (err != PRO_TK_NO_ERROR) FAIL(err, "feature '%s' has no plane", name);
    return PRO_TK_NO_ERROR;
}

static ProError item_plane_data(ProGeomitem *item, double origin[3], double normal[3])
{
    ProGeomitemdata *gd = NULL;
    ProError err = ProGeomitemdataGet(item, &gd);
    int i;
    if (err != PRO_TK_NO_ERROR) return err;
    if (gd->obj_type != PRO_SURFACE || gd->data.p_surface_data->type != PRO_SRF_PLANE) {
        ProGeomitemdataFree(&gd);
        return PRO_TK_INVALID_TYPE;
    }
    for (i = 0; i < 3; i++) {
        origin[i] = gd->data.p_surface_data->srf_shape.plane.origin[i];
        normal[i] = gd->data.p_surface_data->srf_shape.plane.e3[i];
    }
    unit3(normal);
    ProGeomitemdataFree(&gd);
    return PRO_TK_NO_ERROR;
}

ProError mo_plane_info(ProMdl part, const char *plane_name, double origin[3], double normal[3])
{
    ProGeomitem item; ProError err;
    mo_last_error[0] = 0;
    if ((err = plane_item(part, plane_name, &item)) != PRO_TK_NO_ERROR) return err;
    if ((err = item_plane_data(&item, origin, normal)) != PRO_TK_NO_ERROR)
        FAIL(err, "'%s' is not a plane", plane_name);
    return PRO_TK_NO_ERROR;
}

static ProError plane_selection(ProMdl part, const char *name, ProSelection *sel,
                                double origin[3], double normal[3])
{
    ProGeomitem item; ProError err;
    if ((err = plane_item(part, name, &item)) != PRO_TK_NO_ERROR) return err;
    if ((err = item_plane_data(&item, origin, normal)) != PRO_TK_NO_ERROR)
        FAIL(err, "'%s' is not a plane", name);
    return ProSelectionAlloc(NULL, (ProModelitem *)&item, sel);
}

static ProError create_offset_plane(ProMdl part, ProSelection ref, double offset, int *feat_id)
{
    ProElement tree = NULL, constrs, constr;
    ProSelection msel = NULL;
    ProFeatureCreateOptions *opts = NULL;
    ProErrorlist errors;
    ProFeature feat;
    ProError err;

    ProElementAlloc(PRO_E_FEATURE_TREE, &tree);
    add_int(tree, PRO_E_FEATURE_TYPE, PRO_FEAT_DATUM);
    add_compound(tree, PRO_E_DTMPLN_CONSTRAINTS, &constrs);
    add_compound(constrs, PRO_E_DTMPLN_CONSTRAINT, &constr);
    add_int(constr, PRO_E_DTMPLN_CONSTR_TYPE, PRO_DTMPLN_OFFS);
    add_ref(constr, PRO_E_DTMPLN_CONSTR_REF, ref);
    add_double(constr, PRO_E_DTMPLN_CONSTR_REF_OFFSET, offset);

    model_selection(part, &msel);
    ProArrayAlloc(1, sizeof(ProFeatureCreateOptions), 1, (ProArray *)&opts);
    opts[0] = CREATE_OPT;
    memset(&errors, 0, sizeof errors);
    err = ProFeatureWithoptionsCreate(msel, tree, opts, PRO_REGEN_NO_FLAGS, &feat, &errors);
    if (err == PRO_TK_NO_ERROR) *feat_id = feat.id;
    else note_errorlist("create offset datum plane", &errors);

    ProArrayFree((ProArray *)&opts);
    ProSelectionFree(&msel);
    ProElementFree(&tree);
    return err;
}

ProError mo_datum_offset_plane(ProMdl part, const char *ref_plane, double distance,
                               const char *name, int *feat_id,
                               double origin[3], double normal[3])
{
    ProSelection ref = NULL;
    ProGeomitem item;
    double ro[3], rn[3], d[3], signed_dist;
    ProError err;
    int attempt;

    mo_last_error[0] = 0;
    if ((err = plane_selection(part, ref_plane, &ref, ro, rn)) != PRO_TK_NO_ERROR) return err;

    /* Creo's offset sign convention is checked against the created geometry:
     * if the plane lands on the wrong side, delete it and flip the sign once. */
    for (attempt = 0; attempt < 2; attempt++) {
        double offset = attempt == 0 ? distance : -distance;
        if ((err = create_offset_plane(part, ref, offset, feat_id)) != PRO_TK_NO_ERROR) break;
        if ((err = feature_plane_item(part, *feat_id, &item)) != PRO_TK_NO_ERROR ||
            (err = item_plane_data(&item, origin, normal)) != PRO_TK_NO_ERROR) {
            snprintf(mo_last_error, sizeof mo_last_error, "read back datum plane");
            break;
        }
        sub3(origin, ro, d);
        signed_dist = dot3(d, rn);
        if (fabs(signed_dist - distance) <= PLANE_TOL) break;
        mo_feature_delete(part, *feat_id);
        err = PRO_TK_GENERAL_ERROR;
        snprintf(mo_last_error, sizeof mo_last_error,
                 "datum plane landed at %.6f instead of %.6f from %s", signed_dist, distance, ref_plane);
    }
    ProSelectionFree(&ref);
    if (err == PRO_TK_NO_ERROR) {
        /* Report the normal with the same orientation as the reference plane */
        if (dot3(normal, rn) < 0) { normal[0] = -normal[0]; normal[1] = -normal[1]; normal[2] = -normal[2]; }
        rename_feature(part, *feat_id, name);
    }
    return err;
}

/* ------------------------------------------------------------------------ */
/* Parts                                                                    */
/* ------------------------------------------------------------------------ */

static int model_exists(const char *name)
{
    ProMdlName w; ProMdl m;
    ProStringToWstring(w, (char *)name);
    return ProMdlnameInit(w, PRO_MDLFILE_PART, &m) == PRO_TK_NO_ERROR;
}

ProError mo_find_part(const char *name, ProMdl *part)
{
    ProMdlName w; ProError err;
    mo_last_error[0] = 0;
    if (!name || !*name) {
        err = ProMdlCurrentGet(part);
        if (err != PRO_TK_NO_ERROR) FAIL(err, "no current model");
        return err;
    }
    ProStringToWstring(w, (char *)name);
    err = ProMdlnameInit(w, PRO_MDLFILE_PART, part);
    if (err != PRO_TK_NO_ERROR) FAIL(err, "part '%s' not in session", name);
    return err;
}

ProError mo_close_part(ProMdl part)
{
    int win_id;
    ProError err;
    mo_last_error[0] = 0;
    if (ProMdlWindowGet(part, &win_id) == PRO_TK_NO_ERROR) ProWindowDelete(win_id);
    err = ProMdlErase(part);
    if (err != PRO_TK_NO_ERROR) FAIL(err, "erase model");
    return PRO_TK_NO_ERROR;
}

ProError mo_create_part(const char *name_hint, const char *template_path,
                        ProMdl *part, char *actual_name)
{
    char tpath[1024], name[80];
    const char *hint = (name_hint && *name_hint) ? name_hint : "BRIDGE_PART";
    ProPath wtemplate;
    ProMdlName wname;
    ProMdl tmpl;
    ProError err;
    int win_id, n;

    mo_last_error[0] = 0;
    if (template_path && *template_path) {
        snprintf(tpath, sizeof tpath, "%s", template_path);
    } else {
        const char *dir = getenv("PRO_DIRECTORY");          /* set by Creo itself */
        if (!dir) dir = getenv("CREO_COMMON_FILES");          /* set by our scripts */
        if (!dir) FAIL(PRO_TK_BAD_INPUTS, "no template given and PRO_DIRECTORY not set");
        snprintf(tpath, sizeof tpath, "%s\\templates\\mmns_part_solid_abs.prt", dir);
    }

    snprintf(name, sizeof name, "%.31s", hint);
    for (n = 2; model_exists(name) && n < 1000; n++)
        snprintf(name, sizeof name, "%.26s_%d", hint, n);

    ProStringToWstring(wtemplate, tpath);
    ProStringToWstring(wname, name);

    if ((err = ProMdlFiletypeLoad(wtemplate, PRO_MDLFILE_PART, PRO_B_FALSE, &tmpl)) != PRO_TK_NO_ERROR)
        FAIL(err, "cannot load template %s", tpath);
    if ((err = ProMdlnameCopy(tmpl, wname, part)) != PRO_TK_NO_ERROR)
        FAIL(err, "cannot copy template to %s", name);
    if ((err = ProObjectwindowMdlnameCreate(wname, PRO_PART, &win_id)) != PRO_TK_NO_ERROR)
        FAIL(err, "cannot open window for %s", name);
    if ((err = ProMdlDisplay(*part)) != PRO_TK_NO_ERROR)
        FAIL(err, "cannot display %s", name);
    ProWindowActivate(win_id);

    if (actual_name) strcpy(actual_name, name);
    return PRO_TK_NO_ERROR;
}

ProError mo_measure(ProMdl part, double *volume, double bbox[6])
{
    ProMassProperty mp;
    Pro3dPnt outline[2];
    ProError err;
    int i;

    mo_last_error[0] = 0;
    *volume = -1.0;
    for (i = 0; i < 6; i++) bbox[i] = 0.0;
    if ((err = ProSolidRegenerate((ProSolid)part, PRO_REGEN_NO_FLAGS)) != PRO_TK_NO_ERROR) FAIL(err, "regenerate");
    ProMdlDisplay(part);
    if ((err = ProSolidOutlineGet((ProSolid)part, outline)) != PRO_TK_NO_ERROR) FAIL(err, "bounding box");
    for (i = 0; i < 3; i++) { bbox[i] = outline[0][i]; bbox[3 + i] = outline[1][i]; }
    /* Plain ProSolidMassPropertyGet fails without material density; volume doesn't need it. */
    err = ProSolidMassPropertyWithDensityGet((ProSolid)part, NULL, PRO_MP_DENS_USE_IF_MISSING, 1.0, &mp);
    if (err != PRO_TK_NO_ERROR) FAIL(err, "mass properties");
    *volume = mp.volume;
    return PRO_TK_NO_ERROR;
}

/* ------------------------------------------------------------------------ */
/* Feature info / delete                                                    */
/* ------------------------------------------------------------------------ */

static int feature_failed(ProMdl part, int feat_id)
{
    int *failed = NULL, n = 0, i, hit = 0;
    if (ProSolidFailedfeaturesList((ProSolid)part, &failed, NULL, NULL) != PRO_TK_NO_ERROR || !failed) return 0;
    ProArraySizeGet((ProArray)failed, &n);
    for (i = 0; i < n; i++) if (failed[i] == feat_id) hit = 1;
    ProArrayFree((ProArray *)&failed);
    return hit;
}

void mo_feature_status(ProMdl part, int feat_id, char *out, size_t cap)
{
    static const char *names[] = { "ACTIVE", "INACTIVE", "FAMTAB_SUPPRESSED",
        "SIMP_REP_SUPPRESSED", "PROG_SUPPRESSED", "SUPPRESSED", "UNREGENERATED" };
    ProFeature f;
    ProFeatStatus st;
    ProBoolean incomplete = PRO_B_FALSE;

    if (ProFeatureInit((ProSolid)part, feat_id, &f) != PRO_TK_NO_ERROR) { snprintf(out, cap, "NOT_FOUND"); return; }
    if (ProFeatureStatusGet(&f, &st) != PRO_TK_NO_ERROR) { snprintf(out, cap, "UNKNOWN"); return; }
    ProFeatureIsIncomplete(&f, &incomplete);
    snprintf(out, cap, "%s%s%s", (st >= 0 && st <= 6) ? names[st] : "INVALID",
             incomplete ? ",INCOMPLETE" : "", feature_failed(part, feat_id) ? ",FAILED" : "");
}

ProError mo_feature_delete(ProMdl part, int feat_id)
{
    int *ids = NULL;
    ProFeatureDeleteOptions *opts = NULL;
    ProError err;
    ProArrayAlloc(1, sizeof(int), 1, (ProArray *)&ids);
    ProArrayAlloc(1, sizeof(ProFeatureDeleteOptions), 1, (ProArray *)&opts);
    ids[0] = feat_id;
    opts[0] = PRO_FEAT_DELETE_CLIP;
    err = ProFeatureWithoptionsDelete((ProSolid)part, ids, opts, PRO_REGEN_NO_FLAGS);
    ProArrayFree((ProArray *)&ids);
    ProArrayFree((ProArray *)&opts);
    return err;
}

typedef struct { ProMdl part; mo_feature_cb cb; void *data; } visit_ctx;

static ProError visit_feature(ProFeature *f, ProError status, ProAppData app)
{
    visit_ctx *c = (visit_ctx *)app;
    ProBoolean visible = PRO_B_TRUE;
    ProFeattype type = 0;
    ProName wname;
    char name[PRO_NAME_SIZE] = "", st[64];

    ProFeatureVisibilityGet(f, &visible);
    if (!visible) return PRO_TK_NO_ERROR;          /* skip internal features */
    ProFeatureTypeGet(f, &type);
    if (ProModelitemNameGet((ProModelitem *)f, wname) == PRO_TK_NO_ERROR)
        ProWstringToString(name, wname);
    mo_feature_status(c->part, f->id, st, sizeof st);
    c->cb(f->id, name, (int)type, st, c->data);
    return PRO_TK_NO_ERROR;
}

ProError mo_visit_features(ProMdl part, mo_feature_cb cb, void *data)
{
    visit_ctx c;
    c.part = part; c.cb = cb; c.data = data;
    return ProSolidFeatVisit((ProSolid)part, visit_feature, NULL, (ProAppData)&c);
}

/* ------------------------------------------------------------------------ */
/* Sketch construction                                                      */
/* ------------------------------------------------------------------------ */

typedef struct {
    ProMatrix m;
    int transposed;            /* 0: rows = axes/origin, 1: columns */
} sk_xform;

static void xf_axis(const sk_xform *x, int k, double out[3])
{
    int j;
    for (j = 0; j < 3; j++) out[j] = x->transposed ? x->m[j][k] : x->m[k][j];
}

static void xf_to_model(const sk_xform *x, const double uv[2], double out[3])
{
    double ax[3], ay[3], o[3];
    int j;
    xf_axis(x, 0, ax); xf_axis(x, 1, ay); xf_axis(x, 3, o);
    for (j = 0; j < 3; j++) out[j] = o[j] + uv[0] * ax[j] + uv[1] * ay[j];
}

static void xf_to_2d(const sk_xform *x, const double p[3], double uv[2])
{
    double ax[3], ay[3], o[3], d[3];
    xf_axis(x, 0, ax); xf_axis(x, 1, ay); xf_axis(x, 3, o);
    sub3(p, o, d);
    uv[0] = dot3(d, ax) / dot3(ax, ax);
    uv[1] = dot3(d, ay) / dot3(ay, ay);
}

typedef struct {
    const char *name;
    ProSelection sel;
    double origin[3], normal[3];
} ref_plane;

/* Worst distance of the projected reference lines (mapped back to 3D) from their planes. */
static double xf_ref_error(const sk_xform *x, ProSection sec, const int *ids, const ref_plane *refs, int n)
{
    double worst = 0.0;
    int i, k;
    for (i = 0; i < n; i++) {
        Pro2dEntdef *ent;
        Pro2dLinedef *ln;
        if (ProSectionEntityGet(sec, ids[i], &ent) != PRO_TK_NO_ERROR) return 1e9;
        if (ent->type != PRO_2D_LINE && ent->type != PRO_2D_CENTER_LINE) return 1e9;
        ln = (Pro2dLinedef *)ent;
        for (k = 0; k < 2; k++) {
            double p[3], d[3], e;
            xf_to_model(x, k == 0 ? ln->end1 : ln->end2, p);
            sub3(p, refs[i].origin, d);
            e = fabs(dot3(d, refs[i].normal));
            if (e > worst) worst = e;
        }
    }
    return worst;
}

static ProError sec_step(ProSection sec, ProError (*fn)(ProSection, ProWSecerror *), const char *what)
{
    ProWSecerror errs;
    ProError err;
    ProSecerrorAlloc(&errs);
    err = fn(sec, &errs);
    if (err != PRO_TK_NO_ERROR) {
        int cnt = 0;
        ProMsg wmsg; char msg[256] = "";
        ProSecerrorCount(&errs, &cnt);
        if (cnt > 0) { ProSecerrorMsgGet(errs, 0, wmsg); ProWstringToString(msg, wmsg); }
        snprintf(mo_last_error, sizeof mo_last_error, "sketch %s failed (%d errors): %s", what, cnt, msg);
    }
    ProSecerrorFree(&errs);
    return err;
}

static int circle_3pts(const double a[2], const double b[2], const double c[2], double ctr[2], double *r)
{
    double d = 2.0 * (a[0] * (b[1] - c[1]) + b[0] * (c[1] - a[1]) + c[0] * (a[1] - b[1]));
    double a2 = a[0]*a[0] + a[1]*a[1], b2 = b[0]*b[0] + b[1]*b[1], c2 = c[0]*c[0] + c[1]*c[1];
    if (fabs(d) < 1e-12) return 0;
    ctr[0] = (a2 * (b[1] - c[1]) + b2 * (c[1] - a[1]) + c2 * (a[1] - b[1])) / d;
    ctr[1] = (a2 * (c[0] - b[0]) + b2 * (a[0] - c[0]) + c2 * (b[0] - a[0])) / d;
    *r = sqrt((a[0] - ctr[0]) * (a[0] - ctr[0]) + (a[1] - ctr[1]) * (a[1] - ctr[1]));
    return 1;
}

static double norm_angle(double a) { while (a < 0) a += 2 * M_PI; while (a >= 2 * M_PI) a -= 2 * M_PI; return a; }

/* What we asked the sketcher for, in section 2D coordinates, to verify after regenerate. */
typedef struct {
    int id;
    int type;            /* PRO_2D_* */
    double p[2], q[2];   /* line: ends; arc/circle: p = centre */
    double r;            /* arc/circle radius */
} sk_expect;

static double dist2(const double a[2], const double b[2])
{
    return sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]));
}

/* Distance between a requested entity and a section entity (1e9 if different kinds). */
static double entity_distance(const sk_expect *ex, const Pro2dEntdef *ent)
{
    if (ent->type != ex->type) return 1e9;
    if (ex->type == PRO_2D_CENTER_LINE) {
        /* Centerlines are infinite: the solver may slide their end points along
         * the line, so compare the requested points against the actual line. */
        const Pro2dLinedef *l = (const Pro2dLinedef *)ent;
        double dx = l->end2[0] - l->end1[0], dy = l->end2[1] - l->end1[1], len = sqrt(dx * dx + dy * dy);
        if (len < 1e-12) return 1e9;
        return fmax(fabs((ex->p[0] - l->end1[0]) * dy - (ex->p[1] - l->end1[1]) * dx) / len,
                    fabs((ex->q[0] - l->end1[0]) * dy - (ex->q[1] - l->end1[1]) * dx) / len);
    }
    if (ex->type == PRO_2D_LINE) {
        const Pro2dLinedef *l = (const Pro2dLinedef *)ent;
        /* the solver may swap the end points of a line */
        double same = fmax(dist2(l->end1, ex->p), dist2(l->end2, ex->q));
        double swap = fmax(dist2(l->end1, ex->q), dist2(l->end2, ex->p));
        return fmin(same, swap);
    }
    if (ex->type == PRO_2D_ARC) {
        const Pro2dArcdef *a = (const Pro2dArcdef *)ent;
        return fmax(dist2(a->center, ex->p), fabs(a->radius - ex->r));
    }
    {
        const Pro2dCircledef *c = (const Pro2dCircledef *)ent;
        return fmax(dist2(c->center, ex->p), fabs(c->radius - ex->r));
    }
}

/* Largest displacement between what was requested and what the section now holds.
 * Entity ids can change on regenerate, so each requested entity is matched to
 * the closest section entity of the same kind. */
static double max_shift(ProSection sec, const sk_expect *ex, int n, int *worst_index)
{
    ProIntlist ids = NULL;
    int n_ids = 0, i, k;
    double worst = 0.0;

    *worst_index = -1;
    if (ProSectionEntityIdsGet(sec, &ids, &n_ids) != PRO_TK_NO_ERROR || !ids) return 1e9;
    for (i = 0; i < n; i++) {
        double best = 1e9;
        for (k = 0; k < n_ids; k++) {
            Pro2dEntdef *ent;
            if (ProSectionEntityGet(sec, ids[k], &ent) == PRO_TK_NO_ERROR) {
                double d = entity_distance(&ex[i], ent);
                if (d < best) best = d;
            }
        }
        if (best > worst) { worst = best; *worst_index = i; }
    }
    ProArrayFree((ProArray *)&ids);
    return worst;
}

static void read_dims(ProSection sec, mo_sketch_info *info)
{
    ProIntlist ids = NULL;
    int n = 0, i;
    info->n_dims = 0;
    if (ProSecdimIdsGet(sec, &ids, &n) != PRO_TK_NO_ERROR || !ids) return;
    for (i = 0; i < n && info->n_dims < 32; i++) {
        double val;
        ProSecdimType t = PRO_TK_DIM_TYPE_UNKNOWN;
        if (ProSecdimValueGet(sec, ids[i], &val) == PRO_TK_NO_ERROR) {
            ProSecdimTypeGet(sec, ids[i], &t);
            info->dim_types[info->n_dims] = (int)t;
            info->dims[info->n_dims++] = val;
        }
    }
    ProArrayFree((ProArray *)&ids);
}

static ProError add_entity(ProSection sec, const sk_xform *x, const mo_entity *e, int index, sk_expect *ex)
{
    int id;
    ProError err;
    double a[2], b[2], c[2];

    switch (e->type) {
    case MO_LINE:
    case MO_CENTERLINE: {
        Pro2dLinedef ln;
        ln.type = e->type == MO_LINE ? PRO_2D_LINE : PRO_2D_CENTER_LINE;
        xf_to_2d(x, e->p1, ln.end1);
        xf_to_2d(x, e->p2, ln.end2);
        err = ProSectionEntityAdd(sec, (Pro2dEntdef *)&ln, &id);
        if (err == PRO_TK_NO_ERROR && e->type == MO_CENTERLINE)
            ProSectionEntityConstructionSet(sec, id, PRO_B_FALSE);   /* geometry centerline (revolve axis) */
        ex->type = ln.type;
        memcpy(ex->p, ln.end1, sizeof ex->p); memcpy(ex->q, ln.end2, sizeof ex->q);
        break;
    }
    case MO_ARC3: {
        Pro2dArcdef arc;
        double sweep, am;
        xf_to_2d(x, e->p1, a); xf_to_2d(x, e->p2, b); xf_to_2d(x, e->p3, c);
        if (!circle_3pts(a, b, c, arc.center, &arc.radius))
            FAIL(PRO_TK_BAD_INPUTS, "entity %d: arc points are collinear", index);
        arc.type = PRO_2D_ARC;
        arc.start_angle = norm_angle(atan2(a[1] - arc.center[1], a[0] - arc.center[0]));
        am = norm_angle(atan2(b[1] - arc.center[1], b[0] - arc.center[0]) - arc.start_angle);
        sweep = norm_angle(atan2(c[1] - arc.center[1], c[0] - arc.center[0]) - arc.start_angle);
        if (am > sweep) {   /* mid point not on the CCW sweep start->end: go the other way */
            arc.start_angle = norm_angle(atan2(c[1] - arc.center[1], c[0] - arc.center[0]));
            sweep = 2 * M_PI - sweep;
        }
        arc.end_angle = arc.start_angle + sweep;
        err = ProSectionEntityAdd(sec, (Pro2dEntdef *)&arc, &id);
        ex->type = PRO_2D_ARC;
        memcpy(ex->p, arc.center, sizeof ex->p); ex->r = arc.radius;
        break;
    }
    case MO_CIRCLE: {
        Pro2dCircledef ci;
        ci.type = PRO_2D_CIRCLE;
        xf_to_2d(x, e->p1, ci.center);
        ci.radius = e->radius;
        err = ProSectionEntityAdd(sec, (Pro2dEntdef *)&ci, &id);
        ex->type = PRO_2D_CIRCLE;
        memcpy(ex->p, ci.center, sizeof ex->p); ex->r = ci.radius;
        break;
    }
    default:
        FAIL(PRO_TK_BAD_INPUTS, "entity %d: unknown type", index);
    }
    if (err != PRO_TK_NO_ERROR) FAIL(err, "entity %d: ProSectionEntityAdd failed", index);
    ex->id = id;
    return PRO_TK_NO_ERROR;
}

/* Creates the explicit dimensions of the sketch. Entity ids are the fresh ids
 * from add_entity (ex[i].id); projected references are ref_ids[]. */
static ProError add_dims(ProSection sec, const sk_xform *x, const mo_sketch *sk, const sk_expect *ex,
                         const int *ref_ids, int n_refs, mo_sketch_info *info)
{
    int i, k;
    for (i = 0; i < sk->n_dims; i++) {
        const mo_dim *d = &sk->dims[i];
        int ids[MO_DIM_MAX_REFS], dim_id = -1, first_ent = -1;
        ProSectionPointType pts[MO_DIM_MAX_REFS];
        Pro2dPnt place;
        ProError err;

        if (d->n_refs < 1 || d->n_refs > MO_DIM_MAX_REFS) FAIL(PRO_TK_BAD_INPUTS, "dim %d: 1..3 references needed", i);
        for (k = 0; k < d->n_refs; k++) {
            if (d->is_ref[k]) {
                if (d->ent[k] < 0 || d->ent[k] >= n_refs) FAIL(PRO_TK_BAD_INPUTS, "dim %d: no sketch reference %d", i, d->ent[k]);
                ids[k] = ref_ids[d->ent[k]];
            } else {
                if (d->ent[k] < 0 || d->ent[k] >= sk->n_ents) FAIL(PRO_TK_BAD_INPUTS, "dim %d: no entity %d", i, d->ent[k]);
                ids[k] = ex[d->ent[k]].id;
                if (first_ent < 0) first_ent = d->ent[k];
            }
            pts[k] = (ProSectionPointType)d->pt[k];
        }
        if (d->has_place) {
            xf_to_2d(x, d->place, place);
        } else {           /* next to the first referenced entity */
            const sk_expect *e = &ex[first_ent >= 0 ? first_ent : 0];
            place[0] = e->p[0] + 2.0; place[1] = e->p[1] + 2.0;
        }
        err = ProSecdimCreate(sec, ids, pts, d->n_refs, (ProSecdimType)d->type, place, &dim_id);
        if (err != PRO_TK_NO_ERROR) FAIL(err, "dim %d: ProSecdimCreate (type %d) failed", i, d->type);
        if (d->diameter && (err = ProSecdimDiameterSet(sec, dim_id)) != PRO_TK_NO_ERROR)
            FAIL(err, "dim %d: diameter conversion failed (needs exactly one centerline)", i);
        if (d->has_value && (err = ProSecdimValueSet(sec, dim_id, d->value)) != PRO_TK_NO_ERROR)
            FAIL(err, "dim %d: set value %g failed", i, d->value);
        info->n_explicit++;
    }
    return PRO_TK_NO_ERROR;
}

static ProError build_section(ProSection sec, const mo_sketch *sk,
                              const double sk_origin[3], const double sk_normal[3],
                              ref_plane *refs, int n_refs, mo_sketch_info *info)
{
    sk_xform x;
    sk_expect *ex;
    int ids[3], i;
    double err_rows, err_cols;
    ProError err;

    /* Every sketch point must lie on the sketch plane */
    for (i = 0; i < sk->n_ents; i++) {
        const mo_entity *e = &sk->ents[i];
        const double *pts[3] = { e->p1, e->p2, e->p3 };
        int np = e->type == MO_ARC3 ? 3 : (e->type == MO_CIRCLE ? 1 : 2), k;
        for (k = 0; k < np; k++) {
            double d[3];
            sub3(pts[k], sk_origin, d);
            if (fabs(dot3(d, sk_normal)) > PLANE_TOL)
                FAIL(PRO_TK_BAD_INPUTS, "entity %d point %d is %.4f mm off the sketch plane '%s'",
                     i, k, dot3(d, sk_normal), sk->plane);
        }
    }

    for (i = 0; i < n_refs; i++) {
        if ((err = ProSectionEntityFromProjection(sec, refs[i].sel, &ids[i])) != PRO_TK_NO_ERROR)
            FAIL(err, "project reference %s", refs[i].name);
    }

    /* Section location matrix: decide the layout by checking which one maps the
     * projected reference lines back onto their planes. */
    if ((err = ProSectionLocationGet(sec, x.m)) != PRO_TK_NO_ERROR) FAIL(err, "section location");
    x.transposed = 0; err_rows = xf_ref_error(&x, sec, ids, refs, n_refs);
    x.transposed = 1; err_cols = xf_ref_error(&x, sec, ids, refs, n_refs);
    x.transposed = err_cols < err_rows;
    info->max_ref_error = x.transposed ? err_cols : err_rows;
    info->transform_ok = info->max_ref_error <= PLANE_TOL;
    if (!info->transform_ok)
        FAIL(PRO_TK_GENERAL_ERROR, "sketch transform check failed (ref error %.6f mm)", info->max_ref_error);

    /* Small epsilon: Creo's default snaps nearly-satisfied constraints and moved
     * hexagon corners by 0.0024 mm. Our input is exact, so nothing should snap. */
    ProSectionEpsilonGet(sec, &info->default_epsilon);
    ProSectionEpsilonSet(sec, sk->epsilon > 0 ? sk->epsilon : MO_SKETCH_EPSILON);

    ex = (sk_expect *)calloc((size_t)sk->n_ents, sizeof(sk_expect));
    for (i = 0; i < sk->n_ents; i++)
        if ((err = add_entity(sec, &x, &sk->ents[i], i, &ex[i])) != PRO_TK_NO_ERROR) { free(ex); return err; }

    if (sk->n_dims > 0 && sk->solve_mode != MO_SOLVE_AUTODIM) {
        free(ex);
        FAIL(PRO_TK_BAD_INPUTS, "explicit sketch dims need solve_mode \"autodim\"");
    }
    if (sk->solve_mode == MO_SOLVE_RIGID || sk->solve_mode == MO_SOLVE_RIGID_AUTODIM) {
        /* SolveRigid fixes every entity's coordinates relative to a sketch csys.
         * Found empirically (Creo 13): the csys must sit where the two projected
         * references cross (elsewhere it is unconstrained and SolveRigid fails), and
         * that point must not coincide with a sketch vertex (also fails). */
        Pro2dCoordSysdef cs;
        double a1[2], a2[2], b1[2], b2[2], d1x, d1y, d2x, d2y, den, t;
        int cs_id, k;
        Pro2dEntdef *ea, *eb;
        if (n_refs < 2) { free(ex); FAIL(PRO_TK_BAD_INPUTS, "rigid solve needs two sketch references"); }
        /* ProSectionEntityGet returns a pointer into a buffer that the next call
         * reuses - copy each line before fetching the other one. */
        ProSectionEntityGet(sec, ids[0], &ea);
        memcpy(a1, ((Pro2dLinedef *)ea)->end1, sizeof a1); memcpy(a2, ((Pro2dLinedef *)ea)->end2, sizeof a2);
        ProSectionEntityGet(sec, ids[1], &eb);
        memcpy(b1, ((Pro2dLinedef *)eb)->end1, sizeof b1); memcpy(b2, ((Pro2dLinedef *)eb)->end2, sizeof b2);
        d1x = a2[0] - a1[0]; d1y = a2[1] - a1[1]; d2x = b2[0] - b1[0]; d2y = b2[1] - b1[1];
        den = d1x * d2y - d1y * d2x;
        if (fabs(den) < 1e-12) { free(ex); FAIL(PRO_TK_BAD_INPUTS, "sketch references %s and %s are parallel", refs[0].name, refs[1].name); }
        t = ((b1[0] - a1[0]) * d2y - (b1[1] - a1[1]) * d2x) / den;
        cs.type = PRO_2D_COORD_SYS;
        cs.pnt[0] = a1[0] + t * d1x;
        cs.pnt[1] = a1[1] + t * d1y;
        for (k = 0; k < sk->n_ents; k++) {
            if (dist2(ex[k].p, cs.pnt) < 1e-6 ||
                ((ex[k].type == PRO_2D_LINE) && dist2(ex[k].q, cs.pnt) < 1e-6)) {
                free(ex);
                FAIL(PRO_TK_BAD_INPUTS, "sketch geometry (entity %d) lies where references %s and %s cross; "
                     "pass other sketch refs (e.g. an offset datum plane)", k, refs[0].name, refs[1].name);
            }
        }
        err = ProSectionEntityAdd(sec, (Pro2dEntdef *)&cs, &cs_id);
        if (err != PRO_TK_NO_ERROR) snprintf(mo_last_error, sizeof mo_last_error, "add sketch coordinate system");
        if (err == PRO_TK_NO_ERROR) err = sec_step(sec, ProSectionSolveRigid, "solve rigid");
        if (err == PRO_TK_NO_ERROR && sk->solve_mode == MO_SOLVE_RIGID_AUTODIM)
            err = sec_step(sec, ProSectionAutodim, "autodim");
    } else {
        /* Explicit dims first, then PTC's UtilSect.c sequence: autodim (adds weak dims
         * for what is still undetermined), fresh error list, regenerate (no solve). */
        err = add_dims(sec, &x, sk, ex, ids, n_refs, info);
        if (err == PRO_TK_NO_ERROR) err = sec_step(sec, ProSectionAutodim, "autodim");
    }
    if (err == PRO_TK_NO_ERROR) err = sec_step(sec, ProSectionRegenerate, "regenerate");

    /* Guard: the solver must not have moved the geometry we asked for. */
    if (err == PRO_TK_NO_ERROR) {
        double limit = sk->max_shift > 0 ? sk->max_shift : MO_MAX_SHIFT;
        info->max_point_shift = max_shift(sec, ex, sk->n_ents, &info->worst_entity);
        read_dims(sec, info);
        if (info->max_point_shift > limit) {
            err = PRO_TK_GENERAL_ERROR;
            snprintf(mo_last_error, sizeof mo_last_error,
                     "sketch solver moved entity %d by %.6f mm (limit %.6f; solve_mode %d; Creo default epsilon %.6g)",
                     info->worst_entity, info->max_point_shift, limit, sk->solve_mode, info->default_epsilon);
        }
    }
    free(ex);
    return err;
}

/* ------------------------------------------------------------------------ */
/* Sketched features (extrude / revolve)                                    */
/* ------------------------------------------------------------------------ */

typedef enum { SK_EXTRUDE, SK_REVOLVE } sk_kind;

#define DEC_OPT "default_dec_places"   /* Creo 13 has no sketcher_dec_places; autodim rounds to this */

static ProError create_sketched(ProMdl part, sk_kind kind, const char *name, const mo_sketch *sk,
                                double amount, const mo_solid_opts *o, int *feat_id, mo_sketch_info *info)
{
    ProElement tree = NULL, e, std_sec, setup, sk_elem, created = NULL;
    ProSelection sk_sel = NULL, msel = NULL;
    ref_plane refs[3];
    int n_refs = 0, i, have_feature = 0;
    double sk_o[3], sk_n[3];
    ProFeatureCreateOptions *opts = NULL;
    ProErrorlist errors;
    ProAsmcomppath comp_path;
    ProSection section;
    ProFeature feat;
    ProError err;
    char old_dec[64] = "";
    int dec_set = 0;

    mo_last_error[0] = 0;
    memset(info, 0, sizeof *info);
    memset(refs, 0, sizeof refs);

    if (!sk->plane || !sk->n_ents) FAIL(PRO_TK_BAD_INPUTS, "sketch needs a plane and entities");
    if ((err = plane_selection(part, sk->plane, &sk_sel, sk_o, sk_n)) != PRO_TK_NO_ERROR) return err;

    /* References: the requested planes, else default datum planes perpendicular to the sketch */
    if (sk->refs[0]) {
        for (i = 0; i < 2 && sk->refs[i]; i++) {
            ref_plane *r = &refs[n_refs];
            if ((err = plane_selection(part, sk->refs[i], &r->sel, r->origin, r->normal)) != PRO_TK_NO_ERROR) goto done;
            n_refs++;
            if (fabs(dot3(r->normal, sk_n)) > 1e-6) {
                err = PRO_TK_BAD_INPUTS;
                snprintf(mo_last_error, sizeof mo_last_error, "sketch ref '%s' is not perpendicular to '%s'",
                         sk->refs[i], sk->plane);
                goto done;
            }
            r->name = sk->refs[i];
            snprintf(info->refs[i], sizeof info->refs[0], "%s", r->name);
        }
    } else {
        for (i = 0; i < 3 && n_refs < 2; i++) {
            ref_plane *r = &refs[n_refs];
            if (strcmp(DEFAULT_PLANES[i], sk->plane) == 0) continue;
            if (plane_selection(part, DEFAULT_PLANES[i], &r->sel, r->origin, r->normal) != PRO_TK_NO_ERROR) continue;
            if (fabs(dot3(r->normal, sk_n)) > 1e-6) { ProSelectionFree(&r->sel); continue; }
            r->name = DEFAULT_PLANES[i];
            snprintf(info->refs[n_refs], sizeof info->refs[0], "%s", r->name);
            n_refs++;
        }
    }
    info->n_refs = n_refs;
    if (n_refs == 0) { err = PRO_TK_E_NOT_FOUND; snprintf(mo_last_error, sizeof mo_last_error,
        "no default datum plane is perpendicular to sketch plane '%s'", sk->plane); goto done; }

    /* Element tree (PTC UgSktExtrusion*.c / UgSktRevolve*.c) */
    ProElementAlloc(PRO_E_FEATURE_TREE, &tree);
    if (kind == SK_EXTRUDE) {
        ProElement depth_e, from_e, to_e;
        add_int(tree, PRO_E_FEATURE_FORM, PRO_EXTRUDE);
        add_int(tree, PRO_E_EXT_SURF_CUT_SOLID_TYPE, PRO_EXT_FEAT_TYPE_SOLID);
        add_int(tree, PRO_E_REMOVE_MATERIAL, o->cut ? PRO_EXT_MATERIAL_REMOVE : PRO_EXT_MATERIAL_ADD);
        add_int(tree, PRO_E_FEAT_FORM_IS_THIN, PRO_EXT_FEAT_FORM_NO_THIN);
        add_compound(tree, PRO_E_STD_EXT_DEPTH, &depth_e);
        add_compound(depth_e, PRO_E_EXT_DEPTH_FROM, &from_e);
        add_int(from_e, PRO_E_EXT_DEPTH_FROM_TYPE, PRO_EXT_DEPTH_FROM_BLIND);
        add_double(from_e, PRO_E_EXT_DEPTH_FROM_VALUE, amount);
        add_compound(depth_e, PRO_E_EXT_DEPTH_TO, &to_e);
        add_int(to_e, PRO_E_EXT_DEPTH_TO_TYPE, PRO_EXT_DEPTH_SYMMETRIC);
    } else {
        ProElement ang, from_e, to_e;
        add_int(tree, PRO_E_FEATURE_FORM, PRO_REVOLVE);
        add_int(tree, PRO_E_EXT_SURF_CUT_SOLID_TYPE, PRO_REV_FEAT_TYPE_SOLID);
        add_int(tree, PRO_E_REMOVE_MATERIAL, o->cut ? PRO_REV_MATERIAL_REMOVE : PRO_REV_MATERIAL_ADD);
        add_int(tree, PRO_E_FEAT_FORM_IS_THIN, PRO_REV_FEAT_FORM_NO_THIN);
        /* One-sided angle as documented in ProRevolve.h: TO = ANGLE (value), FROM = NONE.
         * (The old sample's FROM=ANGLE + TO=SYMMETRIC is rejected for 360 deg.) */
        add_compound(tree, PRO_E_REV_ANGLE, &ang);
        add_compound(ang, PRO_E_REV_ANGLE_FROM, &from_e);
        add_int(from_e, PRO_E_REV_ANGLE_FROM_TYPE, PRO_REV_ANG_FROM_NONE);
        add_compound(ang, PRO_E_REV_ANGLE_TO, &to_e);
        add_int(to_e, PRO_E_REV_ANGLE_TO_TYPE, PRO_REV_ANG_TO_ANGLE);
        add_double(to_e, PRO_E_REV_ANGLE_TO_VAL, amount);
    }
    add_compound(tree, PRO_E_STD_SECTION, &std_sec);
    add_compound(std_sec, PRO_E_STD_SEC_SETUP_PLANE, &setup);
    add_ref(setup, PRO_E_STD_SEC_PLANE, sk_sel);
    add_int(setup, PRO_E_STD_SEC_PLANE_VIEW_DIR, PRO_SEC_VIEW_DIR_SIDE_ONE);
    add_int(setup, PRO_E_STD_SEC_PLANE_ORIENT_DIR, PRO_SEC_ORIENT_DIR_RIGHT);
    add_ref(setup, PRO_E_STD_SEC_PLANE_ORIENT_REF, refs[0].sel);

    /* Incomplete feature first, so Creo initialises the sketch */
    model_selection(part, &msel);
    ProArrayAlloc(1, sizeof(ProFeatureCreateOptions), 1, (ProArray *)&opts);
    opts[0] = PRO_FEAT_CR_INCOMPLETE_FEAT;
    memset(&errors, 0, sizeof errors);
    err = ProFeatureWithoptionsCreate(msel, tree, opts, PRO_REGEN_NO_FLAGS, &feat, &errors);
    if (err != PRO_TK_NO_ERROR) { note_errorlist("create incomplete feature", &errors); goto done; }
    have_feature = 1;

    if ((err = ProFeatureElemtreeExtract(&feat, NULL, PRO_FEAT_EXTRACT_NO_OPTS, &created)) != PRO_TK_NO_ERROR) goto done;
    if ((err = elem_get(created, PRO_E_STD_SECTION, PRO_E_SKETCHER, &sk_elem)) != PRO_TK_NO_ERROR) goto done;
    if ((err = ProElementSpecialvalueGet(sk_elem, NULL, (void **)&section)) != PRO_TK_NO_ERROR) goto done;

    /* Autodim rounds dimension values to sketcher_dec_places; raise it while this
     * feature is solved and completed, restore it afterwards (see done:). */
    if (sk->dec_places > 0 && mo_config_get(DEC_OPT, old_dec, sizeof old_dec) == PRO_TK_NO_ERROR) {
        char v[16];
        snprintf(v, sizeof v, "%d", sk->dec_places);
        if (mo_config_set(DEC_OPT, v) == PRO_TK_NO_ERROR) dec_set = 1;
    }

    if ((err = build_section(section, sk, sk_o, sk_n, refs, n_refs, info)) != PRO_TK_NO_ERROR) goto done;

    /* Material side / direction (valid once the section exists). Defaults follow PTC samples:
     * extrude add SIDE_ONE, extrude cut SIDE_TWO; revolve left to Creo unless overridden. */
    if (elem_get(created, PRO_E_STD_MATRLSIDE, 0, &e) == PRO_TK_NO_ERROR) {
        int side = o->material_side;
        if (!side && kind == SK_EXTRUDE) side = o->cut ? PRO_EXT_MATERIAL_SIDE_TWO : PRO_EXT_MATERIAL_SIDE_ONE;
        if (side) ProElementIntegerSet(e, side);
    }
    if (elem_get(created, PRO_E_STD_DIRECTION, 0, &e) == PRO_TK_NO_ERROR) {
        int dir = o->direction;
        if (!dir && kind == SK_EXTRUDE) dir = PRO_EXT_CR_IN_SIDE_TWO;
        if (dir) ProElementIntegerSet(e, dir);
    }

    ProSelectionAsmcomppathGet(msel, &comp_path);
    opts[0] = CREATE_OPT;
    memset(&errors, 0, sizeof errors);
    err = ProFeatureWithoptionsRedefine(&comp_path, &feat, created, opts, PRO_REGEN_NO_FLAGS, &errors);
    if (err != PRO_TK_NO_ERROR) { note_errorlist("complete feature (redefine)", &errors); goto done; }

    if (feature_failed(part, feat.id)) {
        err = PRO_TK_GENERAL_ERROR;
        snprintf(mo_last_error, sizeof mo_last_error, "feature failed to regenerate");
        goto done;
    }
    *feat_id = feat.id;
    rename_feature(part, feat.id, name);

done:
    if (dec_set) mo_config_set(DEC_OPT, old_dec);
    if (created) ProFeatureElemtreeFree(&feat, created);
    if (err != PRO_TK_NO_ERROR && have_feature) mo_feature_delete(part, feat.id);   /* no half-built leftovers */
    if (tree) ProElementFree(&tree);
    if (opts) ProArrayFree((ProArray *)&opts);
    if (msel) ProSelectionFree(&msel);
    if (sk_sel) ProSelectionFree(&sk_sel);
    for (i = 0; i < n_refs; i++) if (refs[i].sel) ProSelectionFree(&refs[i].sel);
    return err;
}

ProError mo_extrude(ProMdl part, const char *name, const mo_sketch *sk, double depth,
                    const mo_solid_opts *opts, int *feat_id, mo_sketch_info *info)
{
    if (depth <= 0) FAIL(PRO_TK_BAD_INPUTS, "depth must be > 0");
    return create_sketched(part, SK_EXTRUDE, name, sk, depth, opts, feat_id, info);
}

ProError mo_revolve(ProMdl part, const char *name, const mo_sketch *sk, double angle,
                    const mo_solid_opts *opts, int *feat_id, mo_sketch_info *info)
{
    if (angle <= 0 || angle > 360) FAIL(PRO_TK_BAD_INPUTS, "angle must be in (0, 360]");
    return create_sketched(part, SK_REVOLVE, name, sk, angle, opts, feat_id, info);
}

/* ------------------------------------------------------------------------ */
/* Cosmetic thread                                                          */
/* ------------------------------------------------------------------------ */

typedef struct { ProGeomitem items[16]; int n; } srf_list;

static ProError collect_surface_cb(ProGeomitem *item, ProError status, ProAppData data)
{
    srf_list *l = (srf_list *)data;
    if (l->n < 16) l->items[l->n++] = *item;
    return PRO_TK_NO_ERROR;
}

/* Surface data of a geometry item; caller frees with ProGeomitemdataFree. */
static ProSurfacedata *surface_data(ProGeomitem *item, ProGeomitemdata **gd)
{
    *gd = NULL;
    if (ProGeomitemdataGet(item, gd) != PRO_TK_NO_ERROR || !*gd) return NULL;
    if ((*gd)->obj_type != PRO_SURFACE) { ProGeomitemdataFree(gd); return NULL; }
    return (*gd)->data.p_surface_data;
}

static ProError feature_by_name(ProMdl part, const char *name, ProFeature *f)
{
    ProName w;
    ProStringToWstring(w, (char *)name);
    if (ProModelitemByNameInit(part, PRO_FEATURE, w, (ProModelitem *)f) != PRO_TK_NO_ERROR)
        FAIL(PRO_TK_E_NOT_FOUND, "feature '%s' not found", name);
    return PRO_TK_NO_ERROR;
}

/* Projection of a box centre onto the axis (origin, unit dir) */
static double box_center_on_axis(const double mn[3], const double mx[3], const double o[3], const double dir[3])
{
    double c[3], d[3];
    int i;
    for (i = 0; i < 3; i++) c[i] = 0.5 * (mn[i] + mx[i]);
    sub3(c, o, d);
    return dot3(d, dir);
}

/* variant bits (diagnostics while the element tree is being worked out):
 *  1 add PRO_E_FEATURE_FORM = PRO_REVOLVE     2 add PRO_E_STD_FEATURE_NAME
 *  4 create incomplete first, then redefine     8 omit the diameter element
 * 16 omit PRO_E_THRD_TYPE_OPT_NEW */
static ProError create_thread(ProMdl part, ProSelection srf, ProSelection start, double diameter,
                              double depth, int flip, int variant, int *feat_id)
{
    ProElement tree = NULL, dep;
    ProSelection msel = NULL;
    ProFeatureCreateOptions *opts = NULL;
    ProErrorlist errors;
    ProFeature feat;
    ProElement e;
    ProError err;

    ProElementAlloc(PRO_E_FEATURE_TREE, &tree);
    add_int(tree, PRO_E_FEATURE_TYPE, PRO_FEAT_THREAD);
    if (variant & 1) add_int(tree, PRO_E_FEATURE_FORM, PRO_REVOLVE);
    if (variant & 2) {
        ProName w;
        ProStringToWstring(w, "COSMETIC_THREAD");
        ProElementAlloc(PRO_E_STD_FEATURE_NAME, &e);
        ProElementWstringSet(e, w);
        ProElemtreeElementAdd(tree, NULL, e);
    }
    if (!(variant & 16)) {
        ProElementAlloc(PRO_E_THRD_TYPE_OPT_NEW, &e);            /* simple thread */
        ProElementBooleanSet(e, PRO_B_FALSE);
        ProElemtreeElementAdd(tree, NULL, e);
    }
    add_ref(tree, PRO_E_THRD_SURF_NEW, srf);
    if (!(variant & 8)) add_double(tree, PRO_E_THRD_DIAM_NEW, diameter);
    add_ref(tree, PRO_E_THRD_START_REF_NEW, start);
    add_compound(tree, PRO_E_THRD_DEP_COMP_NEW, &dep);
    ProElementAlloc(PRO_E_THRD_DEP_OPT_NEW, &e);             /* blind */
    ProElementBooleanSet(e, PRO_B_FALSE);
    ProElemtreeElementAdd(dep, NULL, e);
    add_int(dep, PRO_E_THRD_FLIP_OPT_NEW, flip);
    add_double(dep, PRO_E_THRD_DEP_VAL_NEW, depth);

    model_selection(part, &msel);
    ProArrayAlloc(1, sizeof(ProFeatureCreateOptions), 1, (ProArray *)&opts);
    opts[0] = (variant & 4) ? PRO_FEAT_CR_INCOMPLETE_FEAT : CREATE_OPT;
    memset(&errors, 0, sizeof errors);
    err = ProFeatureWithoptionsCreate(msel, tree, opts, PRO_REGEN_NO_FLAGS, &feat, &errors);
    if (err != PRO_TK_NO_ERROR) {
        note_errorlist((variant & 4) ? "create incomplete cosmetic thread" : "create cosmetic thread", &errors);
        snprintf(mo_last_error + strlen(mo_last_error), sizeof mo_last_error - strlen(mo_last_error),
                 " (%s, %d element errors, variant %d)", mo_err_name(err), errors.error_number, variant);
    } else if (variant & 4) {
        ProAsmcomppath cp;
        ProElement created = NULL;
        char tmp[PRO_PATH_SIZE];
        ProPath wpath;
        const char *td = getenv("TEMP");
        ProSelectionAsmcomppathGet(msel, &cp);
        /* diagnostics: what we sent, and what Creo made of it */
        snprintf(tmp, sizeof tmp, "%s\\creo_bridge_thread_in.xml", td ? td : ".");
        ProStringToWstring(wpath, tmp);
        ProElemtreeWrite(tree, PRO_ELEMTREE_XML, wpath);
        if (ProFeatureElemtreeExtract(&feat, NULL, PRO_FEAT_EXTRACT_NO_OPTS, &created) == PRO_TK_NO_ERROR) {
            snprintf(tmp, sizeof tmp, "%s\\creo_bridge_thread_out.xml", td ? td : ".");
            ProStringToWstring(wpath, tmp);
            ProElemtreeWrite(created, PRO_ELEMTREE_XML, wpath);
        }
        opts[0] = CREATE_OPT;
        memset(&errors, 0, sizeof errors);
        err = ProFeatureWithoptionsRedefine(&cp, &feat, (variant & 32) && created ? created : tree,
                                            opts, PRO_REGEN_NO_FLAGS, &errors);
        if (created) ProFeatureElemtreeFree(&feat, created);
        if (err != PRO_TK_NO_ERROR) {
            note_errorlist("complete cosmetic thread (redefine)", &errors);
            snprintf(mo_last_error + strlen(mo_last_error), sizeof mo_last_error - strlen(mo_last_error),
                     " (%s, %d element errors)", mo_err_name(err), errors.error_number);
            mo_feature_delete(part, feat.id);
        }
    }
    if (err == PRO_TK_NO_ERROR) *feat_id = feat.id;
    ProArrayFree((ProArray *)&opts);
    ProSelectionFree(&msel);
    ProElementFree(&tree);
    return err;
}

/* Finds a cylinder of the SOLID with the given axis and radius. Surfaces listed by
 * ProFeatureGeomitemVisit on a revolve cut did not resolve as thread references
 * (PRO_REF_MISSING in the element tree), so the reference comes from the solid. */
typedef struct { double o[3], d[3], r; int id; } cyl_find;

static ProError solid_cyl_cb(ProSurface s, ProError status, ProAppData app)
{
    cyl_find *c = (cyl_find *)app;
    ProGeomitemdata *gd = NULL;
    ProError ret = PRO_TK_NO_ERROR;
    if (ProSurfaceDataGet(s, &gd) != PRO_TK_NO_ERROR || !gd) return PRO_TK_NO_ERROR;
    if (gd->data.p_surface_data->type == PRO_SRF_CYL) {
        const ProCylinderdata *cy = &gd->data.p_surface_data->srf_shape.cylinder;
        double e3[3], w[3], t, off[3];
        int j;
        for (j = 0; j < 3; j++) e3[j] = cy->e3[j];
        unit3(e3);
        sub3(cy->origin, c->o, w);
        t = dot3(w, c->d);
        for (j = 0; j < 3; j++) off[j] = w[j] - t * c->d[j];
        if (fabs(cy->radius - c->r) < 1e-6 && fabs(fabs(dot3(e3, c->d)) - 1) < 1e-9 && sqrt(dot3(off, off)) < 1e-6) {
            ProSurfaceIdGet(s, &c->id);
            ret = PRO_TK_E_FOUND;
        }
    }
    ProGeomitemdataFree(&gd);
    return ret;
}

ProError mo_cosmetic_thread(ProMdl part, const char *name, const char *hole_feature,
                            const char *start_plane, double diameter, double depth,
                            int variant, int *feat_id, int *verified)
{
    ProFeature hole, thr;
    srf_list hs, ts;
    ProGeomitemdata *gd = NULL;
    ProSurfacedata *sd;
    ProSelection srf_sel = NULL, start_sel = NULL;
    double axis_o[3], axis_d[3], hole_lo = 0, hole_hi = 0, hole_r = 0, po[3], pn[3];
    int cyl = -1, i, attempt;
    ProError err;

    mo_last_error[0] = 0;
    *verified = 0;
    if (diameter <= 0 || depth <= 0) FAIL(PRO_TK_BAD_INPUTS, "diameter and depth must be > 0");
    if ((err = feature_by_name(part, hole_feature, &hole)) != PRO_TK_NO_ERROR) return err;

    /* The hole's cylindrical surface (a revolve gives two half cylinders; any one will do) */
    hs.n = 0;
    ProFeatureGeomitemVisit(&hole, PRO_SURFACE, collect_surface_cb, NULL, (ProAppData)&hs);
    /* Largest cylinder: the profile line on the axis revolves into a degenerate
     * cylinder of radius ~1e-5, which must not be taken. */
    for (i = 0; i < hs.n; i++) {
        if ((sd = surface_data(&hs.items[i], &gd)) != NULL) {
            if (sd->type == PRO_SRF_CYL && sd->srf_shape.cylinder.radius > 1e-3 &&
                sd->srf_shape.cylinder.radius > hole_r) {
                const ProCylinderdata *c = &sd->srf_shape.cylinder;
                int j;
                for (j = 0; j < 3; j++) { axis_o[j] = c->origin[j]; axis_d[j] = c->e3[j]; }
                unit3(axis_d);
                hole_r = c->radius;
                hole_lo = hole_hi = box_center_on_axis(sd->xyz_min, sd->xyz_max, axis_o, axis_d);
                {   /* axial extent from the approximate box corners */
                    double a[3], b[3], ta, tb;
                    sub3(sd->xyz_min, axis_o, a); sub3(sd->xyz_max, axis_o, b);
                    ta = dot3(a, axis_d); tb = dot3(b, axis_d);
                    hole_lo = fmin(ta, tb); hole_hi = fmax(ta, tb);
                }
                cyl = i;
            }
            ProGeomitemdataFree(&gd);
        }
    }
    if (cyl < 0) FAIL(PRO_TK_E_NOT_FOUND, "feature '%s' has no cylindrical surface", hole_feature);

    {
        cyl_find cf;
        ProModelitem srf_item;
        memcpy(cf.o, axis_o, sizeof cf.o);
        memcpy(cf.d, axis_d, sizeof cf.d);
        cf.r = hole_r;
        cf.id = -1;
        ProSolidSurfaceVisit((ProSolid)part, solid_cyl_cb, NULL, (ProAppData)&cf);
        if (cf.id < 0) FAIL(PRO_TK_E_NOT_FOUND, "no solid cylinder of radius %g on the axis of '%s'", hole_r, hole_feature);
        ProModelitemInit(part, cf.id, PRO_SURFACE, &srf_item);
        if ((err = ProSelectionAlloc(NULL, &srf_item, &srf_sel)) != PRO_TK_NO_ERROR)
            FAIL(err, "select hole surface");
    }
    if ((err = plane_selection(part, start_plane, &start_sel, po, pn)) != PRO_TK_NO_ERROR) {
        ProSelectionFree(&srf_sel);
        return err;
    }

    /* Try the normal direction, then the flipped one; keep the one whose thread
     * surface lies within the hole's cylinder along the axis. */
    for (attempt = 0; attempt < 2; attempt++) {
        int flip = attempt == 0 ? PRO_COSTHREAD_THD_FLIP_OPT_NORM : PRO_COSTHREAD_THD_FLIP_OPT_FLIP;
        double t = 0;
        int found = 0;
        if ((err = create_thread(part, srf_sel, start_sel, diameter, depth, flip, variant, feat_id)) != PRO_TK_NO_ERROR) continue;
        if (feature_failed(part, *feat_id)) {
            mo_feature_delete(part, *feat_id);
            err = PRO_TK_GENERAL_ERROR;
            snprintf(mo_last_error, sizeof mo_last_error, "cosmetic thread failed to regenerate");
            continue;
        }
        ProFeatureInit((ProSolid)part, *feat_id, &thr);
        ts.n = 0;
        ProFeatureGeomitemVisit(&thr, PRO_SURFACE, collect_surface_cb, NULL, (ProAppData)&ts);
        for (i = 0; i < ts.n && !found; i++) {
            if ((sd = surface_data(&ts.items[i], &gd)) != NULL) {
                t = box_center_on_axis(sd->xyz_min, sd->xyz_max, axis_o, axis_d);
                found = 1;
                ProGeomitemdataFree(&gd);
            }
        }
        if (!found) break;                     /* nothing to check against; keep it */
        if (t >= hole_lo - 1e-3 && t <= hole_hi + 1e-3) { *verified = 1; break; }
        mo_feature_delete(part, *feat_id);      /* thread points out of the hole: flip */
        err = PRO_TK_GENERAL_ERROR;
        snprintf(mo_last_error, sizeof mo_last_error,
                 "cosmetic thread lies outside hole '%s' in both directions", hole_feature);
    }
    ProSelectionFree(&srf_sel);
    ProSelectionFree(&start_sel);
    if (err == PRO_TK_NO_ERROR) rename_feature(part, *feat_id, name);
    return err;
}

ProError mo_feature_dump_tree(ProMdl part, const char *feature, const char *path)
{
    ProFeature f;
    ProElement tree = NULL;
    ProPath w;
    ProError err;
    mo_last_error[0] = 0;
    if ((err = feature_by_name(part, feature, &f)) != PRO_TK_NO_ERROR) return err;
    if ((err = ProFeatureElemtreeExtract(&f, NULL, PRO_FEAT_EXTRACT_NO_OPTS, &tree)) != PRO_TK_NO_ERROR)
        FAIL(err, "extract element tree of '%s'", feature);
    ProStringToWstring(w, (char *)path);
    err = ProElemtreeWrite(tree, PRO_ELEMTREE_XML, w);
    ProFeatureElemtreeFree(&f, tree);
    if (err != PRO_TK_NO_ERROR) FAIL(err, "write %s", path);
    return PRO_TK_NO_ERROR;
}

/* ------------------------------------------------------------------------ */
/* Dimensions / relations                                                   */
/* ------------------------------------------------------------------------ */

typedef struct { int feat_id; mo_dim_cb cb; void *data; const char *find; ProDimension *hit; } dim_ctx;

static void dim_fill(ProDimension *d, int feat_id, mo_dim_info *out)
{
    ProName w;
    ProDimensiontype t = 0;
    memset(out, 0, sizeof *out);
    out->id = d->id;
    out->feat_id = feat_id;
    if (ProDimensionSymbolGet(d, w) == PRO_TK_NO_ERROR) ProWstringToString(out->symbol, w);
    ProDimensionValueGet(d, &out->value);
    ProDimensionTypeGet(d, &t);
    out->type = (int)t;
}

static ProError dim_visit_cb(ProDimension *d, ProError status, ProAppData app)
{
    dim_ctx *c = (dim_ctx *)app;
    mo_dim_info info;
    dim_fill(d, c->feat_id, &info);
    if (c->find) {
        if (strcmp(info.symbol, c->find) == 0) { *c->hit = *d; return PRO_TK_E_FOUND; }
        return PRO_TK_NO_ERROR;
    }
    c->cb(&info, c->data);
    return PRO_TK_NO_ERROR;
}

static ProError feat_dims_cb(ProFeature *f, ProError status, ProAppData app)
{
    dim_ctx *c = (dim_ctx *)app;
    ProError err;
    c->feat_id = f->id;
    err = ProFeatureDimensionVisit(f, dim_visit_cb, NULL, app);
    return (c->find && err == PRO_TK_E_FOUND) ? PRO_TK_E_FOUND : PRO_TK_NO_ERROR;
}

ProError mo_visit_dims(ProMdl part, int feat_id, mo_dim_cb cb, void *data)
{
    dim_ctx c;
    memset(&c, 0, sizeof c);
    c.cb = cb; c.data = data;
    mo_last_error[0] = 0;
    if (feat_id >= 0) {
        ProFeature f;
        if (ProFeatureInit((ProSolid)part, feat_id, &f) != PRO_TK_NO_ERROR) FAIL(PRO_TK_E_NOT_FOUND, "no feature %d", feat_id);
        return feat_dims_cb(&f, PRO_TK_NO_ERROR, (ProAppData)&c);
    }
    ProSolidFeatVisit((ProSolid)part, feat_dims_cb, NULL, (ProAppData)&c);
    return PRO_TK_NO_ERROR;
}

ProError mo_dim_set(ProMdl part, const char *symbol, const double *value,
                    const char *new_symbol, mo_dim_info *out)
{
    ProDimension d;
    dim_ctx c;
    ProError err;

    mo_last_error[0] = 0;
    memset(&c, 0, sizeof c);
    c.find = symbol; c.hit = &d;
    d.id = -1;
    ProSolidFeatVisit((ProSolid)part, feat_dims_cb, NULL, (ProAppData)&c);
    if (d.id < 0) FAIL(PRO_TK_E_NOT_FOUND, "dimension '%s' not found", symbol);
    if (value) {
        if ((err = ProDimensionValueSet(&d, *value)) != PRO_TK_NO_ERROR) FAIL(err, "set value of %s", symbol);
        if ((err = ProSolidRegenerate((ProSolid)part, PRO_REGEN_NO_FLAGS)) != PRO_TK_NO_ERROR)
            FAIL(err, "regenerate after changing %s", symbol);
    }
    if (new_symbol && *new_symbol) {
        ProName w;
        ProStringToWstring(w, (char *)new_symbol);
        if ((err = ProDimensionSymbolSet(&d, w)) != PRO_TK_NO_ERROR) FAIL(err, "rename %s to %s", symbol, new_symbol);
    }
    dim_fill(&d, c.feat_id, out);
    return PRO_TK_NO_ERROR;
}

ProError mo_relations(ProMdl part, int set, const char **lines, int n, mo_line_cb cb, void *data)
{
    ProModelitem item;
    ProRelset rs;
    ProWstring *got = NULL;
    ProError err;
    int i, cnt = 0;

    mo_last_error[0] = 0;
    ProMdlToModelitem(part, &item);
    if (ProModelitemToRelset(&item, &rs) != PRO_TK_NO_ERROR) {
        if (!set) return PRO_TK_NO_ERROR;           /* no relations yet */
        if ((err = ProRelsetCreate(&item, &rs)) != PRO_TK_NO_ERROR) FAIL(err, "create relation set");
    }
    if (set) {
        /* Like PTC's UgRelsEdit.c: the line array must be a ProArray */
        ProWstring *w = NULL;
        wchar_t **bufs = (wchar_t **)calloc((size_t)(n > 0 ? n : 1), sizeof(wchar_t *));
        ProArrayAlloc(0, sizeof(ProWstring), 1, (ProArray *)&w);
        for (i = 0; i < n; i++) {
            bufs[i] = (wchar_t *)calloc(strlen(lines[i]) + 1, sizeof(wchar_t));
            ProStringToWstring(bufs[i], (char *)lines[i]);
            ProArrayObjectAdd((ProArray *)&w, PRO_VALUE_UNUSED, 1, &bufs[i]);
        }
        err = ProRelsetRelationsSet(&rs, w, n);
        ProArrayFree((ProArray *)&w);
        for (i = 0; i < n; i++) free(bufs[i]);
        free(bufs);
        if (err != PRO_TK_NO_ERROR) FAIL(err, "set relations");
        if ((err = ProRelsetRegenerate(&rs)) != PRO_TK_NO_ERROR) FAIL(err, "relation error (check the syntax and symbols)");
        if ((err = ProSolidRegenerate((ProSolid)part, PRO_REGEN_NO_FLAGS)) != PRO_TK_NO_ERROR) FAIL(err, "regenerate");
    }
    ProArrayAlloc(0, sizeof(ProWstring), 1, (ProArray *)&got);
    if (ProRelsetRelationsGet(&rs, &got) == PRO_TK_NO_ERROR && got) {
        ProArraySizeGet((ProArray)got, &cnt);
        for (i = 0; i < cnt; i++) {
            char buf[1024];
            ProWstringToString(buf, got[i]);
            cb(buf, data);
        }
        ProArrayFree((ProArray *)&got);
    }
    return PRO_TK_NO_ERROR;
}

/* ------------------------------------------------------------------------ */
/* Model parameters                                                         */
/* ------------------------------------------------------------------------ */

/* wchar_t (UTF-16 on Windows) -> UTF-8, bounded. */
static void w2utf8(char *out, size_t cap, const wchar_t *w)
{
    size_t n = 0;
    if (!cap) return;
    for (; w && *w; w++) {
        unsigned long c = (unsigned long)*w;
        char tmp[4];
        size_t k, len;
        if (c >= 0xD800 && c <= 0xDBFF && w[1] >= 0xDC00 && w[1] <= 0xDFFF) {
            c = 0x10000 + ((c - 0xD800) << 10) + ((unsigned long)w[1] - 0xDC00);
            w++;
        }
        if (c < 0x80) { tmp[0] = (char)c; len = 1; }
        else if (c < 0x800) { tmp[0] = (char)(0xC0 | (c >> 6)); tmp[1] = (char)(0x80 | (c & 0x3F)); len = 2; }
        else if (c < 0x10000) {
            tmp[0] = (char)(0xE0 | (c >> 12)); tmp[1] = (char)(0x80 | ((c >> 6) & 0x3F));
            tmp[2] = (char)(0x80 | (c & 0x3F)); len = 3;
        } else {
            tmp[0] = (char)(0xF0 | (c >> 18)); tmp[1] = (char)(0x80 | ((c >> 12) & 0x3F));
            tmp[2] = (char)(0x80 | ((c >> 6) & 0x3F)); tmp[3] = (char)(0x80 | (c & 0x3F)); len = 4;
        }
        if (n + len >= cap) break;
        for (k = 0; k < len; k++) out[n++] = tmp[k];
    }
    out[n] = 0;
}

/* UTF-8 -> wchar_t (UTF-16), at most cap-1 units. Returns 0 if s did not fit. */
static int utf8_2w(wchar_t *out, size_t cap, const char *s)
{
    size_t n = 0;
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        unsigned long c;
        if (*p < 0x80) c = *p++;
        else if ((*p & 0xE0) == 0xC0 && p[1]) { c = ((unsigned long)(p[0] & 0x1F) << 6) | (p[1] & 0x3F); p += 2; }
        else if ((*p & 0xF0) == 0xE0 && p[1] && p[2]) {
            c = ((unsigned long)(p[0] & 0x0F) << 12) | ((unsigned long)(p[1] & 0x3F) << 6) | (p[2] & 0x3F); p += 3;
        } else if ((*p & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) {
            c = ((unsigned long)(p[0] & 0x07) << 18) | ((unsigned long)(p[1] & 0x3F) << 12) |
                ((unsigned long)(p[2] & 0x3F) << 6) | (p[3] & 0x3F); p += 4;
        } else { c = '?'; p++; }
        if (c >= 0x10000) {
            if (n + 2 >= cap) { out[n] = 0; return 0; }
            c -= 0x10000;
            out[n++] = (wchar_t)(0xD800 + (c >> 10));
            out[n++] = (wchar_t)(0xDC00 + (c & 0x3FF));
        } else {
            if (n + 1 >= cap) { out[n] = 0; return 0; }
            out[n++] = (wchar_t)c;
        }
    }
    out[n] = 0;
    return 1;
}

static void pv_from_pro(const ProParamvalue *pv, mo_param_value *out)
{
    memset(out, 0, sizeof *out);
    out->type = (int)pv->type;
    switch (pv->type) {
    case PRO_PARAM_DOUBLE:  out->d = pv->value.d_val; break;
    case PRO_PARAM_STRING:  w2utf8(out->s, sizeof out->s, pv->value.s_val); break;
    case PRO_PARAM_INTEGER:
    case PRO_PARAM_NOTE_ID: out->i = pv->value.i_val; break;
    case PRO_PARAM_BOOLEAN: out->i = pv->value.l_val ? 1 : 0; break;
    default: break;
    }
}

static int pv_to_pro(const mo_param_value *v, ProParamvalue *pv)
{
    memset(pv, 0, sizeof *pv);
    pv->type = (ProParamvalueType)v->type;
    switch (v->type) {
    case PRO_PARAM_DOUBLE:  pv->value.d_val = v->d; return 1;
    case PRO_PARAM_STRING:  return utf8_2w(pv->value.s_val, PRO_LINE_SIZE, v->s);
    case PRO_PARAM_INTEGER:
    case PRO_PARAM_NOTE_ID: pv->value.i_val = v->i; return 1;
    case PRO_PARAM_BOOLEAN: pv->value.l_val = (short)(v->i ? 1 : 0); return 1;
    default: return 0;
    }
}

static double pv_num(const ProParamvalue *pv)
{
    if (pv->type == PRO_PARAM_DOUBLE) return pv->value.d_val;
    if (pv->type == PRO_PARAM_INTEGER) return (double)pv->value.i_val;
    return 0;
}

static void param_fill(ProParameter *p, mo_param_info *out)
{
    ProParamvalue pv;
    ProUnititem unit;
    ProBoolean b = PRO_B_FALSE;
    ProParamvalue *vals = NULL;
    ProParamLimit lo, hi;
    wchar_t *desc = NULL;

    memset(out, 0, sizeof *out);
    w2utf8(out->name, sizeof out->name, p->id);
    out->value.type = PRO_PARAM_NOT_SET;
    if (ProParameterValueWithUnitsGet(p, &pv, NULL) == PRO_TK_NO_ERROR) pv_from_pro(&pv, &out->value);
    if (ProParameterUnitsGet(p, &unit) == PRO_TK_NO_ERROR) w2utf8(out->unit, sizeof out->unit, unit.name);
    if (ProParameterDescriptionGet(p, &desc) == PRO_TK_NO_ERROR && desc) {
        w2utf8(out->description, sizeof out->description, desc);
        ProWstringFree(desc);
    }
    if (ProParameterDesignationVerify(p, &b) == PRO_TK_NO_ERROR) out->designated = b == PRO_B_TRUE;

    b = PRO_B_FALSE;
    if (ProParameterIsEnumerated(p, &b, &vals) == PRO_TK_NO_ERROR && b == PRO_B_TRUE && vals) {
        int i, n = 0;
        ProArraySizeGet((ProArray)vals, &n);
        for (i = 0; i < n && i < MO_PARAM_MAX_ENUM; i++) pv_from_pro(&vals[i], &out->enum_values[i]);
        out->n_enum = i;
    }
    if (vals) ProArrayFree((ProArray *)&vals);

    b = PRO_B_FALSE;
    if (ProParameterRangeGet(p, &b, &lo, &hi) == PRO_TK_NO_ERROR && b == PRO_B_TRUE) {
        out->has_range = 1;
        out->min_type = (int)lo.type; out->min = pv_num(&lo.value);
        out->max_type = (int)hi.type; out->max = pv_num(&hi.value);
    }
}

typedef struct { mo_param_cb cb; void *data; } param_ctx;

static ProError param_visit_cb(ProParameter *p, ProError status, ProAppData app)
{
    param_ctx *c = (param_ctx *)app;
    mo_param_info info;
    param_fill(p, &info);
    c->cb(&info, c->data);
    return PRO_TK_NO_ERROR;
}

ProError mo_visit_params(ProMdl part, mo_param_cb cb, void *data)
{
    ProModelitem item;
    param_ctx c;
    ProError err;
    mo_last_error[0] = 0;
    c.cb = cb; c.data = data;
    if ((err = ProMdlToModelitem(part, &item)) != PRO_TK_NO_ERROR) FAIL(err, "model item of part");
    err = ProParameterVisit(&item, NULL, param_visit_cb, (ProAppData)&c);
    if (err != PRO_TK_NO_ERROR && err != PRO_TK_E_NOT_FOUND) FAIL(err, "visit parameters");
    return PRO_TK_NO_ERROR;
}

static ProError param_init(ProMdl part, const char *name, ProModelitem *item, ProParameter *p)
{
    ProName w;
    ProError err;
    if (!name || !*name) FAIL(PRO_TK_BAD_INPUTS, "parameter name missing");
    if (strlen(name) >= PRO_NAME_SIZE) FAIL(PRO_TK_BAD_INPUTS, "parameter name '%s' longer than %d chars", name, PRO_NAME_SIZE - 1);
    if ((err = ProMdlToModelitem(part, item)) != PRO_TK_NO_ERROR) FAIL(err, "model item of part");
    ProStringToWstring(w, (char *)name);
    return ProParameterInit(item, w, p);
}

static const char *pv_type_name(int t)
{
    switch (t) {
    case PRO_PARAM_DOUBLE:  return "real";
    case PRO_PARAM_STRING:  return "string";
    case PRO_PARAM_INTEGER: return "integer";
    case PRO_PARAM_BOOLEAN: return "bool";
    case PRO_PARAM_NOTE_ID: return "note";
    default:                return "unset";
    }
}

ProError mo_param_set(ProMdl part, const mo_param_spec *spec, int *created, mo_param_info *out)
{
    ProModelitem item;
    ProParameter p;
    ProParamvalue pv, cur;
    mo_param_value v = spec->value;
    ProError err;

    mo_last_error[0] = 0;
    *created = 0;
    err = param_init(part, spec->name, &item, &p);
    if (err != PRO_TK_NO_ERROR && err != PRO_TK_E_NOT_FOUND) {
        if (!mo_last_error[0]) snprintf(mo_last_error, sizeof mo_last_error, "look up parameter '%s'", spec->name);
        return err;
    }

    if (err == PRO_TK_E_NOT_FOUND) {
        ProUnititem unit, *up = NULL;
        ProName w;
        if (!spec->create) FAIL(PRO_TK_E_NOT_FOUND, "parameter '%s' does not exist (create not allowed)", spec->name);
        if (!spec->has_value) FAIL(PRO_TK_BAD_INPUTS, "new parameter '%s' needs a value", spec->name);
        if (!pv_to_pro(&v, &pv)) FAIL(PRO_TK_BAD_INPUTS, "value of '%s' too long (max %d chars)", spec->name, PRO_LINE_SIZE - 1);
        if (spec->unit && *spec->unit) {
            ProPath wu;
            if (!utf8_2w(wu, PRO_PATH_SIZE, spec->unit) ||
                (err = ProUnitInitByExpression(part, wu, &unit)) != PRO_TK_NO_ERROR)
                FAIL(PRO_TK_BAD_INPUTS, "unknown unit '%s' for '%s'", spec->unit, spec->name);
            up = &unit;
        }
        ProStringToWstring(w, (char *)spec->name);
        if ((err = ProParameterWithUnitsCreate(&item, w, &pv, up, &p)) != PRO_TK_NO_ERROR)
            FAIL(err, "create parameter '%s' (names: letters, digits, _; must start with a letter)", spec->name);
        *created = 1;
    } else if (spec->has_value) {
        if ((err = ProParameterValueWithUnitsGet(&p, &cur, NULL)) != PRO_TK_NO_ERROR) FAIL(err, "read '%s'", spec->name);
        /* match numeric types of an existing parameter */
        if (cur.type == PRO_PARAM_DOUBLE && v.type == PRO_PARAM_INTEGER) { v.type = PRO_PARAM_DOUBLE; v.d = v.i; }
        else if (cur.type == PRO_PARAM_INTEGER && v.type == PRO_PARAM_DOUBLE) {
            if (v.d != (double)(int)v.d) FAIL(PRO_TK_BAD_INPUTS, "'%s' is an integer parameter, got %g", spec->name, v.d);
            v.type = PRO_PARAM_INTEGER; v.i = (int)v.d;
        }
        if ((int)cur.type != v.type && cur.type != PRO_PARAM_NOT_SET && cur.type != PRO_PARAM_VOID)
            FAIL(PRO_TK_INVALID_TYPE, "'%s' has type %s, value is %s (delete and recreate to change the type)",
                 spec->name, pv_type_name(cur.type), pv_type_name(v.type));
        if (!pv_to_pro(&v, &pv)) FAIL(PRO_TK_BAD_INPUTS, "value of '%s' too long (max %d chars)", spec->name, PRO_LINE_SIZE - 1);
        if ((err = ProParameterValueWithUnitsSet(&p, &pv, NULL)) != PRO_TK_NO_ERROR)
            FAIL(err, "set '%s' (restricted value list / range, or driven by a relation?)", spec->name);
    }

    if (spec->description) {
        wchar_t wd[512];
        utf8_2w(wd, 512, spec->description);
        if ((err = ProParameterDescriptionSet(&p, wd)) != PRO_TK_NO_ERROR) FAIL(err, "set description of '%s'", spec->name);
    }
    if (spec->designate == 1) {
        err = ProParameterDesignationAdd(&p);
        if (err != PRO_TK_NO_ERROR && err != PRO_TK_E_FOUND) FAIL(err, "designate '%s'", spec->name);
    } else if (spec->designate == 0) {
        ProBoolean d = PRO_B_FALSE;
        if (ProParameterDesignationVerify(&p, &d) == PRO_TK_NO_ERROR && d == PRO_B_TRUE &&
            (err = ProParameterDesignationRemove(&p)) != PRO_TK_NO_ERROR) FAIL(err, "undesignate '%s'", spec->name);
    }
    param_fill(&p, out);
    return PRO_TK_NO_ERROR;
}

ProError mo_param_delete(ProMdl part, const char *name)
{
    ProModelitem item;
    ProParameter p;
    ProError err;
    mo_last_error[0] = 0;
    err = param_init(part, name, &item, &p);
    if (err == PRO_TK_E_NOT_FOUND) FAIL(err, "parameter '%s' not found", name);
    if (err != PRO_TK_NO_ERROR) { if (!mo_last_error[0]) snprintf(mo_last_error, sizeof mo_last_error, "look up '%s'", name); return err; }
    if ((err = ProParameterDelete(&p)) != PRO_TK_NO_ERROR) FAIL(err, "delete '%s' (used in a relation, or a required parameter?)", name);
    return PRO_TK_NO_ERROR;
}

ProError mo_regenerate(ProMdl part)
{
    ProError err;
    mo_last_error[0] = 0;
    if ((err = ProSolidRegenerate((ProSolid)part, PRO_REGEN_NO_FLAGS)) != PRO_TK_NO_ERROR) FAIL(err, "regenerate");
    return PRO_TK_NO_ERROR;
}

/* ------------------------------------------------------------------------ */
/* Session                                                                  */
/* ------------------------------------------------------------------------ */

ProError mo_fit_view(ProMdl part)
{
    int win_id;
    ProError err;
    mo_last_error[0] = 0;
    if ((err = ProMdlWindowGet(part, &win_id)) != PRO_TK_NO_ERROR) FAIL(err, "part has no window");
    ProWindowActivate(win_id);
    ProViewReset(part, NULL);
    if ((err = ProWindowRefit(win_id)) != PRO_TK_NO_ERROR) FAIL(err, "refit");
    return PRO_TK_NO_ERROR;
}

ProError mo_config_get(const char *name, char *value, size_t cap)
{
    ProName wn;
    ProPath wv;
    char buf[PRO_PATH_SIZE * 2];
    ProError err;
    ProStringToWstring(wn, (char *)name);
    if ((err = ProConfigoptionGet(wn, wv)) != PRO_TK_NO_ERROR) FAIL(err, "config option '%s' not found", name);
    ProWstringToString(buf, wv);
    snprintf(value, cap, "%s", buf);
    return PRO_TK_NO_ERROR;
}

ProError mo_config_set(const char *name, const char *value)
{
    ProName wn;
    ProPath wv;
    ProError err;
    ProStringToWstring(wn, (char *)name);
    ProStringToWstring(wv, (char *)value);
    if ((err = ProConfigoptSet(wn, wv)) != PRO_TK_NO_ERROR) FAIL(err, "cannot set config option '%s'", name);
    return PRO_TK_NO_ERROR;
}

/* ------------------------------------------------------------------------ */
/* Geometry queries                                                         */
/* ------------------------------------------------------------------------ */

typedef struct { ProMdl part; mo_surface_cb cb; void *data; } srf_visit_ctx;

static void geomitem_feature(ProGeomitem *item, int *feat_id, char *feat_name)
{
    ProFeature f;
    ProName w;
    *feat_id = -1;
    if (ProGeomitemFeatureGet(item, &f) != PRO_TK_NO_ERROR) return;
    *feat_id = f.id;
    if (ProModelitemNameGet((ProModelitem *)&f, w) == PRO_TK_NO_ERROR) ProWstringToString(feat_name, w);
}

static void surface_fill(ProMdl part, ProSurface s, mo_surface_info *si)
{
    ProGeomitemdata *gd = NULL;
    ProGeomitem item;
    int j;

    memset(si, 0, sizeof *si);
    si->feat_id = -1;
    ProSurfaceIdGet(s, &si->id);
    ProSurfaceAreaEval(s, &si->area);
    if (ProSurfaceToGeomitem((ProSolid)part, s, &item) == PRO_TK_NO_ERROR)
        geomitem_feature(&item, &si->feat_id, si->feat_name);
    if (ProSurfaceDataGet(s, &gd) == PRO_TK_NO_ERROR && gd) {
        ProSurfacedata *sd = gd->data.p_surface_data;
        si->type = (int)sd->type;
        for (j = 0; j < 3; j++) { si->xyz_min[j] = sd->xyz_min[j]; si->xyz_max[j] = sd->xyz_max[j]; }
        switch (sd->type) {
        case PRO_SRF_PLANE:
            for (j = 0; j < 3; j++) { si->origin[j] = sd->srf_shape.plane.origin[j]; si->axis[j] = sd->srf_shape.plane.e3[j]; }
            break;
        case PRO_SRF_CYL:
            for (j = 0; j < 3; j++) { si->origin[j] = sd->srf_shape.cylinder.origin[j]; si->axis[j] = sd->srf_shape.cylinder.e3[j]; }
            si->radius = sd->srf_shape.cylinder.radius;
            break;
        case PRO_SRF_CONE:
            for (j = 0; j < 3; j++) { si->origin[j] = sd->srf_shape.cone.origin[j]; si->axis[j] = sd->srf_shape.cone.e3[j]; }
            si->alpha = sd->srf_shape.cone.alpha;
            break;
        case PRO_SRF_TORUS:
            for (j = 0; j < 3; j++) { si->origin[j] = sd->srf_shape.torus.origin[j]; si->axis[j] = sd->srf_shape.torus.e3[j]; }
            si->radius = sd->srf_shape.torus.radius1;
            si->alpha = sd->srf_shape.torus.radius2;
            break;
        default:
            break;
        }
        unit3(si->axis);
        ProGeomitemdataFree(&gd);
    }
}

static ProError surface_info_cb(ProSurface s, ProError status, ProAppData app)
{
    srf_visit_ctx *c = (srf_visit_ctx *)app;
    mo_surface_info si;
    surface_fill(c->part, s, &si);
    c->cb(&si, c->data);
    return PRO_TK_NO_ERROR;
}

ProError mo_visit_surfaces(ProMdl part, mo_surface_cb cb, void *data)
{
    srf_visit_ctx c;
    ProError err;
    mo_last_error[0] = 0;
    c.part = part; c.cb = cb; c.data = data;
    if ((err = ProSolidRegenerate((ProSolid)part, PRO_REGEN_NO_FLAGS)) != PRO_TK_NO_ERROR) FAIL(err, "regenerate");
    err = ProSolidSurfaceVisit((ProSolid)part, surface_info_cb, NULL, (ProAppData)&c);
    if (err != PRO_TK_NO_ERROR && err != PRO_TK_E_NOT_FOUND) FAIL(err, "visit surfaces");
    return PRO_TK_NO_ERROR;
}

static void edge_fill(ProGeomitem *item, mo_sel_info *si)
{
    ProEdge edge;
    ProGeomitemdata *gd = NULL;
    int j;
    if (ProGeomitemToEdge(item, &edge) == PRO_TK_NO_ERROR) ProEdgeLengthEval(edge, &si->length);
    if (ProGeomitemdataGet(item, &gd) != PRO_TK_NO_ERROR || !gd) return;
    if (gd->obj_type == PRO_EDGE && gd->data.p_curve_data) {
        ProCurvedata *cd = gd->data.p_curve_data;
        si->curve_type = cd->arc.type;          /* every union member starts with its type */
        if (cd->arc.type == PRO_ENT_ARC) {
            si->radius = cd->arc.radius;
            si->arc_angle = fabs(cd->arc.end_angle - cd->arc.start_angle) * 180.0 / M_PI;
            for (j = 0; j < 3; j++) si->center[j] = cd->arc.origin[j];
        }
    }
    ProGeomitemdataFree(&gd);
}

ProError mo_visit_selection(mo_sel_cb cb, void *data)
{
    ProSelection *sels = NULL;
    ProError err;
    int i, n = 0;

    mo_last_error[0] = 0;
    err = ProSelbufferSelectionsGet(&sels);
    if (err == PRO_TK_E_NOT_FOUND || (err == PRO_TK_NO_ERROR && (ProArraySizeGet(sels, &n), n == 0))) {
        if (sels) ProSelectionarrayFree(sels);
        FAIL(PRO_TK_E_NOT_FOUND, "nothing is selected in Creo");
    }
    if (err != PRO_TK_NO_ERROR) FAIL(err, "selection buffer");

    for (i = 0; i < n; i++) {
        ProModelitem mi;
        mo_sel_info si;
        ProName w;
        ProMdlName mw;
        memset(&si, 0, sizeof si);
        si.feat_id = -1;
        if (ProSelectionModelitemGet(sels[i], &mi) != PRO_TK_NO_ERROR) continue;
        si.type = (int)mi.type;
        si.id = mi.id;
        if (ProMdlMdlnameGet(mi.owner, mw) == PRO_TK_NO_ERROR) {
            mw[sizeof si.model - 1] = 0;        /* model[] is 80 chars, names can be longer */
            ProWstringToString(si.model, mw);
        }
        switch (mi.type) {
        case PRO_SURFACE: {
            ProSurface s;
            if (ProGeomitemToSurface((ProGeomitem *)&mi, &s) == PRO_TK_NO_ERROR) surface_fill(mi.owner, s, &si.srf);
            si.feat_id = si.srf.feat_id;
            memcpy(si.feat_name, si.srf.feat_name, sizeof si.feat_name);
            break;
        }
        case PRO_EDGE:
            geomitem_feature((ProGeomitem *)&mi, &si.feat_id, si.feat_name);
            edge_fill((ProGeomitem *)&mi, &si);
            break;
        case PRO_FEATURE:
            si.feat_id = mi.id;
            if (ProModelitemNameGet(&mi, w) == PRO_TK_NO_ERROR) ProWstringToString(si.feat_name, w);
            break;
        case PRO_DIMENSION:
        case PRO_REF_DIMENSION:
            dim_fill((ProDimension *)&mi, -1, &si.dim);
            mo_annotation_info(&mi, &si.annot);
            si.has_annot = 1;
            break;
        case PRO_GTOL:
        case PRO_NOTE:
        case PRO_SET_DATUM_TAG:
        case PRO_SURF_FIN:
        case PRO_SYMBOL_INSTANCE:
            mo_annotation_info(&mi, &si.annot);
            si.has_annot = 1;
            break;
        default:
            if (ProModelitemNameGet(&mi, w) == PRO_TK_NO_ERROR) ProWstringToString(si.feat_name, w);
            break;
        }
        cb(&si, data);
    }
    ProSelectionarrayFree(sels);
    return PRO_TK_NO_ERROR;
}

/* ------------------------------------------------------------------------ */
/* Annotations (PMI)                                                        */
/* ------------------------------------------------------------------------ */

/* Wide string -> char buffer of size cap, truncated (UTF-8 can take 3 bytes per char). */
static void wcopy(char *dst, size_t cap, const wchar_t *src)
{
    wchar_t tmp[512];
    size_t n = (cap - 1) / 3;
    dst[0] = 0;
    if (!src) return;
    if (n > 511) n = 511;
    wcsncpy(tmp, src, n);
    tmp[n] = 0;
    ProWstringToString(dst, tmp);
}

static void item_name(ProModelitem *mi, char *dst, size_t cap)
{
    ProName w;
    dst[0] = 0;
    if (ProModelitemNameGet(mi, w) == PRO_TK_NO_ERROR) wcopy(dst, cap, w);
}

/* Fills a->refs from a reference array (and frees it). */
static void refs_fill(ProAnnotationReference *refs, mo_annot_info *a)
{
    int i, n = 0;
    if (!refs) return;
    ProArraySizeGet(refs, &n);
    for (i = 0; i < n && a->n_refs < MO_ANNOT_MAX_REFS; i++) {
        ProType t; int id; ProMdl owner; ProModelitem mi;
        ProReference r = refs[i].object.reference;
        if (refs[i].type != PRO_ANNOT_REF_SINGLE) continue;
        if (ProReferenceTypeGet(r, &t) != PRO_TK_NO_ERROR || ProReferenceIdGet(r, &id) != PRO_TK_NO_ERROR) continue;
        a->refs[a->n_refs].type = (int)t;
        a->refs[a->n_refs].id = id;
        a->refs[a->n_refs].feat_id = -1;
        if (ProReferenceOwnerGet(r, &owner) == PRO_TK_NO_ERROR &&
            ProModelitemInit(owner, id, t, &mi) == PRO_TK_NO_ERROR) {
            if (t == PRO_FEATURE) {
                a->refs[a->n_refs].feat_id = id;
                item_name(&mi, a->refs[a->n_refs].feat_name, sizeof a->refs[0].feat_name);
            } else {
                ProFeature f;
                if (ProGeomitemFeatureGet((ProGeomitem *)&mi, &f) == PRO_TK_NO_ERROR) {
                    a->refs[a->n_refs].feat_id = f.id;
                    item_name((ProModelitem *)&f, a->refs[a->n_refs].feat_name, sizeof a->refs[0].feat_name);
                }
            }
        }
        a->n_refs++;
    }
    ProAnnotationreferencearrayFree(refs);
}

/* Type, name, designation and type-specific content of one annotation. */
static void annot_fill(ProAnnotation *an, mo_annot_info *a)
{
    ProDesignateType des;
    ProError err;

    a->type = (int)an->type;
    a->id = an->id;
    item_name((ProModelitem *)an, a->name, sizeof a->name);
    err = ProAnnotationDesignateGet(an, &des);
    if (err == PRO_TK_NO_ERROR) a->designate = (int)des;
    else if (err == PRO_TK_E_NOT_FOUND) a->designate = PRO_DESIGNATE_NONE;   /* not in an annotation element */

    switch (an->type) {
    case PRO_DIMENSION:
    case PRO_REF_DIMENSION: {
        mo_dim_info d;
        ProDimToleranceType tt;
        dim_fill((ProDimension *)an, a->feat_id, &d);
        memcpy(a->symbol, d.symbol, sizeof a->symbol);
        a->value = d.value;
        a->nominal = d.value;
        ProDimensionNomvalueGet((ProDimension *)an, &a->nominal);
        if (ProDimensionToltypeGet((ProDimension *)an, &tt) == PRO_TK_NO_ERROR) {
            a->tol_type = (int)tt;
            ProDimensionToleranceGet((ProDimension *)an, &a->tol_upper, &a->tol_lower);
        }
        break;
    }
    case PRO_GTOL: {
        ProGtolType gt;
        wchar_t *w = NULL, *p = NULL, *s = NULL, *t = NULL;
        if (ProGtolTypeGet((ProGtol *)an, &gt) == PRO_TK_NO_ERROR) a->gtol_type = (int)gt;
        if (ProGtolValueStringGet((ProGtol *)an, &w) == PRO_TK_NO_ERROR && w) {
            wcopy(a->gtol_value, sizeof a->gtol_value, w);
            ProWstringFree(w);
        }
        if (ProGtolDatumReferencesGet((ProGtol *)an, &p, &s, &t) == PRO_TK_NO_ERROR) {
            if (p) { wcopy(a->datums[0], sizeof a->datums[0], p); ProWstringFree(p); }
            if (s) { wcopy(a->datums[1], sizeof a->datums[1], s); ProWstringFree(s); }
            if (t) { wcopy(a->datums[2], sizeof a->datums[2], t); ProWstringFree(t); }
        }
        if (!a->name[0] && ProGtolNameGet((ProGtol *)an, &w) == PRO_TK_NO_ERROR && w) {
            wcopy(a->name, sizeof a->name, w);
            ProWstringFree(w);
        }
        break;
    }
    case PRO_NOTE: {
        wchar_t **lines = NULL;
        int i, n = 0;
        if (ProNoteTextGet((ProNote *)an, PRODISPMODE_NUMERIC, &lines) == PRO_TK_NO_ERROR && lines) {
            ProArraySizeGet(lines, &n);
            for (i = 0; i < n; i++) {
                size_t len = strlen(a->text);
                if (len + 2 >= sizeof a->text) break;
                if (i) a->text[len++] = '\n';
                wcopy(a->text + len, sizeof a->text - len, lines[i]);
            }
            ProWstringproarrayFree(lines);
        }
        break;
    }
    default:
        break;
    }
}

void mo_annotation_info(ProModelitem *item, mo_annot_info *a)
{
    ProAnnotationReference *refs = NULL;
    memset(a, 0, sizeof *a);
    a->elem_id = -1;
    a->feat_id = -1;
    a->designate = -1;
    annot_fill((ProAnnotation *)item, a);
    if (item->type == PRO_GTOL && ProGtolReferencesGet((ProGtol *)item, &refs) == PRO_TK_NO_ERROR) refs_fill(refs, a);
}

/* Annotations already reported through an annotation element (type, id). */
typedef struct { mo_annot_cb cb; void *data; int *seen; int n_seen, cap_seen; } annot_ctx;

static void mark_seen(annot_ctx *c, int type, int id)
{
    if (c->n_seen + 2 > c->cap_seen) {
        int *grown = (int *)realloc(c->seen, sizeof(int) * (size_t)(c->cap_seen = c->cap_seen * 2 + 64));
        if (!grown) return;
        c->seen = grown;
    }
    c->seen[c->n_seen++] = type;
    c->seen[c->n_seen++] = id;
}

static int was_seen(const annot_ctx *c, int type, int id)
{
    int i;
    for (i = 0; i + 1 < c->n_seen; i += 2) if (c->seen[i] == type && c->seen[i + 1] == id) return 1;
    return 0;
}

static ProError annot_visit_cb(ProAnnotationElem *el, ProError status, ProAppData app)
{
    annot_ctx *c = (annot_ctx *)app;
    mo_annot_info a;
    ProAnnotation an;
    ProFeature f;
    ProAnnotationReference *refs = NULL;

    memset(&a, 0, sizeof a);
    a.elem_id = el->id;
    a.feat_id = -1;
    a.designate = -1;
    if (ProAnnotationelemFeatureGet(el, &f) == PRO_TK_NO_ERROR) {
        a.feat_id = f.id;
        item_name((ProModelitem *)&f, a.feat_name, sizeof a.feat_name);
    }
    if (ProAnnotationelemAnnotationGet(el, &an) != PRO_TK_NO_ERROR) {
        ProAnnotationType t;
        if (ProAnnotationelemTypeGet(el, &t) == PRO_TK_NO_ERROR) a.type = (int)t;
        c->cb(&a, c->data);
        return PRO_TK_NO_ERROR;
    }
    annot_fill(&an, &a);
    mark_seen(c, an.type, an.id);
    if (ProAnnotationelemReferencesCollect(el, PRO_ANNOTATION_REF_ALL, PRO_ANNOT_REF_FROM_ALL, &refs) == PRO_TK_NO_ERROR)
        refs_fill(refs, &a);
    c->cb(&a, c->data);
    return PRO_TK_NO_ERROR;
}

/* Gtols / notes that live outside annotation elements (legacy, or created without one). */
static ProError loose_annot_cb(ProModelitem *item, ProError status, ProAppData app)
{
    annot_ctx *c = (annot_ctx *)app;
    mo_annot_info a;
    if (was_seen(c, item->type, item->id)) return PRO_TK_NO_ERROR;
    mo_annotation_info(item, &a);
    c->cb(&a, c->data);
    return PRO_TK_NO_ERROR;
}

ProError mo_visit_annotations(ProMdl part, mo_annot_cb cb, void *data)
{
    annot_ctx c;
    ProError err;
    mo_last_error[0] = 0;
    memset(&c, 0, sizeof c);
    c.cb = cb; c.data = data;
    err = ProSolidAnnotationelemsVisit((ProSolid)part, annot_visit_cb, NULL, (ProAppData)&c);
    if (err != PRO_TK_NO_ERROR && err != PRO_TK_E_NOT_FOUND) {
        free(c.seen);
        if (err == PRO_TK_NO_LICENSE) FAIL(err, "annotations need the 'TOOLKIT for 3D Drawings' license");
        FAIL(err, "visit annotations");
    }
    ProMdlGtolVisit(part, (ProGtolVisitAction)loose_annot_cb, NULL, (ProAppData)&c);
    ProMdlNoteVisit(part, (ProMdlNoteVisitAction)loose_annot_cb, NULL, (ProAppData)&c);
    free(c.seen);
    return PRO_TK_NO_ERROR;
}

ProError mo_snapshot(ProMdl part, const char *view, const char *path, double w_in, double h_in, int dpi)
{
    int win_id;
    ProPath wpath;
    ProError err;
    ProDotsPerInch d = dpi >= 600 ? PRORASTERDPI_600 : dpi >= 500 ? PRORASTERDPI_500 : dpi >= 400 ? PRORASTERDPI_400 :
                       dpi >= 300 ? PRORASTERDPI_300 : dpi >= 200 ? PRORASTERDPI_200 : PRORASTERDPI_100;
    mo_last_error[0] = 0;
    if ((err = ProMdlWindowGet(part, &win_id)) != PRO_TK_NO_ERROR) FAIL(err, "part has no window");
    ProWindowActivate(win_id);
    if (view && *view) {
        ProLine wv;
        ProView v;
        ProStringToWstring(wv, (char *)view);
        if ((err = ProViewRetrieve(part, wv, &v)) != PRO_TK_NO_ERROR) FAIL(err, "no saved view '%s'", view);
    } else {
        ProViewReset(part, NULL);
    }
    ProWindowRefit(win_id);
    ProWindowRepaint(win_id);
    ProStringToWstring(wpath, (char *)path);
    if ((err = ProRasterFileWrite(win_id, PRORASTERDEPTH_24, w_in, h_in, d, PRORASTERTYPE_JPEG, wpath)) != PRO_TK_NO_ERROR)
        FAIL(err, "raster export to %s", path);
    return PRO_TK_NO_ERROR;
}
