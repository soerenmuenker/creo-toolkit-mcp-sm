"""creo-mcp-sm: MCP server that lets an AI rebuild Creo parts through creo-bridge.

Run over stdio (Claude Code / Desktop start it via .mcp.json):

    creo-mcp-sm            # or: python -m creo_mcp_sm.server

Typical flow for the AI (also served as the prompt `rebuild_part`):
  1. creo_status                      - is Creo running with creo_bridge started?
  2. customer_json_to_plan            - customer feature-list JSON -> Model Plan (+ checks, ambiguities)
  3. edit_model_plan                  - apply the user's decisions on ambiguities / fix features
  4. check_model_plan                 - validate the plan, show the bridge steps
  5. build_model_plan                 - build in Creo; verifies volume, bbox, every feature's real
                                        surfaces and the named dimensions; writes a report
  6. snapshot_view                    - look at the result
  7. repair (edit_model_plan + rebuild) until verification passes; close test parts

Parameters (prompt `define_parameters`): explore_part, list_parameters, set_parameters
(create/change, designate for Windchill, drives=[dims] adds '<dim> = <PARAM>' relations),
delete_parameter, edit_relations.

File paths are resolved against the project root (CREO_MCP_SM_ROOT, default:
the current directory). Files are only written inside the project root.
"""
from __future__ import annotations

import json
import math
import os
import re
import threading
from pathlib import Path
from typing import Any, Literal

from mcp.server.mcpserver import Image, MCPServer
from mcp.server.mcpserver.exceptions import ToolError
from pydantic import BaseModel, Field, ValidationError

from .adapters.customer_json import AdapterError, convert_file
from .bridge_client import BridgeClient, BridgeError
from .builder import DIM_DEC_PLACES, PlanError, build, rnd, translate
from .schemas.model_plan import ModelPlan
from .verify import VerifyReport, save as save_verification

INSTRUCTIONS = """\
Tools to rebuild Creo Parametric parts from drawing data. Creo must be running with the
'creo_bridge' auxiliary application started (check with creo_status first).
Model Plans are JSON documents (see get_model_plan_schema): mm, part coordinates
(RIGHT=YZ, TOP=XZ, FRONT=XY), features in build order. Always review a plan's failed checks
and ambiguities before building, and tell the user about the assumptions taken.
Close parts you only built for testing (close_part) - many open windows destabilise Creo.
Parameters drive geometry only through feature dimensions: hand-built sketches (bridge_command)
need named 'dims' (see bridge_command_help), otherwise they are rigid and have none."""

mcp = MCPServer("creo-mcp-sm", instructions=INSTRUCTIONS)

_bridge_lock = threading.Lock()     # creo-bridge serves one client at a time


def project_root() -> Path:
    return Path(os.environ.get("CREO_MCP_SM_ROOT") or os.getcwd()).resolve()


def _in_path(path: str) -> Path:
    p = Path(path)
    p = (p if p.is_absolute() else project_root() / p).resolve()
    if not p.is_file():
        raise ToolError(f"file not found: {p}")
    return p


def _out_path(path: str) -> Path:
    root = project_root()
    p = Path(path)
    p = (p if p.is_absolute() else root / p).resolve()
    if not p.is_relative_to(root):
        raise ToolError(f"refusing to write outside the project root {root}: {p}")
    p.parent.mkdir(parents=True, exist_ok=True)
    return p


def _load_plan(plan_path: str | None, plan_json: str | dict | None) -> ModelPlan:
    if bool(plan_path) == bool(plan_json):
        raise ToolError("pass exactly one of plan_path or plan_json")
    try:
        if plan_path:
            return ModelPlan.model_validate_json(_in_path(plan_path).read_text(encoding="utf-8"))
        if isinstance(plan_json, dict):
            return ModelPlan.model_validate(plan_json)
        return ModelPlan.model_validate_json(plan_json)
    except ValidationError as e:
        raise ToolError(f"invalid Model Plan:\n{e}") from None


def _bridge(fn):
    """Run fn(client) with a short-lived bridge connection (so CLI tools can connect too)."""
    with _bridge_lock:
        try:
            with BridgeClient(timeout=120) as client:
                return fn(client)
        except BridgeError as e:
            raise ToolError(str(e)) from None


# --------------------------------------------------------------------------
# Tools
# --------------------------------------------------------------------------

@mcp.tool()
def creo_status() -> dict[str, Any]:
    """Check that Creo is running with creo_bridge started; returns the bridge version and commands."""
    return _bridge(lambda b: b.call("bridge.ping"))


@mcp.tool()
def get_model_plan_schema() -> dict[str, Any]:
    """JSON Schema of the Model Plan (the feature list build_model_plan accepts)."""
    return ModelPlan.model_json_schema()


@mcp.tool()
def customer_json_to_plan(input_path: str, part_name: str | None = None,
                          save_to: str | None = None) -> dict[str, Any]:
    """Convert a customer feature-list JSON (exported from a 2D drawing) into a Model Plan.

    Returns the plan, the adapter's consistency checks and the ambiguities (assumptions the
    adapter had to make). Saves the plan to save_to (default work/<input name>_model_plan.json).
    """
    src = _in_path(input_path)
    try:
        plan = convert_file(src, part_name=part_name)
    except (AdapterError, ValidationError) as e:
        raise ToolError(f"conversion failed: {e}") from None
    out = _out_path(save_to or f"work/{src.stem}_model_plan.json")
    out.write_text(plan.model_dump_json(indent=2) + "\n", encoding="utf-8")
    return {
        "saved_to": str(out),
        "part_name": plan.part_name,
        "features": [f"{f.id}: {f.type} {f.name}" for f in plan.features],
        "failed_checks": [c.model_dump() for c in plan.failed_checks],
        "checks_passed": sum(c.passed for c in plan.checks),
        "checks_total": len(plan.checks),
        "ambiguities": [a.model_dump() for a in plan.ambiguities],
        "design_intent": [d.model_dump() for d in plan.design_intent],
    }


@mcp.tool()
def check_model_plan(plan_path: str | None = None, plan_json: dict[str, Any] | str | None = None) -> dict[str, Any]:
    """Validate a Model Plan (file or inline JSON) and translate it without touching Creo.

    Returns the bridge steps that build_model_plan would run, plus the analytically expected
    volume and bounding box. Use it after editing a plan.
    """
    plan = _load_plan(plan_path, plan_json)
    try:
        steps, exp = translate(plan)
    except PlanError as e:
        raise ToolError(f"plan not buildable: {e}") from None
    return {
        "part_name": plan.part_name,
        "steps": [f"{s.cmd} - {s.label}" for s in steps],
        "expected_volume": round(exp.volume, 4),
        "expected_bbox": [rnd(exp.bbox_min), rnd(exp.bbox_max)],
        "notes": exp.notes,
        "failed_checks": [c.model_dump() for c in plan.failed_checks],
        "ambiguities": len(plan.ambiguities),
    }


def _compact_step(s: dict[str, Any]) -> dict[str, Any]:
    out = {k: s[k] for k in ("feature", "step", "ok") if k in s}
    if "error" in s:
        out["error"] = s["error"]
    res = s.get("result") or {}
    if "feature_id" in res:
        out["feature_id"] = res["feature_id"]
    if "status" in res:
        out["status"] = res["status"]
    if "sketch" in res:
        out["sketch_max_shift"] = res["sketch"].get("max_point_shift")
    return out


@mcp.tool()
def build_model_plan(plan_path: str | None = None, plan_json: dict[str, Any] | str | None = None,
                     part_name: str | None = None, close_after: bool = False,
                     report_path: str | None = None, dimensioned: bool = True,
                     verify: bool = True) -> dict[str, Any]:
    """Build a Model Plan in the running Creo session and verify it.

    Creates a new part (a unique name is chosen if part_name is taken), runs every step,
    stops at the first failing step, then checks volume and bounding box against the plan.
    close_after=True erases the part afterwards (for test builds). The full report can be
    saved with report_path.

    dimensioned=True gives sketches named design-intent dimensions (e.g. SHAFT_REVOLVE_DIA1,
    RADIAL_M6_1_POS) and mirror relations; a sketch that fails that way is rebuilt rigid.

    verify=True then checks the real B-rep against every plan feature and source parameter
    (cylinders, flats, shoulders, bores, drill points, slot walls) plus the named dimensions,
    and writes work/<part>_verification.md/.json. Ok means build AND verification passed.
    """
    plan = _load_plan(plan_path, plan_json)

    def run(b: BridgeClient):
        rep = build(plan, b, part_name, dimensioned=dimensioned)
        ver = None
        if verify and rep.part and not rep.error:
            try:
                ver = _verify(b, plan, rep.part, dimensioned and not any("rigid fallback" in n for n in rep.notes),
                              rep.checks)
            except BridgeError as e:
                rep.notes.append(f"verification failed to run: {e}")
        if close_after and rep.part:
            try:
                b.call("part.close", part=rep.part)
            except BridgeError as e:
                rep.notes.append(f"close failed: {e}")
        return rep, ver

    rep, ver = _bridge(run)     # step failures are inside the report; only connection errors raise
    if report_path:
        _out_path(report_path).write_text(json.dumps(rep.to_dict(), indent=2) + "\n", encoding="utf-8")
    out = {
        "ok": rep.ok and (ver is None or ver.passed),
        "part": rep.part,
        "closed": bool(close_after and rep.part),
        "seconds": rep.seconds,
        "error": rep.error,
        "checks": rep.checks,
        "dimensions": rep.dimensions,
        "relations": rep.relations,
        "notes": rep.notes,
        "steps": [_compact_step(s) for s in rep.steps],
    }
    if ver is not None:
        out["verification"] = _verification_summary(ver)
    return out


def _verify(b: BridgeClient, plan: ModelPlan, part: str, check_dims: bool,
            build_checks: list[dict] | None = None) -> VerifyReport:
    surfaces = b.call("geometry.surfaces", part=part)["surfaces"]
    dims = b.call("dimension.list", part=part)["dims"] if check_dims else None
    from .verify import verify as run_verify
    ver = run_verify(plan, surfaces, part, dims, build_checks=build_checks)
    base = f"work/{part.lower()}_verification"
    save_verification(ver, _out_path(base + ".json"), _out_path(base + ".md"), f"{plan.part_name} ({part})")
    return ver


def _verification_summary(ver: VerifyReport) -> dict[str, Any]:
    ok, n = ver.counts
    return {"passed": ver.passed, "checks_passed": ok, "checks_total": n,
            "report": f"work/{(ver.part or 'part').lower()}_verification.md",
            "failed": [{"feature": i.feature_id, "check": i.check, "expected": i.expected, "actual": i.actual,
                        "source": i.source_ids} for i in ver.items if not i.passed]}


@mcp.tool()
def verify_part(part: str, plan_path: str | None = None, plan_json: dict[str, Any] | str | None = None,
                check_dims: bool = True) -> dict[str, Any]:
    """Verify an existing part in Creo against a Model Plan (real surfaces + named dimensions).

    Use after manual edits in Creo or to re-check a part. Writes work/<part>_verification.md/.json."""
    plan = _load_plan(plan_path, plan_json)
    return _verification_summary(_bridge(lambda b: _verify(b, plan, part, check_dims)))


@mcp.tool()
def edit_model_plan(plan_path: str, feature_id: str | None = None, changes: dict[str, Any] | None = None,
                    ambiguity_id: str | None = None, resolution: str | None = None,
                    save_to: str | None = None) -> dict[str, Any]:
    """Change a Model Plan file and validate it.

    - feature_id + changes: set fields of that feature, e.g. {"ends": "square"} on a slot,
      {"tip": "flat"} on a hole, {"segments": [...]} on a revolve. Nested values replace whole fields.
    - ambiguity_id + resolution: record the decision taken for an ambiguity (keep the plan
      consistent with it via `changes`).
    Saves to save_to (default: overwrite plan_path) and returns the new feature/ambiguity."""
    src = _in_path(plan_path)
    data = json.loads(src.read_text(encoding="utf-8"))
    out: dict[str, Any] = {}
    if feature_id:
        feat = next((f for f in data["features"] if f["id"] == feature_id), None)
        if feat is None:
            raise ToolError(f"no feature '{feature_id}' (have: {[f['id'] for f in data['features']]})")
        if "id" in (changes or {}) or "type" in (changes or {}):
            raise ToolError("id and type cannot be changed; add a new feature instead")
        feat.update(changes or {})
        out["feature"] = feat
    elif changes:
        raise ToolError("changes need a feature_id")
    if ambiguity_id:
        amb = next((a for a in data.get("ambiguities", []) if a["id"] == ambiguity_id), None)
        if amb is None:
            raise ToolError(f"no ambiguity '{ambiguity_id}'")
        amb["resolution"] = resolution
        out["ambiguity"] = amb
    try:
        plan = ModelPlan.model_validate(data)
        translate(plan)
    except ValidationError as e:
        raise ToolError(f"edit rejected, plan invalid:\n{e}") from None
    except PlanError as e:
        raise ToolError(f"edit rejected, plan not buildable: {e}") from None
    dst = _out_path(save_to) if save_to else src
    if not dst.is_relative_to(project_root()):
        raise ToolError(f"refusing to write outside the project root: {dst}")
    dst.write_text(plan.model_dump_json(indent=2) + "\n", encoding="utf-8")
    out["saved_to"] = str(dst)
    out["open_ambiguities"] = [a.id for a in plan.ambiguities if not a.resolution]
    return out


@mcp.tool()
def snapshot_view(part: str, view: str | None = None) -> Image:
    """Picture of the part as shown in Creo (JPEG). view: a saved view such as FRONT, TOP, RIGHT,
    or omit for the default (isometric) orientation."""
    params = {"part": part, "width_in": 8, "height_in": 5, "dpi": 100}
    if view:
        params["view"] = view

    def shot(b: BridgeClient):
        # hide datum planes for the picture, restore the user's setting afterwards
        old = b.call("session.config", name="display_planes", value="no").get("old_value", "yes")
        try:
            return b.call("view.snapshot", **params)
        finally:
            b.call("session.config", name="display_planes", value=old)

    return Image(path=_bridge(shot)["path"])


@mcp.tool()
def list_features(part: str | None = None) -> dict[str, Any]:
    """List the visible features of a part (default: the active model) with id, name, type, status."""
    return _bridge(lambda b: b.call("part.features", **({"part": part} if part else {})))


@mcp.tool()
def measure_part(part: str | None = None) -> dict[str, Any]:
    """Regenerate a part and return its volume (mm^3) and bounding box (default: the active model)."""
    return _bridge(lambda b: b.call("part.measure", **({"part": part} if part else {})))


@mcp.tool()
def get_selection(dims_of_feature: bool = True) -> dict[str, Any]:
    """What the user has selected in Creo: surfaces (type, radius, diameter of cylinders, area),
    edges (length, radius/diameter of arcs), features, or annotations (dimension, gtol, note...:
    tolerance, gtol frame, designation, references under "annotation"), each with its owning feature.
    dims_of_feature=True also lists the owning feature's dimensions (feature_dims)."""
    return _bridge(lambda b: b.call("selection.get", dims_of_feature=dims_of_feature))


@mcp.tool()
def list_annotations(part: str | None = None, designated_only: bool = False) -> dict[str, Any]:
    """PMI of a part (default: the active model): dimensions with tolerances, geometric
    tolerances (type, value, datums), notes, datum tags... Each has its designation
    (none / designated / control_characteristic) and the features it references.
    designated_only=True keeps only designated annotations."""
    params: dict[str, Any] = {"designated_only": designated_only}
    if part:
        params["part"] = part
    return _bridge(lambda b: b.call("annotation.list", **params))


@mcp.tool()
def close_part(part: str) -> dict[str, Any]:
    """Close the part's window and erase it from the Creo session (unsaved changes are lost)."""
    return _bridge(lambda b: b.call("part.close", part=part))


# --------------------------------------------------------------------------
# Parameters (Windchill attributes, variant drivers)
# --------------------------------------------------------------------------

_PARAM_NAME = re.compile(r"^[A-Za-z][A-Za-z0-9_]{0,30}$")


class ParameterSpec(BaseModel):
    """One parameter to create or change."""
    name: str = Field(description="Creo parameter name: letter first, then letters/digits/_ (max 31). "
                                  "Creo stores it upper case.")
    value: float | int | bool | str | None = Field(
        None, description="New value. Numbers become 'real' unless type says otherwise. Omit to only change "
                          "description/designation.")
    type: Literal["real", "integer", "bool", "string"] | None = Field(
        None, description="Value type, needed for 'integer' (otherwise inferred from value).")
    unit: str | None = Field(None, description="Unit for a NEW real parameter, e.g. 'mm', 'kg', 'deg'. "
                                               "Ignored for existing parameters.")
    description: str | None = Field(None, description="Parameter description shown in Creo.")
    designate: bool | None = Field(
        None, description="True: designate the parameter so it is published to Windchill as an attribute on "
                          "check-in. False: remove the designation. Omit: unchanged.")
    drives: list[str] | None = Field(
        None, description="Dimension symbols (from explore_part, e.g. ['d12'] or ['SHAFT_REVOLVE_DIA1']) this "
                          "parameter drives: adds the relation '<dim> = <NAME>' for each, replacing an existing "
                          "relation that already sets that dimension. Without a value, a new parameter takes the "
                          "dimension's current value (geometry unchanged) and unit mm (deg for angles).")


_ANGLE_DIM = 21           # PRODIMTYPE_ANGLE
_DIM_KINDS = {9: "linear", 3: "radius", 4: "diameter", 21: "angle", 72: "arc_length"}


def _part_args(part: str | None) -> dict[str, Any]:
    return {"part": part} if part else {}


def _relation_lhs(line: str) -> str | None:
    """Left-hand symbol of a simple assignment relation ('d12 = LENGTH' -> 'D12')."""
    m = re.match(r"^\s*([A-Za-z][A-Za-z0-9_:]*)\s*=(?!=)", line)
    return m.group(1).upper() if m else None


def _bind_relations(current: list[str], bindings: list[tuple[str, str]]) -> tuple[list[str], list[str]]:
    """Return (new relations, replaced lines) with '<dim> = <param>' for every binding."""
    dims = {d.upper() for d, _ in bindings}
    replaced = [ln for ln in current if _relation_lhs(ln) in dims]
    kept = [ln for ln in current if _relation_lhs(ln) not in dims]
    return kept + [f"{d} = {p}" for d, p in bindings], replaced


@mcp.tool()
def list_parameters(part: str | None = None) -> dict[str, Any]:
    """List the model parameters of a part (default: the active model): name, type, value, unit,
    description, designated (published to Windchill), and restrictions (allowed_values, range)."""
    res = _bridge(lambda b: b.call("param.list", **_part_args(part)))
    params = res.get("parameters", [])
    return {"part": part, "count": len(params),
            "designated": [p["name"] for p in params if p.get("designated")], "parameters": params}


@mcp.tool()
def set_parameters(parameters: list[ParameterSpec], part: str | None = None,
                   create_missing: bool = True, regenerate: bool = True) -> dict[str, Any]:
    """Create or change several model parameters in one go, then regenerate the part once.

    Each entry: name, value, optional type/unit/description/designate (see ParameterSpec).
    Existing parameters keep their type (real <-> integer is converted); changing the type of a
    parameter needs delete_parameter first. Entries that fail are reported and do not stop the others.
    Use designate=true for parameters that should become Windchill attributes.

    drives=[dim symbols] makes the parameter drive those feature dimensions: the relation
    '<dim> = <NAME>' is added (an existing relation setting that dimension is replaced and
    reported). A new driving parameter without value takes the dimension's current value, so
    the geometry does not change. If the relations fail, the previous relations are restored."""
    bad = [p.name for p in parameters if not _PARAM_NAME.match(p.name)]
    if bad:
        raise ToolError(f"invalid parameter names {bad}: letter first, then letters/digits/_, max 31 chars")
    names = [p.name.upper() for p in parameters]
    dup = sorted({n for n in names if names.count(n) > 1})
    if dup:
        raise ToolError(f"parameters listed twice: {dup}")
    for p in parameters:
        if isinstance(p.value, str) and len(p.value) > 79:
            raise ToolError(f"{p.name}: string values are limited to 79 characters in Creo")
        if p.drives and (p.type in ("string", "bool") or isinstance(p.value, (str, bool))):
            raise ToolError(f"{p.name}: only numeric parameters can drive dimensions")
    driven = [d.upper() for p in parameters for d in (p.drives or [])]
    dup = sorted({d for d in driven if driven.count(d) > 1})
    if dup:
        raise ToolError(f"dimensions driven by more than one parameter: {dup}")

    def run(b: BridgeClient):
        args = _part_args(part)
        bindings: list[tuple[str, str]] = []
        entries = []
        if driven:
            dims = {d["symbol"].upper(): d for d in b.call("dimension.list", **args)["dims"]}
            missing = [d for d in driven if d not in dims]
            if missing:
                raise ToolError(f"dimensions not found: {missing} (see explore_part for the symbols)")
        for p in parameters:
            e = p.model_dump(exclude_none=True, exclude={"drives"})
            if p.drives:
                first = dims[p.drives[0].upper()]
                if p.value is None:
                    e["value"] = first["value"]
                    e.setdefault("type", "real")
                if p.unit is None:
                    e["unit"] = "deg" if first["type"] == _ANGLE_DIM else "mm"
                bindings += [(dims[d.upper()]["symbol"], p.name.upper()) for d in p.drives]
            entries.append(e)
        res = b.call("param.set", params=entries, create=create_missing,
                     regenerate=regenerate and not bindings, **args)
        out: dict[str, Any] = {"failed": res.get("failed", 0), "results": res.get("results", [])}
        if "regenerated" in res:
            out["regenerated"] = res["regenerated"]
        if "regenerate_error" in res:
            out["regenerate_error"] = (f"{res['regenerate_error']} - the new values break the geometry; "
                                       "revert them or fix the relations")
        failed = {r["name"].upper() for r in out["results"] if "error" in r}
        bindings = [bd for bd in bindings if bd[1] not in failed]
        if bindings:
            cur = b.call("part.relations", **args)["relations"]
            new, replaced = _bind_relations(cur, bindings)
            try:
                b.call("part.relations", set=new, **args)       # regenerates
                out["relations_added"] = [f"{d} = {p}" for d, p in bindings]
                out["relations_replaced"] = replaced
                out["regenerated"] = True
            except BridgeError as err:
                try:
                    b.call("part.relations", set=cur, **args)
                    note = "previous relations restored"
                except BridgeError:
                    note = "previous relations NOT restored"
                out["relations_error"] = f"{err} ({note}; parameters were set)"
        out["ok"] = out["failed"] == 0 and "relations_error" not in out and out.get("regenerated", True)
        return out

    return _bridge(run)


@mcp.tool()
def delete_parameter(part: str, name: str) -> dict[str, Any]:
    """Delete a model parameter. Fails if a relation still uses it (remove those lines with
    edit_relations first) or Creo requires it."""
    def run(b: BridgeClient):
        try:
            return b.call("param.delete", part=part, name=name)
        except BridgeError as e:
            word = re.compile(rf"(?<![A-Za-z0-9_]){re.escape(name)}(?![A-Za-z0-9_])", re.IGNORECASE)
            using = [ln for ln in b.call("part.relations", part=part).get("relations", []) if word.search(ln)]
            hint = f"; used by relations {using} - remove them with edit_relations first" if using else ""
            raise ToolError(f"{e}{hint}") from None
    return _bridge(run)


@mcp.tool()
def edit_relations(part: str | None = None, set: list[str] | None = None,
                   append: list[str] | None = None) -> dict[str, Any]:
    """Read the part relations, replace them (set) or add lines (append), then regenerate.

    Relations make parameters drive geometry, e.g. append ["d12 = LENGTH", "SHAFT_DIA = 2*d7"]
    with dimension symbols from explore_part. Pass neither to just read them."""
    if set is not None and append is not None:
        raise ToolError("pass either set or append, not both")

    def run(b: BridgeClient):
        args = _part_args(part)
        cur = b.call("part.relations", **args)["relations"]
        if set is None and append is None:
            return {"relations": cur}
        new = list(set) if set is not None else cur + list(append)
        try:
            res = b.call("part.relations", set=new, **args)
        except BridgeError as e:
            try:
                b.call("part.relations", set=cur, **args)       # restore the working relations
                restored = True
            except BridgeError:
                restored = False
            raise ToolError(f"{e} (previous relations {'restored' if restored else 'NOT restored'})") from None
        return {"relations": res["relations"], "previous": cur}

    return _bridge(run)


@mcp.tool()
def explore_part(part: str | None = None) -> dict[str, Any]:
    """Everything needed to propose parameters for a part, in one call: parameters, features,
    dimensions per feature (symbol + value), relations, volume and bounding box (mm, mm^3).

    Use it to find the dimensions that define the part's size (variant drivers) and the
    information that belongs in Windchill attributes."""
    def run(b: BridgeClient):
        args = _part_args(part)
        feats = b.call("part.features", **args).get("features", [])
        names = {f["id"]: f["name"] for f in feats}
        dims = b.call("dimension.list", **args).get("dims", [])
        meas = b.call("part.measure", **args)
        return {
            "part": part,
            "volume": meas.get("volume"),
            "bbox_min": meas.get("bbox_min"),
            "bbox_max": meas.get("bbox_max"),
            "features": [{"id": f["id"], "name": f["name"], "status": f["status"]} for f in feats],
            "dimensions": [{"symbol": d["symbol"], "value": round(d["value"], 6),
                            "kind": _DIM_KINDS.get(d["type"], "other"),
                            "feature": names.get(d["feature_id"], d["feature_id"])} for d in dims],
            "relations": b.call("part.relations", **args).get("relations", []),
            "parameters": b.call("param.list", **args).get("parameters", []),
        }
    return _bridge(run)


SKETCH_HELP = """\
feature.revolve {part, name, angle=360, cut=false, sketch}
feature.extrude {part, name, depth (total, symmetric about the sketch plane), cut=false, sketch}

sketch = {
  plane: "FRONT" | any datum plane name,
  refs: ["RIGHT", "TOP"]            # optional: two planes perpendicular to the sketch plane
  entities: [                       # 3D points in PART coordinates (mm) lying on the sketch plane
    {type: "centerline", p1, p2},   # revolve: the FIRST centerline is the axis
    {type: "line", p1, p2},
    {type: "arc", start, mid, end},
    {type: "circle", center, radius}],
  solve_mode: "autodim" | "rigid",  # rigid (default without dims) = fixed geometry, NO dimensions:
                                    # nothing a parameter/relation could drive. Use autodim for
                                    # parametric parts (bridge_command sets it when dims are given).
  dec_places: 8,                    # autodim rounds to this; bridge_command defaults it to 8
  dims: [ {type, refs: [{ent: i} | {ref: k}, ...], pt?, place?, value?, diameter?, name?} ]
}

dims: explicit dimensions (autodim adds the rest so the sketch is fully defined).
  Dimension EVERY size that carries design intent: autodim picks the missing ones arbitrarily
  (e.g. a face height instead of the second chamfer leg), and those stay fixed when a driver
  changes, distorting variants. Check the reply's d-symbols with value != 0 for such leftovers.
  refs: {ent: i} = entities[i]; {ref: k} = k-th sketch reference (from refs, projected);
        each ref may carry pt: whole (default) | start | end | center
  type:
    line_line      distance between two parallel lines (or angle if not parallel)
                   - revolve diameter: [{ent: <cylinder line>}, {ent: <centerline>}], diameter: true
                   - length: [{ent: <end face line>}, {ent: <start face line>}]
    line_point     line to a point: [{ent: line}, {ent: other, pt: "start"}]
    pnt_pnt / pnt_pnt_horiz / pnt_pnt_vert   two points, e.g. a chamfer leg:
                   [{ent: 3, pt: "start"}, {ent: 3, pt: "end"}]
    rad, dia       radius / diameter of an arc or circle: [{ent: i}]
    lines_angle    angle between two lines: [{ent: a}, {ent: b}]
    arc_angle, line_aoc, dia_linear, line   (rarely needed)
  place:   [x,y,z] where the dimension text goes (optional)
  value:   value to set; omit to measure it from the geometry
  name:    (bridge_command only) rename the created dimension, e.g. "SLEEVE_OD", so set_parameters
           drives=["SLEEVE_OD"] can bind a parameter to it. Uppercase, max 31 chars.
           Matched by value (computed for line_line/rad/dia/pnt_pnt, else give 'value').

The reply lists the feature's dims (symbol, value) and 'named' {name: old symbol}. Then:
set_parameters(parameters=[{name: "OD", drives: ["SLEEVE_OD"]}]) adds 'SLEEVE_OD = OD'.
A radius dim can be driven with edit_relations, e.g. append ["SLEEVE_R = OD/2"].
"""

COMMAND_HELP = {
    "feature.revolve": SKETCH_HELP, "feature.extrude": SKETCH_HELP,
    "datum.offset_plane": "datum.offset_plane {part, ref: plane name, distance (signed, mm), name}",
    "dimension.list": "dimension.list {part, feature_id?} -> dims [{symbol, value, type, feature_id}]",
    "dimension.set": "dimension.set {part, symbol, value?, rename?} - change and/or rename a dimension "
                     "(regenerates when the value changes)",
    "part.relations": "part.relations {part, set?: [lines]} - prefer the edit_relations tool",
    "param.set": "param.set {part, params: [{name, value, type?, unit?, description?, designate?}], create, "
                 "regenerate} - prefer the set_parameters tool",
}


@mcp.tool()
def bridge_command_help(cmd: str | None = None) -> str:
    """Formats of raw creo-bridge commands for bridge_command, incl. how to give sketches named
    dimensions (needed before parameters can drive a hand-built feature). cmd: e.g. feature.revolve."""
    if cmd is None:
        return "Documented: " + ", ".join(COMMAND_HELP) + "\n\n" + SKETCH_HELP
    if cmd not in COMMAND_HELP:
        raise ToolError(f"no help for '{cmd}'; documented: {sorted(COMMAND_HELP)} (creo_status lists all commands)")
    return COMMAND_HELP[cmd]


def _pt(e: dict, which: str) -> list[float] | None:
    keys = {"line": {"start": "p1", "end": "p2"}, "centerline": {"start": "p1", "end": "p2"},
            "arc": {"start": "start", "end": "end"}, "circle": {"center": "center"}}
    k = keys.get(e.get("type"), {}).get(which)
    return e.get(k) if k else (e.get("center") if which == "center" else None)


def _arc_radius(a, b, c) -> float | None:
    ab, bc, ca = (math.dist(a, b), math.dist(b, c), math.dist(c, a))
    u = [b[i] - a[i] for i in range(3)]
    w = [c[i] - a[i] for i in range(3)]
    cr = [u[1] * w[2] - u[2] * w[1], u[2] * w[0] - u[0] * w[2], u[0] * w[1] - u[1] * w[0]]
    area2 = math.sqrt(sum(x * x for x in cr))
    return ab * bc * ca / (2 * area2) if area2 > 1e-12 else None


def _dim_value(d: dict, ents: list[dict]) -> float | None:
    """Expected value of an explicit sketch dim (for naming), from 'value' or the geometry."""
    if isinstance(d.get("value"), (int, float)):
        return float(d["value"])
    refs = d.get("refs") or []
    if any("ent" not in r or not 0 <= r["ent"] < len(ents) for r in refs):
        return None
    es = [ents[r["ent"]] for r in refs]
    t = d.get("type")
    try:
        if t in ("rad", "dia") and len(es) == 1:
            e = es[0]
            r = e.get("radius") if e["type"] == "circle" else (
                _arc_radius(e["start"], e["mid"], e["end"]) if e["type"] == "arc" else None)
            return None if r is None else (r if t == "rad" else 2 * r)
        if t == "line_line" and len(es) == 2 and all(e["type"] in ("line", "centerline") for e in es):
            a1, a2 = es[0]["p1"], es[0]["p2"]
            b1, b2 = es[1]["p1"], es[1]["p2"]
            u = [a2[i] - a1[i] for i in range(3)]
            w = [b2[i] - b1[i] for i in range(3)]
            nu = math.sqrt(sum(x * x for x in u))
            cr = [u[1] * w[2] - u[2] * w[1], u[2] * w[0] - u[0] * w[2], u[0] * w[1] - u[1] * w[0]]
            if math.sqrt(sum(x * x for x in cr)) > 1e-9 * nu * math.sqrt(sum(x * x for x in w)):
                return None                                     # not parallel: an angle
            q = [b1[i] - a1[i] for i in range(3)]
            c2 = [q[1] * u[2] - q[2] * u[1], q[2] * u[0] - q[0] * u[2], q[0] * u[1] - q[1] * u[0]]
            dist = math.sqrt(sum(x * x for x in c2)) / nu
            return 2 * dist if d.get("diameter") else dist
        if t == "pnt_pnt" and len(refs) == 2:
            p = [_pt(e, r.get("pt", "start")) for e, r in zip(es, refs)]
            return math.dist(*p) if all(p) else None
    except (KeyError, TypeError, ZeroDivisionError):
        return None
    return None


@mcp.tool()
def bridge_command(cmd: str, params: dict[str, Any] | None = None) -> dict[str, Any]:
    """Advanced: send one raw creo-bridge command (see creo_status for the list and
    bridge_command_help for formats), e.g. datum.offset_plane {part, ref, distance, name} or
    feature.extrude {part, name, depth, cut, sketch}. Returns the full reply including diagnostics
    of failed sketches.

    For feature.revolve / feature.extrude: give the sketch 'dims' (each may carry a 'name') so the
    feature gets dimensions parameters can drive - without dims a sketch is rigid and has none.
    With dims, solve_mode defaults to autodim and dec_places to 8; named dims are renamed and
    reported under 'named'."""
    params = dict(params or {})
    names: list[tuple[float | None, str]] = []
    sk = params.get("sketch")
    if cmd in ("feature.revolve", "feature.extrude") and isinstance(sk, dict) and sk.get("dims"):
        sk = dict(sk)
        sk.setdefault("solve_mode", "autodim")
        sk.setdefault("dec_places", DIM_DEC_PLACES)
        dims = []
        for d in sk["dims"]:
            d = dict(d)
            nm = d.pop("name", None)
            if nm:
                if not _PARAM_NAME.match(nm):
                    raise ToolError(f"dimension name '{nm}': letter first, then letters/digits/_, max 31 chars")
                names.append((_dim_value(d, sk.get("entities") or []), nm.upper()))
            dims.append(d)
        sk["dims"] = dims
        params["sketch"] = sk

    def run(b: BridgeClient):
        reply = b.call_raw(cmd, **params)
        if not (names and reply.get("ok")):
            return reply
        res = reply["result"]
        pool = list(res.get("dims", []))
        named, notes = {}, []
        for value, nm in names:
            hit = None if value is None else next((d for d in pool if abs(d["value"] - value) < 1e-6), None)
            if hit is None:
                notes.append(f"{nm}: no feature dimension with value {value} - give the dim a 'value'"
                             if value is not None else f"{nm}: value unknown - give the dim a 'value' to name it")
                continue
            pool.remove(hit)
            try:
                b.call("dimension.set", part=params.get("part"), symbol=hit["symbol"], rename=nm)
                named[nm] = hit["symbol"]
                hit["symbol"] = nm
            except BridgeError as e:
                notes.append(f"rename {hit['symbol']} -> {nm} failed: {e}")
        res["named"] = named
        if notes:
            res["naming_notes"] = notes
        return reply

    return _bridge(run)


@mcp.resource("creo://schemas/model-plan", mime_type="application/json",
              description="JSON Schema of the Model Plan")
def model_plan_schema_resource() -> str:
    return json.dumps(ModelPlan.model_json_schema(), indent=2)


REBUILD_PROMPT = """\
Rebuild the part described in {input_path} in Creo and prove it matches the source.

1. creo_status - stop and tell the user if creo_bridge is not reachable.
2. customer_json_to_plan(input_path="{input_path}"). Report failed checks. A failed consistency
   check means the source contradicts itself: ask the user before building.
3. Show the user the ambiguities as a short list (question + assumption taken). Ask which
   assumptions to change. Apply answers with edit_model_plan (changes on the feature, and
   ambiguity_id + resolution to record the decision). Unanswered ones keep their assumption -
   say so.
4. check_model_plan on the saved plan; sanity-check the expected volume and bounding box
   against the source (overall length, largest diameter).
5. build_model_plan(plan_path=..., part_name=...). It verifies volume, bounding box, every
   feature's real surfaces and the named dimensions.
6. If verification fails: read the failed items (feature, check, expected vs actual, source
   ids). Decide whether the plan is wrong (fix it with edit_model_plan) or the build is wrong
   (report it - do not hide it by loosening the plan). Close the failed part (close_part) and
   rebuild. Stop after 3 attempts and report what still fails.
7. snapshot_view(part) and look at it: does the shape match the source description?
8. Report to the user: part name, verification result (n of m checks), the report file,
   named dimensions, decisions taken, assumptions still open, and anything not modeled
   (e.g. cosmetic threads, chamfers missing from the source).
"""


@mcp.prompt(description="Full workflow: customer feature-list JSON -> verified Creo part")
def rebuild_part(input_path: str) -> str:
    return REBUILD_PROMPT.format(input_path=input_path)


PARAMETERS_PROMPT = """\
Help the user define the parameters of the Creo part {part}: Windchill attributes and the
drivers for variants of this part. Work in a conversation; change nothing without agreement.

1. creo_status, then explore_part(part="{part}"). Look at it (snapshot_view if helpful) and
   say in one or two sentences what kind of part it is.
2. Propose parameters in two groups, as a short table each (name, type, value, unit, why):
   a) Windchill attributes (designate=true): descriptive data a PDM user searches or a BOM
      shows, e.g. DESCRIPTION, MATERIAL, a size designation such as NOMINAL_SIZE = "D20x150",
      surface treatment, standard/norm reference. Use strings for text, real with a unit for
      quantities. Ask the user for their company's attribute names - designated Creo
      parameters only reach Windchill when an attribute with the same name and a compatible
      type exists on the Windchill part type. Never touch PTC_* or other system parameters.
   b) Variant drivers: the few dimensions that define the part's size (overall length,
      main diameters, bore, hole pattern), as real parameters with unit, each with
      drives=[dimension symbols] from explore_part. Prefer the named dimensions; one driver
      may drive several dimensions that must stay equal (mirror/symmetry). Point out
      dimensions that should follow a driver by formula instead (e.g. a chamfer = 0.1*DIA)
      and offer those as relations via edit_relations.
      If a feature has no usable dimensions (only d-symbols with value 0, or none - a rigid
      sketch), tell the user; it must be recreated with named sketch dims (bridge_command_help
      "feature.revolve") before a parameter can drive it.
   Names: upper case, letters/digits/_, max 31 characters, meaningful (SHAFT_LENGTH, not P1).
3. Let the user pick, rename and add. Then set_parameters with the agreed list (drivers
   without a value keep the current geometry). Report relations_added and any
   relations_replaced (an earlier relation set that dimension - e.g. a mirror relation).
4. Prove the variant drivers work: change one driver to a clearly different value with
   set_parameters, measure_part (bbox/volume must change as expected), then set it back.
   Report anything that failed to regenerate.
5. Summarise: list_parameters, which ones are designated (Windchill), which drive geometry,
   and next steps (e.g. a family table of variants, mapping in Windchill).
"""


@mcp.prompt(description="Explore and set up part parameters: Windchill attributes and variant drivers")
def define_parameters(part: str) -> str:
    return PARAMETERS_PROMPT.format(part=part)


def main() -> None:
    mcp.run("stdio")


if __name__ == "__main__":
    main()
