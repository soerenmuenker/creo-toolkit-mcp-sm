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

/* Explicit sketch dimension (ProSecdimCreate). Each reference is an input
 * entity (index into ents) or one of the projected sketch references. */
#define MO_DIM_MAX_REFS 3
typedef struct {
    int type;                   /* ProSecdimType */
    int n_refs;
    int ent[MO_DIM_MAX_REFS];   /* entity index, or reference index if is_ref */
    int is_ref[MO_DIM_MAX_REFS];
    int pt[MO_DIM_MAX_REFS];    /* ProSectionPointType */
    int has_place;
    double place[3];            /* placement point (model coordinates) */
    int has_value;
    double value;               /* value to set; otherwise measured from the geometry */
    int diameter;               /* show a line-line / line-point dim as a diameter (revolve) */
} mo_dim;

typedef struct {
    const char *plane;          /* datum plane to sketch on */
    const mo_entity *ents;
    int n_ents;
    const mo_dim *dims;         /* explicit dimensions (AUTODIM mode only) */
    int n_dims;
    int dec_places;             /* > 0: default_dec_places while solving (autodim rounds to it) */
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
 *  AUTODIM        explicit dims + autodim + regenerate (PTC UtilSect.c). Autodim rounds
 *                 dimension values to sketcher_dec_places (default 2), so geometry moves
 *                 (e.g. hexagon 18.4752 -> 18.48) unless dec_places is raised; the shift
 *                 guard rejects any movement.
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
    int dim_types[32];          /* ProSecdimType of dims[] */
    int n_explicit;             /* explicit dimensions created */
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

/* ---- cosmetic thread ------------------------------------------------ */

/* Simple (non-standard) cosmetic thread on the cylindrical surface of the
 * feature `hole_feature` (by name), starting at datum plane `start_plane`,
 * major diameter `diameter`, blind `depth`. The depth direction is chosen so
 * that the thread lies inside the hole (both directions are tried).
 * verified: 1 if the thread's extent was checked against the hole surface. */
ProError mo_cosmetic_thread(ProMdl part, const char *name, const char *hole_feature,
                            const char *start_plane, double diameter, double depth,
                            int variant, int *feat_id, int *verified);

/* Writes a feature's element tree (by feature name) as XML to path. */
ProError mo_feature_dump_tree(ProMdl part, const char *feature, const char *path);

/* ---- dimensions / relations ----------------------------------------- */

typedef struct {
    int id;
    int feat_id;
    char symbol[32];
    double value;
    int type;                   /* ProDimensiontype */
} mo_dim_info;

typedef void (*mo_dim_cb)(const mo_dim_info *d, void *data);
/* Dimensions of one feature (feat_id >= 0) or of all features (feat_id < 0). */
ProError mo_visit_dims(ProMdl part, int feat_id, mo_dim_cb cb, void *data);

/* Finds a dimension by symbol (e.g. "d12"); sets its value and/or renames it.
 * Regenerates the part when the value changed. */
ProError mo_dim_set(ProMdl part, const char *symbol, const double *value,
                    const char *new_symbol, mo_dim_info *out);

/* Part relations: replaces them with `lines` (n >= 0) when set != 0, then
 * regenerates; always returns the current relations via cb. */
typedef void (*mo_line_cb)(const char *line, void *data);
ProError mo_relations(ProMdl part, int set, const char **lines, int n, mo_line_cb cb, void *data);

/* ---- model parameters ----------------------------------------------- */

/* Parameter value; type is a ProParamvalueType (PRO_PARAM_DOUBLE, _STRING,
 * _INTEGER, _BOOLEAN, _NOTE_ID). Strings are UTF-8, Creo limits them to 79 chars. */
typedef struct {
    int type;
    double d;
    int i;                      /* integer, boolean (0/1), note id */
    char s[256];
} mo_param_value;

#define MO_PARAM_MAX_ENUM 32
typedef struct {
    char name[48];
    mo_param_value value;
    char unit[48];              /* "" = unitless */
    char description[512];      /* UTF-8, "" = none */
    int designated;             /* visible to Windchill (PDM attribute) */
    int n_enum;                 /* > 0: value restricted to enum_values */
    mo_param_value enum_values[MO_PARAM_MAX_ENUM];
    int has_range;
    int min_type, max_type;     /* ProParamLimitType (-1 = unlimited) */
    double min, max;
} mo_param_info;

typedef struct {
    const char *name;
    mo_param_value value;
    int has_value;
    const char *unit;           /* only used when creating; NULL = unitless */
    const char *description;    /* NULL = unchanged */
    int designate;              /* -1 unchanged, 0 remove, 1 add */
    int create;                 /* create the parameter when missing */
} mo_param_spec;

typedef void (*mo_param_cb)(const mo_param_info *p, void *data);
/* Visits the part's model-level parameters (not feature parameters, not mass properties). */
ProError mo_visit_params(ProMdl part, mo_param_cb cb, void *data);

/* Creates or changes one parameter (no regenerate). Numbers are converted between
 * real and integer to match an existing parameter; other type changes fail.
 * created = 1 when the parameter was new. */
ProError mo_param_set(ProMdl part, const mo_param_spec *spec, int *created, mo_param_info *out);

ProError mo_param_delete(ProMdl part, const char *name);

/* Regenerates the part (after parameter changes that drive relations). */
ProError mo_regenerate(ProMdl part);

/* ---- geometry queries ----------------------------------------------- */

typedef struct {
    int id;
    int type;                   /* ProSrftype (PRO_SRF_PLANE, PRO_SRF_CYL, ...) */
    double origin[3];
    double axis[3];             /* plane normal (e3) or cylinder/cone axis, unit */
    double radius;              /* cylinder; torus: major radius */
    double alpha;               /* cone half angle (rad); torus: minor radius */
    double xyz_min[3], xyz_max[3];   /* approximate extents (Creo) */
    double area;
    int feat_id;
    char feat_name[32];
} mo_surface_info;

typedef void (*mo_surface_cb)(const mo_surface_info *s, void *data);
/* Visits every surface of the solid (the real B-rep, after all features). */
ProError mo_visit_surfaces(ProMdl part, mo_surface_cb cb, void *data);

/* One annotation (PMI) of the model: dimension, gtol, note, datum tag, ... */
#define MO_ANNOT_MAX_REFS 8
typedef struct {
    int elem_id;                /* annotation element id */
    int type;                   /* ProType of the annotation (PRO_DIMENSION, PRO_GTOL, PRO_NOTE, ...) */
    int id;
    char name[96];
    int feat_id;                /* feature owning the annotation element */
    char feat_name[96];
    int designate;              /* ProDesignateType; -1 = unknown */
    /* dimensions */
    char symbol[32];
    double value, nominal;
    int tol_type;               /* ProDimToleranceType; 0 = none read */
    double tol_upper, tol_lower;
    /* gtol */
    int gtol_type;              /* ProGtolType */
    char gtol_value[64];
    char datums[3][32];         /* primary, secondary, tertiary */
    /* note text / symbol name */
    char text[512];
    /* strong + weak references (what the annotation controls) */
    int n_refs;
    struct { int type; int id; int feat_id; char feat_name[96]; } refs[MO_ANNOT_MAX_REFS];
} mo_annot_info;

typedef void (*mo_annot_cb)(const mo_annot_info *a, void *data);
/* Visits every annotation element of the solid (needs the "TOOLKIT for 3D Drawings" license),
 * then the gtols and notes that are not in an annotation element (elem_id = -1). */
ProError mo_visit_annotations(ProMdl part, mo_annot_cb cb, void *data);

/* Fills a from one annotation item (dimension, gtol, note, ...), without element data. */
void mo_annotation_info(ProModelitem *item, mo_annot_info *a);

/* One item of Creo's current selection buffer (what the user picked). */
typedef struct {
    int type;                   /* ProType: PRO_SURFACE, PRO_EDGE, PRO_FEATURE, PRO_DIMENSION, ... */
    int id;
    char model[80];             /* model that owns the item */
    int feat_id;                /* owning feature (-1 if none) */
    char feat_name[32];
    mo_surface_info srf;        /* PRO_SURFACE */
    int curve_type;             /* PRO_EDGE: PRO_ENT_LINE, PRO_ENT_ARC, ... */
    double length;              /* PRO_EDGE */
    double radius;              /* PRO_EDGE arc */
    double arc_angle;           /* PRO_EDGE arc, degrees */
    double center[3];           /* PRO_EDGE arc */
    mo_dim_info dim;            /* PRO_DIMENSION */
    int has_annot;              /* annotation item (dimension, gtol, note, ...): details in annot */
    mo_annot_info annot;
} mo_sel_info;

typedef void (*mo_sel_cb)(const mo_sel_info *s, void *data);
/* Visits the active selection buffer. PRO_TK_E_NOT_FOUND = nothing selected. */
ProError mo_visit_selection(mo_sel_cb cb, void *data);

/* JPEG of the part's window. view: saved view name (e.g. "FRONT") or NULL for the
 * default orientation; size in inches at dpi (100..600). */
ProError mo_snapshot(ProMdl part, const char *view, const char *path, double w_in, double h_in, int dpi);

/* ---- session -------------------------------------------------------- */

/* Default orientation + refit in the part's window. */
ProError mo_fit_view(ProMdl part);

ProError mo_config_get(const char *name, char *value, size_t cap);
ProError mo_config_set(const char *name, const char *value);

#endif
