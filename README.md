# Creo AI Toolkit (creo-mcp-sm)

Rebuilds Creo Parametric parts from a 2D drawing exported as JSON, and carries the drawing's GD&T over as MBD (semantic 3D annotations). An AI (Claude) does the interpretation; Creo does the modeling.

```
Claude (Code/Desktop)
   │  MCP (stdio)
creo-mcp-sm   (Python)            tool schemas, drawing parsing, verification
   │  JSON-RPC (localhost)
creo-bridge   (C/C++ Pro/TOOLKIT) executes modeling / annotation calls
   │
Creo Parametric 13.4.1.0
```

## Layout

| Folder | Content |
|---|---|
| `bridge/` | creo-bridge, the C/C++ Pro/TOOLKIT + OTK C++ app (`src/`, `include/`) |
| `creo_mcp_sm/` | Python MCP server |
| `schemas/` | JSON schemas: Drawing IR, Model Plan, MBD Plan |
| `docs/` | Architecture and analysis notes |
| `tests/` | Python and integration tests |
| `samples/` | Non-confidential test drawings; `samples/customer/` is git-ignored |
| `input/` | Customer input files (git-ignored) |
| `scripts/` | Environment and helper scripts |

## The Creo install is read-only

Nothing in `C:\Program Files\PTC\...` gets modified, copied or linked into this repo. The build and scripts refer to it only through `CREO_COMMON_FILES`. To move to another Creo version, change that one variable.

## Setup

```powershell
# Set the Creo environment variables for the current shell (edit the path in the script if needed)
. .\scripts\set_creo_env.ps1
```

Python side (creo-mcp-sm), one-time setup:

```powershell
python -m venv .venv
.\.venv\Scripts\python -m pip install -e ".[dev]"
.\.venv\Scripts\python -m pytest            # run tests
```

Convert a customer feature-list JSON into a Model Plan (the features creo-bridge will build):

```powershell
.\.venv\Scripts\creo-plan-from-customer input\<file>.json -o work\<name>_model_plan.json
```

Build a Model Plan in Creo. Needs Creo running with `creo_bridge` started: register `build\bridge-release\protk.dat` under Auxiliary Applications. The build checks the volume and bounding box against the plan:

```powershell
.\scripts\build_bridge.ps1                                    # build the DLL (stop creo_bridge in Creo first)
.\.venv\Scripts\creo-build-plan work\<name>_model_plan.json --dry-run   # show the bridge steps only
.\.venv\Scripts\creo-build-plan work\<name>_model_plan.json -o work\<name>_build_report.json
```

By default every sketch carries named design-intent dimensions: step diameters and shoulder positions (`SHAFT_REVOLVE_DIA1`, `..._POS1`), across-flats (`..._AF`), hole diameter and position (`..._DIA`, `..._POS`), and slot width (`..._W`). Autodim adds the remaining dimensions. While each sketch is solved, `default_dec_places` is raised to 8, so autodim doesn't round the geometry. A shift guard checks this.
- Mirror pairs are dimensioned from their shared mirror plane and tied together with relations (`RADIAL_M6_4_POS = RADIAL_M6_1_POS`).
- If a dimensioned sketch fails, that feature is rebuilt with a rigid sketch, which has no dimensions. `--rigid` builds the whole part that way.
- Tapped holes get an optional cosmetic thread step. **Parked:** Creo creates the thread feature, but it fails to regenerate. If that happens, the step is skipped and its start datum is removed. The thread data stays in the Model Plan. The planned next step is to compare against a thread created by hand, using `feature.dump_tree`.
- After the build, the view is reset to the default orientation and refitted.

### MCP server (creo-mcp-sm)

`.mcp.json` registers the server for Claude Code (`.venv\Scripts\python -m creo_mcp_sm.server`, stdio). Tools:

| Tool | Purpose |
|---|---|
| `creo_status` | Is Creo running with creo_bridge started? Lists bridge commands |
| `customer_json_to_plan` | Customer feature-list JSON → Model Plan (saved to `work/`), with checks and ambiguities |
| `check_model_plan` | Validate a plan file or inline JSON and show the bridge steps and expected volume/bbox |
| `build_model_plan` | Build in Creo, then verify the real geometry (see below); returns named dimensions, relations, failed checks; `close_after` for test builds |
| `verify_part` | Re-verify an existing part against a plan, e.g. after manual edits |
| `edit_model_plan` | Change feature fields and record ambiguity decisions; validates before saving |
| `snapshot_view` | JPEG of the part (default or saved view), datum planes hidden, so the AI can look at it |
| `list_features`, `measure_part`, `close_part` | Inspect and clean up |
| `explore_part` | Features, dimensions (symbol, kind, feature), relations, parameters, volume and bbox in one call |
| `list_parameters` | Model parameters with type, value, unit, description, Windchill designation, allowed values/range |
| `set_parameters` | Create/change several parameters, regenerate once; `designate` publishes to Windchill; `drives=[dims]` adds `<dim> = <PARAM>` relations (new driver takes the dimension's value) |
| `delete_parameter`, `edit_relations` | Remove a parameter (names the relations still using it); read / replace / append relations with restore on error |
| `bridge_command` | Any raw bridge command (advanced); sketch `dims` may carry a `name` (renamed after creation), dims default the sketch to autodim |
| `bridge_command_help` | Formats of raw commands, esp. sketch entities and dimension types for hand-built features |
| `get_model_plan_schema` | JSON Schema of the Model Plan (also resource `creo://schemas/model-plan`) |

The server writes files only inside the project root (`CREO_MCP_SM_ROOT`, default: the current directory).

The `rebuild_part` prompt runs the whole loop:
1. Convert the input.
2. Show the user the ambiguities and apply their decisions.
3. Build and verify.
4. Repair the plan and rebuild, at most 3 times.
5. Look at the snapshot.
6. Report.

### Verification

`creo_mcp_sm/verify.py` checks the finished solid's actual surfaces (`geometry.surfaces`) against every plan feature. It doesn't rely on how the builder made them:

| Feature | Checks |
|---|---|
| Stepped revolve | Each diameter is a cylinder on the axis covering its range; shoulders and end faces are planes at the right positions |
| Polygon extrude | Every flat at AF/2 with the right orientation and length |
| Hole | Bore diameter on the hole axis, ending at the drill depth; 118° cone with its apex at the right depth |
| Slot | Both side walls, the floor at depth, the rounded ends |

- Every named dimension is compared with its plan value. The volume and bounding-box checks are included too.
- Every check carries the source ids of the customer features.
- Results go to `work/<part>_verification.md` and `.json`.
- Surface definitions are compared at 1e-4 mm. Creo's surface extents are approximate, so ranges use 0.05 mm.
- Offline tests use real surfaces recorded from Creo for the synthetic sample shaft (`tests/fixtures/sample_shaft_creo.json`).

### creo-bridge commands

| Group | Commands |
|---|---|
| bridge, session | `bridge.ping`, `session.config` (get/set config options), `view.fit`, `view.snapshot` |
| geometry | `geometry.surfaces` (type, axis, radius/angle, extents, area, owning feature of every solid surface) |
| part | `part.create`, `part.close`, `part.measure`, `part.features`, `part.relations` |
| datum | `datum.offset_plane`, `datum.plane_info` |
| feature | `feature.extrude`, `feature.revolve`, `feature.cosmetic_thread`, `feature.status`, `feature.delete` |
| dimension | `dimension.list`, `dimension.set` (value and/or rename) |

Sketches take 3D points in part coordinates. `solve_mode` is `rigid` (the default for raw calls) or `autodim`. Optional `dims` adds explicit dimensions: `{type: line_line|line_point|pnt_pnt|dia|rad|..., refs: [{ent: i} | {ref: k}], diameter?, value?, place?}`. `dec_places` sets the rounding precision used while solving.

### Start creo_bridge automatically

```powershell
.\scripts\install_bridge_autoload.ps1          # dry run: shows the line it would add
.\scripts\install_bridge_autoload.ps1 -Apply   # adds toolkit_registry_file to C:\Users\Public\Documents\config.pro (with backup)
.\scripts\install_bridge_autoload.ps1 -Remove -Apply
```

To rebuild the DLL, you still have to Stop creo_bridge first (Auxiliary Applications), because Creo locks the file.

Regenerate the JSON Schema files in `schemas/` after changing the pydantic models:

```powershell
.\.venv\Scripts\python -m creo_mcp_sm.schemas
```

Machine-specific overrides go in `scripts/*.local.ps1`, which git ignores.

Use a Creo working folder outside the repo (e.g. `C:\CreoWork\toolkit-dev`) or the git-ignored `work/`, so trail files and model versions stay out of git.

## Confidentiality

Customer drawings (`input/`, `samples/customer/`) must never be committed. Only push to a private, internal remote.
