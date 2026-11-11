/*
 * commands: JSON command dispatcher for creo-bridge.
 *
 * Request  (one line): {"id": <any>, "cmd": "group.name", "params": {...}}
 * Response (one line): {"id": <same>, "ok": true,  "result": {...}, "ms": 12.3}
 *                   or {"id": <same>, "ok": false, "error": "...", "code": "PRO_TK_...", "ms": ...}
 *
 * Commands (all coordinates in part mm):
 *   bridge.ping
 *   part.create        {name?, template?}
 *   part.close         {part}                 closes window + erases from memory (unsaved!)
 *   part.measure       {part?}                -> volume, bbox
 *   part.features      {part?}                -> [{id, name, type, status}]
 *   datum.offset_plane {part?, ref, distance, name?}
 *   datum.plane_info   {part?, plane}
 *   feature.extrude    {part?, name?, sketch, depth, cut?, material_side?, direction?}
 *   feature.revolve    {part?, name?, sketch, angle?=360, cut?, material_side?, direction?}
 *   feature.status     {part?, id}
 *   feature.delete     {part?, id}
 * sketch = {plane, refs?: [plane, plane], epsilon?, max_shift?,
 *           solve_mode?: "rigid" (default) | "autodim" | "rigid_autodim", entities: [
 *   {type:"line"|"centerline", p1:[x,y,z], p2:[x,y,z]},
 *   {type:"arc", start:[..], mid:[..], end:[..]},
 *   {type:"circle", center:[..], radius}]}
 */
#ifndef CREO_BRIDGE_COMMANDS_H
#define CREO_BRIDGE_COMMANDS_H

#include <stddef.h>

#define BRIDGE_VERSION "0.2.0"

/* Runs on Creo's main thread; writes a single-line JSON reply into resp. */
void commands_handle(const char *req, char *resp, size_t cap);

#endif
