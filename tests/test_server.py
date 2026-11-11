"""creo-mcp-sm MCP server, tested in-process (no Creo needed)."""
import asyncio
import json
import shutil
from pathlib import Path

import pytest
from mcp import Client

from creo_mcp_sm.server import mcp

FIXTURE = Path(__file__).parent / "fixtures" / "sample_shaft.json"


@pytest.fixture()
def root(tmp_path, monkeypatch):
    monkeypatch.setenv("CREO_MCP_SM_ROOT", str(tmp_path))
    monkeypatch.setenv("CREO_BRIDGE_PORT", "47999")      # nothing listens there
    shutil.copy(FIXTURE, tmp_path / "shaft.json")
    return tmp_path


def call(name, args=None):
    async def go():
        async with Client(mcp) as c:
            return await c.call_tool(name, args or {})
    return asyncio.run(go())


def payload(res):
    assert not res.is_error, res.content
    if res.structured_content is not None:
        sc = res.structured_content
        return sc.get("result", sc) if set(sc) == {"result"} else sc
    return json.loads(res.content[0].text)


def test_tools_listed():
    async def go():
        async with Client(mcp) as c:
            return {t.name for t in (await c.list_tools()).tools}
    names = asyncio.run(go())
    assert {"creo_status", "customer_json_to_plan", "check_model_plan", "build_model_plan",
            "list_features", "measure_part", "close_part", "bridge_command",
            "get_model_plan_schema", "verify_part", "edit_model_plan", "snapshot_view"} <= names


def test_convert_then_check(root):
    out = payload(call("customer_json_to_plan", {"input_path": "shaft.json"}))
    saved = Path(out["saved_to"])
    assert saved.is_file() and saved.parent == root / "work"
    assert out["checks_passed"] == out["checks_total"]

    chk = payload(call("check_model_plan", {"plan_path": "work/shaft_model_plan.json"}))
    assert chk["expected_volume"] > 0
    assert any("feature.revolve" in s for s in chk["steps"])


def test_inline_plan_and_validation_error(root):
    payload(call("customer_json_to_plan", {"input_path": "shaft.json"}))
    plan = (root / "work" / "shaft_model_plan.json").read_text(encoding="utf-8")
    assert payload(call("check_model_plan", {"plan_json": plan}))["steps"]

    bad = json.loads(plan)
    bad["features"][0]["name"] = "lower case"
    res = call("check_model_plan", {"plan_json": json.dumps(bad)})
    assert res.is_error and "invalid Model Plan" in res.content[0].text


def test_refuses_writing_outside_root(root):
    res = call("customer_json_to_plan", {"input_path": "shaft.json", "save_to": "../escape.json"})
    assert res.is_error and "outside the project root" in res.content[0].text


def test_status_without_bridge(root):
    res = call("creo_status")
    assert res.is_error and "no creo-bridge listening" in res.content[0].text


def test_edit_model_plan(root):
    payload(call("customer_json_to_plan", {"input_path": "shaft.json"}))
    plan = json.loads((root / "work" / "shaft_model_plan.json").read_text(encoding="utf-8"))
    slot = next(f for f in plan["features"] if f["type"] == "slot_cut")
    amb = plan["ambiguities"][0]["id"]
    out = payload(call("edit_model_plan", {"plan_path": "work/shaft_model_plan.json", "feature_id": slot["id"],
                                           "changes": {"ends": "square"}, "ambiguity_id": amb,
                                           "resolution": "user: square ends"}))
    assert out["feature"]["ends"] == "square" and amb not in out["open_ambiguities"]
    saved = json.loads((root / "work" / "shaft_model_plan.json").read_text(encoding="utf-8"))
    assert next(f for f in saved["features"] if f["id"] == slot["id"])["ends"] == "square"

    res = call("edit_model_plan", {"plan_path": "work/shaft_model_plan.json", "feature_id": slot["id"],
                                   "changes": {"width": -1}})
    assert res.is_error and "invalid" in res.content[0].text
    res = call("edit_model_plan", {"plan_path": "work/shaft_model_plan.json", "feature_id": "nope", "changes": {}})
    assert res.is_error and "no feature" in res.content[0].text


def test_rebuild_prompt():
    async def go():
        async with Client(mcp) as c:
            names = [p.name for p in (await c.list_prompts()).prompts]
            text = (await c.get_prompt("rebuild_part", {"input_path": "input/x.json"})).messages[0].content.text
            return names, text
    names, text = asyncio.run(go())
    assert "rebuild_part" in names
    assert "input/x.json" in text and "build_model_plan" in text and "edit_model_plan" in text
