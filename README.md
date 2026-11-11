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

Regenerate the JSON Schema files in `schemas/` after changing the pydantic models:

```powershell
.\.venv\Scripts\python -m creo_mcp_sm.schemas
```

Machine-specific overrides go in `scripts/*.local.ps1`, which git ignores.

Use a Creo working folder outside the repo (e.g. `C:\CreoWork\toolkit-dev`) or the git-ignored `work/`, so trail files and model versions stay out of git.

## Confidentiality

Customer drawings (`input/`, `samples/customer/`) must never be committed. Only push to a private, internal remote.
