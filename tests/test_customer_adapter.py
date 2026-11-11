"""Tests for the customer feature-list adapter (synthetic fixture; customer file optional)."""
import copy
import json
from pathlib import Path

import pytest

from creo_mcp_sm.adapters.customer_json import AdapterError, convert, convert_file, creo_name, main
from creo_mcp_sm.schemas import ModelPlan

HERE = Path(__file__).parent
SAMPLE = HERE / "fixtures" / "sample_shaft.json"
CUSTOMER = HERE.parent / "input" / "input_KHS.json"   # git-ignored, may be absent


@pytest.fixture
def data():
    return json.loads(SAMPLE.read_text(encoding="utf-8"))


def by_id(plan, fid):
    return next(f for f in plan.features if f.id == fid)


# ---- happy path -----------------------------------------------------------

def test_sample_converts_with_all_checks_passing(data):
    plan = convert(data, file="sample_shaft.json")
    assert plan.failed_checks == []
    assert plan.part_name == "SAMPLE-0001"
    assert [f.type for f in plan.features] == [
        "stepped_revolve", "polygon_extrude", "hole", "hole", "hole", "slot_cut"]


def test_revolve_covers_whole_shaft_and_fills_hex(data):
    rev = by_id(convert(data), "shaft_revolve")
    segs = [(s.start, s.end, s.radius, s.fill) for s in rev.segments]
    assert segs == [(0, 20, 10, False), (20, 120, pytest.approx(10.8), True), (120, 160, 8, False)]


def test_hex_flat_faces_plus_z(data):
    hexf = by_id(convert(data), "hex_body")
    assert hexf.flat_normal == pytest.approx([0, 0, 1])
    assert (hexf.start, hexf.end, hexf.across_flats, hexf.sides) == (20, 120, 24, 6)


def test_tapped_hole_merged_with_drill_extension(data):
    plan = convert(data)
    h = by_id(plan, "radial_m5_a")
    assert h.kind == "tapped"
    assert h.diameter == pytest.approx(4.2)
    assert h.depth == pytest.approx(10)          # 8 thread + 2 extension
    assert h.thread.designation == "M5" and h.thread.pitch == 0.8 and h.thread.depth == 8
    assert h.source_ids == ["radial_m5_a", "radial_m5_a_drill_extension"]
    assert not any(f.id.endswith("drill_extension") for f in plan.features)


def test_axial_hole_without_extension_is_flagged(data):
    plan = convert(data)
    h = by_id(plan, "end_axial_m6")
    assert h.depth == 12 and h.direction == [-1, 0, 0]
    assert any(a.id == "drill_depth_end_axial_m6" for a in plan.ambiguities)


def test_keyway_becomes_centred_slot(data):
    plan = convert(data)
    s = by_id(plan, "right_keyway")
    assert (s.length, s.width, s.depth, s.ends) == (25, 5, 3, "rounded")
    assert s.depth_direction == [0, 0, -1]
    origin_amb = next(a for a in plan.ambiguities if a.id == "slot_origin_right_keyway")
    assert "run past" in origin_amb.assumption


def test_mirror_pair_detected(data):
    plan = convert(data)
    assert len(plan.design_intent) == 1
    d = plan.design_intent[0]
    assert d.feature_ids == ["radial_m5_a", "radial_m5_b"]
    assert d.plane_point == pytest.approx([70, 0, 0])


def test_plan_roundtrips_through_json(data):
    plan = convert(data)
    again = ModelPlan.model_validate_json(plan.model_dump_json())
    assert again == plan


# ---- problems the checks must catch ---------------------------------------

def test_gap_in_body_fails_continuity(data):
    bad = copy.deepcopy(data)
    bad["features"][1]["parameters"]["origin_x"] = 121       # right journal no longer touches hex
    plan = convert(bad)
    assert "body_continuous" in [c.name for c in plan.failed_checks]


def test_wrong_tap_drill_fails(data):
    bad = copy.deepcopy(data)
    for f in bad["features"]:
        if f["id"].startswith("radial_m5_a"):
            f["parameters"]["radius"] = 2.5
    plan = convert(bad)
    assert "tap_drill_radial_m5_a" in [c.name for c in plan.failed_checks]


def test_hole_not_on_surface_fails(data):
    bad = copy.deepcopy(data)
    bad["features"][2]["parameters"]["origin_z"] = 13
    bad["features"][3]["parameters"]["origin_z"] = 5
    plan = convert(bad)
    assert "hole_entry_radial_m5_a" in [c.name for c in plan.failed_checks]


def test_hole_breaking_through_fails(data):
    bad = copy.deepcopy(data)
    bad["features"][3]["parameters"]["depth"] = 30           # extension goes out the bottom
    plan = convert(bad)
    assert "hole_inside_radial_m5_a" in [c.name for c in plan.failed_checks]


def test_unsupported_kind_is_rejected(data):
    bad = copy.deepcopy(data)
    bad["features"].append({"id": "x", "kind": "spline_sweep", "parameters": {}})
    with pytest.raises(AdapterError, match="unsupported feature kinds"):
        convert(bad)


def test_non_mm_units_rejected(data):
    bad = dict(data, units="inch")
    with pytest.raises(AdapterError, match="units"):
        convert(bad)


def test_unknown_thread_rejected(data):
    bad = copy.deepcopy(data)
    bad["features"][2]["parameters"]["thread_designation"] = "M5x0.5"
    with pytest.raises(AdapterError, match="thread"):
        convert(bad)


def test_creo_name():
    assert creo_name("radial_m6_1") == "RADIAL_M6_1"
    assert creo_name("1st-hole") == "F_1ST_HOLE"
    assert len(creo_name("x" * 50)) == 31


# ---- CLI ------------------------------------------------------------------

def test_cli_writes_plan(tmp_path, capsys):
    out = tmp_path / "plan.json"
    rc = main([str(SAMPLE), "-o", str(out)])
    assert rc == 0
    plan = ModelPlan.model_validate_json(out.read_text(encoding="utf-8"))
    assert len(plan.features) == 6
    assert "Checks: " in capsys.readouterr().out


# ---- customer file (only when present locally) ----------------------------

@pytest.mark.skipif(not CUSTOMER.exists(), reason="customer file not present (git-ignored)")
def test_customer_file_converts_cleanly():
    plan = convert_file(CUSTOMER)
    assert plan.failed_checks == []
    assert sum(f.type == "hole" for f in plan.features) >= 1
