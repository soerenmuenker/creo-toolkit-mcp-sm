/*
 * model_ops: Creo modeling operations used by creo-bridge.
 * Feature creation follows PTC's pt_userguide/ptu_featcreat samples, but
 * takes references by datum name instead of interactive ProSelect picks.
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
#include "ProStdSection.h"
#include "ProSection.h"
#include "ProWindows.h"
#include "ProUtil.h"
#include "ProArray.h"

#include "model_ops.h"

char mo_last_error[512] = "";

#define FAIL(err, ...) \
    do { snprintf(mo_last_error, sizeof mo_last_error, __VA_ARGS__); return (err); } while (0)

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

/* ------------------------------------------------------------------------ */
/* Datum plane lookup by name (FRONT / TOP / RIGHT from the template)       */
/* ------------------------------------------------------------------------ */

static ProError first_surface_cb(ProGeomitem *item, ProError status, ProAppData data)
{
    *(ProGeomitem *)data = *item;
    return PRO_TK_E_FOUND;   /* stop after first */
}

static ProError datum_plane_select(ProMdl model, const char *name, ProSelection *sel)
{
    ProName wname; ProModelitem item; ProModelitem feat; ProError err;
    ProStringToWstring(wname, (char *)name);

    err = ProModelitemByNameInit(model, PRO_SURFACE, wname, &item);
    if (err != PRO_TK_NO_ERROR) {
        /* Fallback: find the datum feature, take its plane geometry. */
        err = ProModelitemByNameInit(model, PRO_FEATURE, wname, &feat);
        if (err != PRO_TK_NO_ERROR) FAIL(err, "datum plane %s not found", name);
        item.type = PRO_TYPE_UNUSED;
        ProFeatureGeomitemVisit((ProFeature *)&feat, PRO_SURFACE,
                                first_surface_cb, NULL, (ProAppData)&item);
        if (item.type == PRO_TYPE_UNUSED) FAIL(PRO_TK_E_NOT_FOUND, "datum %s has no plane", name);
    }
    return ProSelectionAlloc(NULL, &item, sel);
}

/* ------------------------------------------------------------------------ */
/* Part creation                                                            */
/* ------------------------------------------------------------------------ */

static int model_exists(const char *name)
{
    ProMdlName w; ProMdl m;
    ProStringToWstring(w, (char *)name);
    return ProMdlnameInit(w, PRO_MDLFILE_PART, &m) == PRO_TK_NO_ERROR;
}

ProError mo_create_part(const char *name_hint, const char *template_path,
                        ProMdl *part, char *actual_name)
{
    char tpath[1024], name[80];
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

    /* Unique model name: NAME, NAME_2, NAME_3, ... (Creo names are max 31 chars here) */
    snprintf(name, sizeof name, "%.31s", (name_hint && *name_hint) ? name_hint : "BRIDGE_PART");
    for (n = 2; model_exists(name) && n < 1000; n++)
        snprintf(name, sizeof name, "%.26s_%d", (name_hint && *name_hint) ? name_hint : "BRIDGE_PART", n);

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

/* ------------------------------------------------------------------------ */
/* Section: centred rectangle w x h at the intersection of the projected    */
/* reference planes, then autodimension + solve.                            */
/* ------------------------------------------------------------------------ */

static ProError line_of_entity(ProSection sec, int id, double p[2], double q[2])
{
    Pro2dEntdef *ent; ProError err;
    if ((err = ProSectionEntityGet(sec, id, &ent)) != PRO_TK_NO_ERROR) return err;
    if (ent->type != PRO_2D_LINE && ent->type != PRO_2D_CENTER_LINE) return PRO_TK_INVALID_TYPE;
    p[0] = ((Pro2dLinedef *)ent)->end1[0]; p[1] = ((Pro2dLinedef *)ent)->end1[1];
    q[0] = ((Pro2dLinedef *)ent)->end2[0]; q[1] = ((Pro2dLinedef *)ent)->end2[1];
    return PRO_TK_NO_ERROR;
}

static int intersect(const double a1[2], const double a2[2],
                     const double b1[2], const double b2[2], double out[2])
{
    double d1x = a2[0] - a1[0], d1y = a2[1] - a1[1];
    double d2x = b2[0] - b1[0], d2y = b2[1] - b1[1];
    double den = d1x * d2y - d1y * d2x, t;
    if (fabs(den) < 1e-12) return 0;
    t = ((b1[0] - a1[0]) * d2y - (b1[1] - a1[1]) * d2x) / den;
    out[0] = a1[0] + t * d1x;
    out[1] = a1[1] + t * d1y;
    return 1;
}

/* Runs one section operation with its own error list; records the first message on failure. */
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

static ProError build_rect_section(ProSection sec, ProSelection ref_a, ProSelection ref_b,
                                   double w, double h)
{
    int ida, idb, id, i;
    double a1[2], a2[2], b1[2], b2[2], o[2], x[4], y[4];
    Pro2dLinedef line;
    ProError err;

    if ((err = ProSectionEntityFromProjection(sec, ref_a, &ida)) != PRO_TK_NO_ERROR) FAIL(err, "project ref A");
    if ((err = ProSectionEntityFromProjection(sec, ref_b, &idb)) != PRO_TK_NO_ERROR) FAIL(err, "project ref B");
    if ((err = line_of_entity(sec, ida, a1, a2)) != PRO_TK_NO_ERROR) FAIL(err, "ref A is not a line");
    if ((err = line_of_entity(sec, idb, b1, b2)) != PRO_TK_NO_ERROR) FAIL(err, "ref B is not a line");
    if (!intersect(a1, a2, b1, b2, o)) FAIL(PRO_TK_GENERAL_ERROR, "sketch references are parallel");

    x[0] = o[0] - w / 2; y[0] = o[1] - h / 2;
    x[1] = o[0] + w / 2; y[1] = o[1] - h / 2;
    x[2] = o[0] + w / 2; y[2] = o[1] + h / 2;
    x[3] = o[0] - w / 2; y[3] = o[1] + h / 2;

    for (i = 0; i < 4; i++) {
        int j = (i + 1) % 4;
        line.type = PRO_2D_LINE;
        line.end1[0] = x[i]; line.end1[1] = y[i];
        line.end2[0] = x[j]; line.end2[1] = y[j];
        if ((err = ProSectionEntityAdd(sec, (Pro2dEntdef *)&line, &id)) != PRO_TK_NO_ERROR)
            FAIL(err, "add sketch line %d", i);
    }

    /* Same sequence as PTC's UtilSect.c: autodim, fresh error list, regenerate (no solve). */
    if ((err = sec_step(sec, ProSectionAutodim, "autodim")) != PRO_TK_NO_ERROR) return err;
    return sec_step(sec, ProSectionRegenerate, "regenerate");
}

/* ------------------------------------------------------------------------ */
/* Extrude                                                                  */
/* ------------------------------------------------------------------------ */

ProError mo_extrude_block(ProMdl model, double w, double h, double depth, int *feat_id)
{
    ProElement tree = NULL, depth_e, from_e, to_e, std_sec, setup, sk_elem, created = NULL, e;
    ProSelection front = NULL, right = NULL, top = NULL, model_sel = NULL;
    ProModelitem mdl_item;
    ProFeatureCreateOptions *opts = NULL;
    ProErrorlist errors;
    ProAsmcomppath comp_path;
    ProSection section;
    ProFeature feat;
    ProError err;

    mo_last_error[0] = 0;
    if ((err = datum_plane_select(model, "FRONT", &front)) != PRO_TK_NO_ERROR) goto done;
    if ((err = datum_plane_select(model, "RIGHT", &right)) != PRO_TK_NO_ERROR) goto done;
    if ((err = datum_plane_select(model, "TOP",   &top))   != PRO_TK_NO_ERROR) goto done;

    /* Element tree, same structure as PTC's UgSktExtrusionProtrusion.c */
    ProElementAlloc(PRO_E_FEATURE_TREE, &tree);
    add_int(tree, PRO_E_FEATURE_FORM, PRO_EXTRUDE);
    add_int(tree, PRO_E_EXT_SURF_CUT_SOLID_TYPE, PRO_EXT_FEAT_TYPE_SOLID);
    add_int(tree, PRO_E_REMOVE_MATERIAL, PRO_EXT_MATERIAL_ADD);
    add_int(tree, PRO_E_FEAT_FORM_IS_THIN, PRO_EXT_FEAT_FORM_NO_THIN);

    add_compound(tree, PRO_E_STD_EXT_DEPTH, &depth_e);
    add_compound(depth_e, PRO_E_EXT_DEPTH_FROM, &from_e);
    add_int(from_e, PRO_E_EXT_DEPTH_FROM_TYPE, PRO_EXT_DEPTH_FROM_BLIND);
    add_double(from_e, PRO_E_EXT_DEPTH_FROM_VALUE, depth);
    add_compound(depth_e, PRO_E_EXT_DEPTH_TO, &to_e);
    add_int(to_e, PRO_E_EXT_DEPTH_TO_TYPE, PRO_EXT_DEPTH_SYMMETRIC);

    add_compound(tree, PRO_E_STD_SECTION, &std_sec);
    add_compound(std_sec, PRO_E_STD_SEC_SETUP_PLANE, &setup);
    add_ref(setup, PRO_E_STD_SEC_PLANE, front);
    add_int(setup, PRO_E_STD_SEC_PLANE_VIEW_DIR, PRO_SEC_VIEW_DIR_SIDE_ONE);
    add_int(setup, PRO_E_STD_SEC_PLANE_ORIENT_DIR, PRO_SEC_ORIENT_DIR_RIGHT);
    add_ref(setup, PRO_E_STD_SEC_PLANE_ORIENT_REF, right);

    /* Create incomplete feature so Creo initialises the sketch */
    ProMdlToModelitem(model, &mdl_item);
    ProSelectionAlloc(NULL, &mdl_item, &model_sel);
    ProArrayAlloc(1, sizeof(ProFeatureCreateOptions), 1, (ProArray *)&opts);
    opts[0] = PRO_FEAT_CR_INCOMPLETE_FEAT;
    err = ProFeatureWithoptionsCreate(model_sel, tree, opts, PRO_REGEN_NO_FLAGS, &feat, &errors);
    if (err != PRO_TK_NO_ERROR) { snprintf(mo_last_error, sizeof mo_last_error, "create incomplete extrude"); goto done; }

    if ((err = ProFeatureElemtreeExtract(&feat, NULL, PRO_FEAT_EXTRACT_NO_OPTS, &created)) != PRO_TK_NO_ERROR) goto done;
    if ((err = elem_get(created, PRO_E_STD_SECTION, PRO_E_SKETCHER, &sk_elem)) != PRO_TK_NO_ERROR) goto done;
    if ((err = ProElementSpecialvalueGet(sk_elem, NULL, (void **)&section)) != PRO_TK_NO_ERROR) goto done;

    if ((err = build_rect_section(section, right, top, w, h)) != PRO_TK_NO_ERROR) goto done;

    /* Material side + direction (only valid once the section exists) */
    if (elem_get(created, PRO_E_STD_MATRLSIDE, 0, &e) == PRO_TK_NO_ERROR)
        ProElementIntegerSet(e, PRO_EXT_MATERIAL_SIDE_ONE);
    if (elem_get(created, PRO_E_STD_DIRECTION, 0, &e) == PRO_TK_NO_ERROR)
        ProElementIntegerSet(e, PRO_EXT_CR_IN_SIDE_TWO);

    /* Redefine to complete the feature */
    ProSelectionAsmcomppathGet(model_sel, &comp_path);
    opts[0] = PRO_FEAT_CR_DEFINE_MISS_ELEMS;
    err = ProFeatureWithoptionsRedefine(&comp_path, &feat, created, opts, PRO_REGEN_NO_FLAGS, &errors);
    if (err != PRO_TK_NO_ERROR) snprintf(mo_last_error, sizeof mo_last_error, "complete extrude (redefine)");
    else if (feat_id) *feat_id = feat.id;

done:
    if (created) ProFeatureElemtreeFree(&feat, created);
    if (tree) ProElementFree(&tree);
    if (opts) ProArrayFree((ProArray *)&opts);
    if (model_sel) ProSelectionFree(&model_sel);
    if (front) ProSelectionFree(&front);
    if (right) ProSelectionFree(&right);
    if (top) ProSelectionFree(&top);
    return err;
}

/* ------------------------------------------------------------------------ */
/* Measurement                                                              */
/* ------------------------------------------------------------------------ */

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
    /* Plain ProSolidMassPropertyGet fails with GENERAL_ERROR when the part has no
     * material density (e.g. fresh mmns template). Volume doesn't depend on density,
     * so supply 1.0 only if missing; the part's own mass settings are not changed. */
    err = ProSolidMassPropertyWithDensityGet((ProSolid)part, NULL, PRO_MP_DENS_USE_IF_MISSING, 1.0, &mp);
    if (err != PRO_TK_NO_ERROR) FAIL(err, "mass properties");
    *volume = mp.volume;
    return PRO_TK_NO_ERROR;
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
    snprintf(out, cap, "%s%s", (st >= 0 && st <= 6) ? names[st] : "INVALID",
             incomplete ? ",INCOMPLETE" : "");
}
