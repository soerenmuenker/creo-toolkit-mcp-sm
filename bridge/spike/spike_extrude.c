/*
 * Phase 0 spike for creo-bridge.
 *
 * Proves that an external (asynchronous) Pro/TOOLKIT program can:
 *   1. connect to an already running Creo Parametric 13 session,
 *   2. create a new part from the standard mmns template,
 *   3. add a sketched extrude (100 x 60 rectangle, 40 deep, symmetric)
 *      without any user picks, using the default datum planes,
 *   4. read back volume and bounding box,
 * and measures how long each step takes.
 *
 * Usage:  spike_extrude.exe [PART_NAME] [TEMPLATE_PATH]
 *   PART_NAME      default SPIKE_BLOCK (must not exist in session)
 *   TEMPLATE_PATH  default %CREO_COMMON_FILES%\templates\mmns_part_solid_abs.prt
 *
 * Needs: PRO_COMM_MSG_EXE set (scripts/set_creo_env.ps1), Creo running.
 * Modeled on PTC samples pt_simple_async and pt_userguide/ptu_featcreat.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>

#include "ProToolkit.h"
#include "ProCore.h"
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

/* ------------------------------------------------------------------------ */
/* Error handling + timing helpers                                          */
/* ------------------------------------------------------------------------ */

static const char *err_name(ProError e)
{
    switch (e) {
    case PRO_TK_NO_ERROR:        return "PRO_TK_NO_ERROR";
    case PRO_TK_GENERAL_ERROR:   return "PRO_TK_GENERAL_ERROR";
    case PRO_TK_BAD_INPUTS:      return "PRO_TK_BAD_INPUTS";
    case PRO_TK_E_NOT_FOUND:     return "PRO_TK_E_NOT_FOUND";
    case PRO_TK_E_FOUND:         return "PRO_TK_E_FOUND";
    case PRO_TK_NOT_EXIST:       return "PRO_TK_NOT_EXIST (no Creo session found)";
    case PRO_TK_CANT_MODIFY:     return "PRO_TK_CANT_MODIFY (PRO_COMM_MSG_EXE not set?)";
    case PRO_TK_COMM_ERROR:      return "PRO_TK_COMM_ERROR";
    case PRO_TK_E_BUSY:          return "PRO_TK_E_BUSY";
    case PRO_TK_NO_LICENSE:      return "PRO_TK_NO_LICENSE";
    case PRO_TK_NO_PERMISSION:   return "PRO_TK_NO_PERMISSION";
    case PRO_TK_INVALID_TYPE:    return "PRO_TK_INVALID_TYPE";
    case PRO_TK_CANT_OPEN:       return "PRO_TK_CANT_OPEN";
    case PRO_TK_UNSUPPORTED:     return "PRO_TK_UNSUPPORTED";
    default:                     return "see ProToolkitErrors.h";
    }
}

#define CHECK(call)                                                          \
    do {                                                                     \
        ProError _e = (call);                                                \
        if (_e != PRO_TK_NO_ERROR) {                                         \
            fprintf(stderr, "FAILED: %s\n  -> %d %s\n", #call, (int)_e,      \
                    err_name(_e));                                           \
            goto fail;                                                       \
        }                                                                    \
    } while (0)

static clock_t t_step;
static void step_begin(const char *what) { printf("... %s\n", what); t_step = clock(); }
static double step_end(void)
{
    double ms = (double)(clock() - t_step) * 1000.0 / CLOCKS_PER_SEC;
    printf("    done in %.0f ms\n", ms);
    return ms;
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
        if (err != PRO_TK_NO_ERROR) return err;
        item.type = PRO_TYPE_UNUSED;
        ProFeatureGeomitemVisit((ProFeature *)&feat, PRO_SURFACE,
                                first_surface_cb, NULL, (ProAppData)&item);
        if (item.type == PRO_TYPE_UNUSED) return PRO_TK_E_NOT_FOUND;
    }
    return ProSelectionAlloc(NULL, &item, sel);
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

static ProError build_rect_section(ProSection sec, ProSelection ref_a, ProSelection ref_b,
                                   double w, double h)
{
    int ida, idb, id, i;
    double a1[2], a2[2], b1[2], b2[2], o[2];
    double x[4], y[4];
    Pro2dLinedef line;
    ProWSecerror errs;
    ProError err;

    if ((err = ProSectionEntityFromProjection(sec, ref_a, &ida)) != PRO_TK_NO_ERROR) return err;
    if ((err = ProSectionEntityFromProjection(sec, ref_b, &idb)) != PRO_TK_NO_ERROR) return err;
    if ((err = line_of_entity(sec, ida, a1, a2)) != PRO_TK_NO_ERROR) return err;
    if ((err = line_of_entity(sec, idb, b1, b2)) != PRO_TK_NO_ERROR) return err;
    if (!intersect(a1, a2, b1, b2, o)) return PRO_TK_GENERAL_ERROR;
    printf("    model origin in sketch coords: (%.3f, %.3f)\n", o[0], o[1]);

    x[0] = o[0] - w / 2; y[0] = o[1] - h / 2;
    x[1] = o[0] + w / 2; y[1] = o[1] - h / 2;
    x[2] = o[0] + w / 2; y[2] = o[1] + h / 2;
    x[3] = o[0] - w / 2; y[3] = o[1] + h / 2;

    for (i = 0; i < 4; i++) {
        int j = (i + 1) % 4;
        line.type = PRO_2D_LINE;
        line.end1[0] = x[i]; line.end1[1] = y[i];
        line.end2[0] = x[j]; line.end2[1] = y[j];
        if ((err = ProSectionEntityAdd(sec, (Pro2dEntdef *)&line, &id)) != PRO_TK_NO_ERROR) return err;
    }

    ProSecerrorAlloc(&errs);
    err = ProSectionAutodim(sec, &errs);
    if (err == PRO_TK_NO_ERROR) err = ProSectionSolve(sec, &errs);
    if (err == PRO_TK_NO_ERROR) err = ProSectionRegenerate(sec, &errs);
    if (err != PRO_TK_NO_ERROR) {
        int n = 0, k;
        ProSecerrorCount(&errs, &n);
        for (k = 0; k < n; k++) {
            ProMsg wmsg; char msg[512];
            ProSecerrorMsgGet(errs, k, wmsg);
            ProWstringToString(msg, wmsg);
            fprintf(stderr, "    section error: %s\n", msg);
        }
    }
    ProSecerrorFree(&errs);
    return err;
}

/* ------------------------------------------------------------------------ */
/* Extrude: sketch on FRONT, oriented by RIGHT, symmetric depth.            */
/* ------------------------------------------------------------------------ */

static ProError create_extrude(ProMdl model, double w, double h, double depth, ProFeature *feat)
{
    ProElement tree = NULL, depth_e, from_e, to_e, std_sec, setup, sk_elem, created = NULL, e;
    ProSelection front = NULL, right = NULL, top = NULL, model_sel = NULL;
    ProModelitem mdl_item;
    ProFeatureCreateOptions *opts = NULL;
    ProErrorlist errors;
    ProAsmcomppath comp_path;
    ProSection section;
    ProError err;

    if ((err = datum_plane_select(model, "FRONT", &front)) != PRO_TK_NO_ERROR) { fprintf(stderr, "    datum FRONT not found\n"); return err; }
    if ((err = datum_plane_select(model, "RIGHT", &right)) != PRO_TK_NO_ERROR) { fprintf(stderr, "    datum RIGHT not found\n"); return err; }
    if ((err = datum_plane_select(model, "TOP",   &top))   != PRO_TK_NO_ERROR) { fprintf(stderr, "    datum TOP not found\n");   return err; }

    /* --- element tree (same structure as PTC's UgSktExtrusionProtrusion.c) */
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

    /* --- create incomplete feature, so Creo initialises the sketch */
    ProMdlToModelitem(model, &mdl_item);
    ProSelectionAlloc(NULL, &mdl_item, &model_sel);
    ProArrayAlloc(1, sizeof(ProFeatureCreateOptions), 1, (ProArray *)&opts);
    opts[0] = PRO_FEAT_CR_INCOMPLETE_FEAT;
    err = ProFeatureWithoptionsCreate(model_sel, tree, opts, PRO_REGEN_NO_FLAGS, feat, &errors);
    if (err != PRO_TK_NO_ERROR) { fprintf(stderr, "    incomplete create failed (%d)\n", err); goto done; }

    if ((err = ProFeatureElemtreeExtract(feat, NULL, PRO_FEAT_EXTRACT_NO_OPTS, &created)) != PRO_TK_NO_ERROR) goto done;
    if ((err = elem_get(created, PRO_E_STD_SECTION, PRO_E_SKETCHER, &sk_elem)) != PRO_TK_NO_ERROR) goto done;
    if ((err = ProElementSpecialvalueGet(sk_elem, NULL, (void **)&section)) != PRO_TK_NO_ERROR) goto done;

    /* --- sketch */
    if ((err = build_rect_section(section, right, top, w, h)) != PRO_TK_NO_ERROR) {
        fprintf(stderr, "    sketch failed (%d)\n", err); goto done;
    }

    /* --- material side + direction (only valid once the section exists) */
    if (elem_get(created, PRO_E_STD_MATRLSIDE, 0, &e) == PRO_TK_NO_ERROR)
        ProElementIntegerSet(e, PRO_EXT_MATERIAL_SIDE_ONE);
    if (elem_get(created, PRO_E_STD_DIRECTION, 0, &e) == PRO_TK_NO_ERROR)
        ProElementIntegerSet(e, PRO_EXT_CR_IN_SIDE_TWO);

    /* --- redefine to complete the feature */
    ProSelectionAsmcomppathGet(model_sel, &comp_path);
    opts[0] = PRO_FEAT_CR_DEFINE_MISS_ELEMS;
    err = ProFeatureWithoptionsRedefine(&comp_path, feat, created, opts, PRO_REGEN_NO_FLAGS, &errors);
    if (err != PRO_TK_NO_ERROR) fprintf(stderr, "    redefine failed (%d)\n", err);

done:
    if (created) ProFeatureElemtreeFree(feat, created);
    if (tree) ProElementFree(&tree);
    if (opts) ProArrayFree((ProArray *)&opts);
    if (model_sel) ProSelectionFree(&model_sel);
    if (front) ProSelectionFree(&front);
    if (right) ProSelectionFree(&right);
    if (top) ProSelectionFree(&top);
    return err;
}

/* ------------------------------------------------------------------------ */

int main(int argc, char *argv[])
{
    const double W = 100.0, H = 60.0, DEPTH = 40.0;
    const char *part_name = (argc > 1) ? argv[1] : "SPIKE_BLOCK";
    char template_path[1024];
    ProProcessHandle handle;
    ProBoolean random_choice;
    ProPath wtemplate;
    ProMdlName wname;
    ProMdl tmpl = NULL, part = NULL;
    ProFeature feat;
    ProMassProperty mp;
    Pro3dPnt outline[2];
    int win_id, connected = 0, rc = 1;
    double t_connect, t_part, t_extrude, t_regen, t_query;
    clock_t t_total = clock();

    if (argc > 2) {
        strncpy(template_path, argv[2], sizeof template_path - 1);
        template_path[sizeof template_path - 1] = 0;
    } else {
        const char *cf = getenv("CREO_COMMON_FILES");
        if (!cf) { fprintf(stderr, "CREO_COMMON_FILES not set - run scripts\\set_creo_env.ps1\n"); return 2; }
        snprintf(template_path, sizeof template_path, "%s\\templates\\mmns_part_solid_abs.prt", cf);
    }
    if (!getenv("PRO_COMM_MSG_EXE")) {
        fprintf(stderr, "PRO_COMM_MSG_EXE not set - run scripts\\set_creo_env.ps1\n");
        return 2;
    }

    printf("creo-bridge Phase 0 spike\n  part:     %s\n  template: %s\n\n", part_name, template_path);

    step_begin("connecting to running Creo session");
    /* display/user NULL = match any; textpath NULL = no Toolkit text files */
    CHECK(ProEngineerConnect("", NULL, NULL, NULL, PRO_B_TRUE, 30, &random_choice, &handle));
    connected = 1;
    t_connect = step_end();

    step_begin("creating part from template");
    ProStringToWstring(wtemplate, template_path);
    ProStringToWstring(wname, (char *)part_name);
    CHECK(ProMdlFiletypeLoad(wtemplate, PRO_MDLFILE_PART, PRO_B_FALSE, &tmpl));
    CHECK(ProMdlnameCopy(tmpl, wname, &part));
    CHECK(ProObjectwindowMdlnameCreate(wname, PRO_PART, &win_id));
    CHECK(ProMdlDisplay(part));
    ProWindowActivate(win_id);
    t_part = step_end();

    step_begin("creating extrude 100 x 60, depth 40 (symmetric)");
    CHECK(create_extrude(part, W, H, DEPTH, &feat));
    printf("    feature id %d\n", feat.id);
    t_extrude = step_end();

    step_begin("regenerating");
    CHECK(ProSolidRegenerate((ProSolid)part, PRO_REGEN_NO_FLAGS));
    ProMdlDisplay(part);
    t_regen = step_end();

    step_begin("reading volume and bounding box");
    CHECK(ProSolidMassPropertyGet((ProSolid)part, NULL, &mp));
    CHECK(ProSolidOutlineGet((ProSolid)part, outline));
    t_query = step_end();

    printf("\nRESULT\n");
    printf("  volume   %.3f mm^3  (expected %.3f)\n", mp.volume, W * H * DEPTH);
    printf("  bbox min (%.3f, %.3f, %.3f)\n", outline[0][0], outline[0][1], outline[0][2]);
    printf("  bbox max (%.3f, %.3f, %.3f)\n", outline[1][0], outline[1][1], outline[1][2]);
    printf("  timing ms: connect %.0f | part %.0f | extrude %.0f | regen %.0f | query %.0f | total %.0f\n",
           t_connect, t_part, t_extrude, t_regen, t_query,
           (double)(clock() - t_total) * 1000.0 / CLOCKS_PER_SEC);

    rc = (fabs(mp.volume - W * H * DEPTH) < 1e-3 * W * H * DEPTH) ? 0 : 3;
    printf("\n%s\n", rc == 0 ? "SPIKE PASSED" : "SPIKE FAILED: unexpected volume");
    goto end;

fail:
    printf("\nSPIKE FAILED\n");
    rc = 1;
end:
    if (connected) ProEngineerDisconnect(&handle, 10);
    return rc;
}
