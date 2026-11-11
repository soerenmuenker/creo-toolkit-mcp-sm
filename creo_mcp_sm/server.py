"""creo-mcp-sm: MCP server that lets an AI rebuild Creo parts through creo-bridge.

Run over stdio (Claude Code / Desktop start it via .mcp.json):

    creo-mcp-sm            # or: python -m creo_mcp_sm.server

Typical flow for the AI:
  1. creo_status                      - is Creo running with creo_bridge started?
  2. customer_json_to_plan            - customer feature-list JSON -> Model Plan (+ checks, ambiguities)
  3. check_model_plan                 - validate a (possibly edited) plan, show the bridge steps
  4. build_model_plan                 - build it in Creo, verify volume + bounding box
  5. list_features / measure_part     - inspect; close_part to clean up test parts

File paths are resolved against the project root (CREO_MCP_SM_ROOT, default:
the current directory). Files are only written inside the project root.
"""
from __future__ import annotations

import json
import os
import threading
from pathlib import Path
from typing import Any

from mcp.server.mcpserver import MCPServer
from mcp.server.mcpserver.exceptions import ToolError
from pydantic import ValidationError

from .adapters.customer_json import AdapterError, convert_file
from .bridge_client import BridgeClient, BridgeError
from .builder import PlanError, build, rnd, translate
from .schemas.model_plan import ModelPlan

INSTRUCTIONS = """\
Tools to rebuild Creo Parametric parts from drawing data. Creo must be running with the
'creo_bridge' auxiliary application started (check with creo_status first).
Model Plans are JSON documents (see get_model_plan_schema): mm, part coordinates
(RIGHT=YZ, TOP=XZ, FRONT=XY), features in build order. Always review a plan's failed checks
and ambiguities before building, and tell the user about the assumptions taken.
Close parts you only built for testing (close_part) - many open windows destabilise Creo."""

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
                     report_path: str | None = None, dimensioned: bool = True) -> dict[str, Any]:
    """Build a Model Plan in the running Creo session and verify it.

    Creates a new part (a unique name is chosen if part_name is taken), runs every step,
    stops at the first failing step, then checks volume and bounding box against the plan.
    close_after=True erases the part afterwards (for test builds). The full report can be
    saved with report_path.

    dimensioned=True gives sketches named design-intent dimensions (e.g. SHAFT_REVOLVE_DIA1,
    RADIAL_M6_1_POS) and mirror relations; a sketch that fails that way is rebuilt rigid.
    """
    plan = _load_plan(plan_path, plan_json)

    def run(b: BridgeClient):
        rep = build(plan, b, part_name, dimensioned=dimensioned)
        if close_after and rep.part:
            try:
                b.call("part.close", part=rep.part)
            except BridgeError as e:
                rep.notes.append(f"close failed: {e}")
        return rep

    rep = _bridge(run)     # step failures are inside the report; only connection errors raise
    if report_path:
        _out_path(report_path).write_text(json.dumps(rep.to_dict(), indent=2) + "\n", encoding="utf-8")
    return {
        "ok": rep.ok,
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


@mcp.tool()
def list_features(part: str | None = None) -> dict[str, Any]:
    """List the visible features of a part (default: the active model) with id, name, type, status."""
    return _bridge(lambda b: b.call("part.features", **({"part": part} if part else {})))


@mcp.tool()
def measure_part(part: str | None = None) -> dict[str, Any]:
    """Regenerate a part and return its volume (mm^3) and bounding box (default: the active model)."""
    return _bridge(lambda b: b.call("part.measure", **({"part": part} if part else {})))


@mcp.tool()
def close_part(part: str) -> dict[str, Any]:
    """Close the part's window and erase it from the Creo session (unsaved changes are lost)."""
    return _bridge(lambda b: b.call("part.close", part=part))


@mcp.tool()
def bridge_command(cmd: str, params: dict[str, Any] | None = None) -> dict[str, Any]:
    """Advanced: send one raw creo-bridge command (see creo_status for the list), e.g.
    datum.offset_plane {part, ref, distance, name} or feature.extrude {part, name, depth, cut, sketch}.
    Returns the full reply including diagnostics of failed sketches."""
    return _bridge(lambda b: b.call_raw(cmd, **(params or {})))


@mcp.resource("creo://schemas/model-plan", mime_type="application/json",
              description="JSON Schema of the Model Plan")
def model_plan_schema_resource() -> str:
    return json.dumps(ModelPlan.model_json_schema(), indent=2)


def main() -> None:
    mcp.run("stdio")


if __name__ == "__main__":
    main()
