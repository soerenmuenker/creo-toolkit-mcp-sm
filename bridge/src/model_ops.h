/*
 * model_ops: Creo modeling operations used by creo-bridge.
 * Pure Pro/TOOLKIT code - shared by the in-Creo DLL and the async spike.
 * All functions must be called on Creo's main thread.
 */
#ifndef CREO_BRIDGE_MODEL_OPS_H
#define CREO_BRIDGE_MODEL_OPS_H

#include <stddef.h>
#include "ProToolkit.h"
#include "ProMdl.h"

/* Human-readable detail for the last failing call (empty if none). */
extern char mo_last_error[512];

const char *mo_err_name(ProError e);

/* Creates a part by copying a start-part template and opens it in a window.
 * name_hint:     desired model name; "_2", "_3", ... is appended if taken.
 * template_path: full path to a .prt template; NULL = mmns_part_solid_abs.prt
 *                from $PRO_DIRECTORY or $CREO_COMMON_FILES.
 * actual_name:   receives the name used (buffer >= 80 chars). */
ProError mo_create_part(const char *name_hint, const char *template_path,
                        ProMdl *part, char *actual_name);

/* Adds a sketched extrude on FRONT (oriented by RIGHT): a w x h rectangle
 * centred on the model origin, depth d symmetric about FRONT. */
ProError mo_extrude_block(ProMdl part, double w, double h, double d, int *feat_id);

/* Regenerates and reads bounding box (min xyz, max xyz) and volume.
 * The bbox is filled even if the mass-property call fails (volume = -1 then). */
ProError mo_measure(ProMdl part, double *volume, double bbox[6]);

/* Writes a short status for a feature into out (e.g. "ACTIVE", "ACTIVE,INCOMPLETE",
 * "FAILED"), used for diagnostics. */
void mo_feature_status(ProMdl part, int feat_id, char *out, size_t cap);

#endif
