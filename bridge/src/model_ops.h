/*
 * model_ops: Creo modeling operations used by creo-bridge.
 * Pure Pro/TOOLKIT code (no JSON). All functions must run on Creo's main thread.
 *
 * Geometry is passed in PART (model) coordinates, millimetres. Sketch entities
 * are 3D points that lie on the sketch plane; they are mapped into the
 * section's 2D system with the section location matrix Creo reports.
 */
#ifndef CREO_BRIDGE_MODEL_OPS_H
#define CREO_BRIDGE_MODEL_OPS_H

#include <stddef.h>
#include "ProToolkit.h"
#include "ProMdl.h"

/* Human-readable detail for the last failing call (empty if none). */
extern char mo_last_error[512];
const char *mo_err_name(ProError e);

/* ---- parts ------------------------------------------------------------ */

/* Creates a part from a start-part template and opens it in a window.
 * name_hint gets "_2", "_3", ... appended if taken. template_path NULL =
 * mmns_part_solid_abs.prt. actual_name receives the name used (>= 80 chars). */
ProError mo_create_part(const char *name_hint, const char *template_path,
                        ProMdl *part, char *actual_name);

/* Finds a part in session by name; NULL/"" = the current model. */
ProError mo_find_part(const char *name, ProMdl *part);

/* Closes the part's window (if any) and erases it from session memory.
 * Unsaved changes are lost; used for test parts so windows don't pile up. */
ProError mo_close_part(ProMdl part);

/* Regenerates and reads bounding box (min xyz, max xyz) and volume.
 * The bbox is filled even if the mass-property call fails (volume = -1 then). */
ProError mo_measure(ProMdl part, double *volume, double bbox[6]);

/* ---- features: info / delete ---------------------------------------- */

void mo_feature_status(ProMdl part, int feat_id, char *out, size_t cap);
ProError mo_feature_delete(ProMdl part, int feat_id);

typedef void (*mo_feature_cb)(int id, const char *name, int type, const char *status, void *data);
/* Visits all non-internal features in regeneration order. */
ProError mo_visit_features(ProMdl part, mo_feature_cb cb, void *data);

/* ---- datum planes --------------------------------------------------- */

/* Creates a datum plane parallel to `ref_plane` (FRONT/TOP/RIGHT or any named
 * datum plane), at signed distance `distance` along ref_plane's normal.
 * The side is verified against the created geometry and corrected if Creo's
 * offset sign is opposite. Returns the plane's origin and normal. */
ProError mo_datum_offset_plane(ProMdl part, const char *ref_plane, double distance,
                               const char *name, int *feat_id,
                               double origin[3], double normal[3]);

/* Reads origin + unit normal of a named datum plane. */
ProError mo_plane_info(ProMdl part, const char *plane_name, double origin[3], double normal[3]);

/* ---- sketches ------------------------------------------------------- */

typedef enum { MO_LINE, MO_ARC3, MO_CIRCLE, MO_CENTERLINE } mo_ent_type;

typedef struct {
    mo_ent_type type;
    double p1[3];     /* line/centerline start, arc start, circle centre */
    double p2[3];     /* line/centerline end,   arc mid point            */
    double p3[3];     /* arc end                                         */
    double radius;    /* circle                                          */
} mo_entity;

typedef struct {
    const char *plane;          /* datum plane to sketch on */
    const mo_entity *ents;
    int n_ents;
    double epsilon;             /* sketcher snapping tolerance; <= 0 -> MO_SKETCH_EPSILON */
    double max_shift;           /* allowed solver displacement of input geometry (mm); <= 0 -> MO_MAX_SHIFT */
    int solve_mode;             /* MO_SOLVE_* */
    const char *refs[2];        /* reference planes (perpendicular to the sketch plane);
                                   NULL = first default planes that qualify. In rigid mode the
                                   sketch csys goes where these two cross, which must not
                                   coincide with sketch geometry. */
} mo_sketch;

/* How the section is solved after the entities are added:
 *  RIGID          sketch csys + ProSectionSolveRigid + regenerate (coordinates fixed; DEFAULT)
 *  AUTODIM        autodim + regenerate (PTC UtilSect.c). Autodim rounds its dimension
 *                 values to 2 decimals, so geometry moves (e.g. hexagon 18.4752 -> 18.48);
 *                 the shift guard rejects that.
 *  RIGID_AUTODIM  sketch csys + SolveRigid + autodim + regenerate */
enum { MO_SOLVE_RIGID = 0, MO_SOLVE_AUTODIM = 1, MO_SOLVE_RIGID_AUTODIM = 2 };

#define MO_SKETCH_EPSILON 1e-6
#define MO_MAX_SHIFT      1e-5

typedef struct {
    int transform_ok;           /* projected references map back onto their planes */
    int n_refs;
    char refs[3][32];
    double max_ref_error;       /* worst distance (mm) of a mapped reference from its plane */
    double default_epsilon;     /* Creo's epsilon before we set ours */
    double max_point_shift;     /* worst displacement of input geometry after regenerate (mm) */
    int worst_entity;           /* index of the entity with max_point_shift (-1 = none) */
    int n_dims;                 /* section dimensions after regenerate (values in dims[]) */
    double dims[32];
} mo_sketch_info;

/* ---- solid features ------------------------------------------------- */

/* material_side / direction: 0 = default, otherwise the raw Creo enum value
 * (lets the client tune behaviour without rebuilding the DLL). */
typedef struct {
    int cut;                    /* 0 = add material, 1 = remove */
    int material_side;
    int direction;
} mo_solid_opts;

/* Extrude, symmetric about the sketch plane, total depth `depth`. */
ProError mo_extrude(ProMdl part, const char *name, const mo_sketch *sk, double depth,
                    const mo_solid_opts *opts, int *feat_id, mo_sketch_info *info);

/* Revolve about the sketch's first centerline, `angle` degrees (symmetric). */
ProError mo_revolve(ProMdl part, const char *name, const mo_sketch *sk, double angle,
                    const mo_solid_opts *opts, int *feat_id, mo_sketch_info *info);

#endif
