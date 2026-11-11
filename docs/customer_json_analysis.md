# Customer JSON analysis: `input/input_KHS.json`

Phase 0 analysis of the first customer file. The file itself is confidential and git-ignored. This note describes its structure and the part only as much as the toolkit design needs.

## TL;DR

- The file is **not a drawing representation**. It is an **already-interpreted 3D feature list**, probably produced by an AI that read the drawing image. It contains a base cylinder plus 18 features with 3D positions in mm.
- That makes **geometry reconstruction much easier** than planned. The features map almost 1:1 onto Creo features, so no view interpretation is needed.
- It contains **no GD&T, tolerances, datums, surface finish, dimensions, notes or material**. The `evidence` text says diameter tolerances and surface finishes appear on the drawing, but none of them were exported. **MBD cannot be produced from this file alone.**
- Every `source_observation_ids` list is empty and `relationships` is empty. This suggests the exporting tool has an "observations" layer (the raw drawing reads) that was left out of this export. That layer, or the drawing PDF/image, is what the MBD step needs.

## Top-level structure

| Key | Content |
|---|---|
| `id` | Drawing/part number (string) |
| `units` | `"mm"` |
| `coordinate_system` | `"right_handed_xyz"` |
| `part_classification` | `kind: "machined"`, `confidence`, free-text `evidence[]` |
| `base` | First solid: `{id, kind, parameters, source_observation_ids}` |
| `features[]` | Same shape as `base`, in build order |
| `relationships[]` | Empty |

Feature `kind` vocabulary seen: `cylinder`, `stepped_cylinder`, `hexagonal_prism`, `radial_tapped_hole`, `axial_tapped_hole`, `blind_hole`, `keyway`.

Parameter conventions inferred from the data:
- `origin_x/y/z` gives the feature start point in part coordinates. Shaft features run along +X from their origin.
- Holes and cuts have `axis` plus `direction: -1`, meaning they go into the material from the origin along the negative axis.
- `radius` on a tapped hole is the **tap drill** radius (M6 → Ø5.0, M8 → Ø6.8), not the nominal thread size.
- Each tapped hole is split into a thread-depth feature plus a `*_drill_extension` blind hole of the same radius for the extra drill depth.

## The part

A turned/milled shaft, 603 mm long, along X:

| x from–to | Feature | Size |
|---|---|---|
| 0–30 | left_journal (base) | Ø30 |
| 30–34 | left_transition_collar | Ø33 |
| 34–441 | hexagonal_body | 32 across flats, 407 long |
| 441–445 | right_transition_collar | Ø33 |
| 445–499 | right_large_journal | Ø30 |
| 499–514 | reduced_neck | Ø19.5 |
| 514–603 | right_end_journal | Ø20 |

Plus:
- 4× radial M6 on the top hex flat (z = 16) at x = 46, 78, 397, 429. Thread depth 12, drill depth 15.
- Keyway 6 wide × 3.5 deep × 56 long on the Ø20 end journal, centred at x = 559 (spans 531–587).
- Axial M8 in the right end face (x = 603). Thread depth 20, drill depth 23.

## Consistency checks (all pass)

- The shaft segments are continuous with no gaps or overlaps, and the total length is 603.
- The hex flat is at z = 16 = 32/2, which matches the radial hole origins. So `rotation_degrees: 0` means **a flat faces +Z**.
- The radial holes are symmetric about the hex body centre (x = 237.5): 12 mm and 44 mm in from each end, 32 mm apart. That gives a design intent of a hole pair plus a mirror.
- The tap-drill diameters match ISO coarse threads (M6 → 5.0, M8 → 6.8).
- The keyway 6 × 3.5 on Ø20 matches DIN 6885-1 (shaft range 17–22: b = 6, t1 = 3.5).
- The thread and drill depths chain correctly: each extension starts where its thread feature ends.

## Ambiguities to confirm with the customer

1. **Keyway origin**: I read `origin_x` as the slot **centre**. Read as the start, the slot would run past the shaft end (559 + 56 > 603). Keyway end shape (rounded form A, or square) is not given.
2. **Hex orientation convention**: inferred from the hole positions (see above). The JSON doesn't define it.
3. **Drill tip**: whether the drill extension ends in a 118° cone or flat.
4. **Reduced neck Ø19.5**: is it a plain step or a relief groove / undercut (e.g. DIN 509)? It sits between Ø30 and Ø20 and is only 0.25 mm smaller in radius than the Ø20 journal.
5. Likely missing small features that a drawing usually shows: chamfers on shaft ends and steps, fillets, centre holes, thread run-outs.

## Missing for MBD (Phase 4)

These need a richer export, or the drawing PDF/image, from the customer:

| Missing info | Needed for |
|---|---|
| Dimension tolerances / fits (e.g. Ø30 h6) | Toleranced model dimensions |
| GD&T frames (runout, position, …) | Semantic GTOLs |
| Datum features (A, B, …) | Set datum tags |
| Surface finish (Ra/Rz) | Surface finish annotations |
| General tolerance (ISO 2768-?) | Model-level default tolerance |
| Thread classes (6H), notes, material | Cosmetic threads, notes, material parameter |
| `source_observation_ids` content | Linking each feature to its drawing annotations |

## Impact on the plan

- **Phase 1 changes**: the customer adapter maps this format straight into a **Model Plan** instead of a Drawing IR. A deterministic adapter covers the geometry, and the AI is needed mainly for ambiguity resolution and design intent, not for reading views.
- **Recommended Creo build** (clean design intent):
  1. A **single revolve** for all round segments (one sketch on the XZ plane).
  2. The hex body as an **extrude** of a hexagon between the collars.
  3. **Standard holes** (ISO M6×1 / M8×1.25, tapped, thread depth + drill depth) instead of two features each.
  4. Radial holes as one hole plus a pattern/mirror.
  5. The keyway as an **extrude cut** from a datum plane tangent to Ø20.
- The **Drawing IR** stays in the plan for future drawing-level inputs and for the MBD data once the customer can export it.
- **Action for the customer**: ask for (a) the full export including observations and annotations, and/or (b) the drawing as PDF.

## Phase 0 environment findings

| Item | Status |
|---|---|
| Creo 13.4.1.0 Pro/TOOLKIT headers, libs, samples | Present |
| `pro_comm_msg.exe` (async mode) | Present (`Common Files\x86e_win64\obj`) |
| Visual Studio 2022 (required: Platform Toolset v17.6.5 or later; VS 2019 is not supported) | **Not installed** |
| CMake | Not installed (optional; the build can use a VS solution or nmake with PTC's `make_*` files) |
| Python | 3.12.10 ✓ |
| TOOLKIT developer license | Not verified; needs confirmation |
