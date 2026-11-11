"""Tests for plan -> bridge-step translation and the build loop (no Creo needed)."""
import json
import math
from pathlib import Path

import pytest

from creo_mcp_sm.adapters.customer_json import convert
from creo_mcp_sm.bridge_client import BridgeError
from creo_mcp_sm.builder import DEFAULT_PLANES, PlanError, build, translate
from creo_mcp_sm.schemas.model_plan import Hole, ModelPlan, SourceInfo, SteppedRevolve, RevolveSegment

SAMPLE = Path(__file__).parent / "fixtures" / "sample_shaft.json"


@pytest.fixture
def plan():
    return convert(json.loads(SAMPLE.read_text(encoding="utf-8")))


def sketch_points(step):
    for e in step.params["sketch"]["entities"]:
        for k in ("p1", "p2", "start", "mid", "end", "center"):
            if k in e:
                yield e[k]


def step_of(steps, feature_id, cmd):
    return next(s for s in steps if s.feature_id == feature_id and s.cmd == cmd)


def plane_of(step, steps):
    """(origin, normal) of the step's sketch plane: default plane or a datum created earlier."""
    name = step.params["sketch"]["plane"]
    if name in DEFAULT_PLANES:
        return (0, 0, 0), DEFAULT_PLANES[name]
    dtm = next(s for s in steps if s.cmd == "datum.offset_plane" and s.params["name"] == name)
    n = DEFAULT_PLANES[dtm.params["ref"]]
    d = dtm.params["distance"]
    return (n[0] * d, n[1] * d, n[2] * d), n


def test_step_sequence(plan):
    steps, _ = translate(plan)
    assert [(s.feature_id, s.cmd) for s in steps] == [
        ("shaft_revolve", "datum.offset_plane"), ("shaft_revolve", "feature.revolve"),
        ("hex_body", "datum.offset_plane"), ("hex_body", "feature.extrude"),
        ("radial_m5_a", "feature.revolve"), ("radial_m5_b", "feature.revolve"),
        ("end_axial_m6", "feature.revolve"),
        ("right_keyway", "datum.offset_plane"), ("right_keyway", "feature.extrude"),
    ]


def test_all_sketch_points_lie_on_their_plane(plan):
    steps, _ = translate(plan)
    for s in steps:
        if "sketch" not in s.params:
            continue
        o, n = plane_of(s, steps)
        for p in sketch_points(s):
            assert abs(sum((p[i] - o[i]) * n[i] for i in range(3))) < 1e-9, (s.label, p)


def test_revolve_profile_is_closed_and_merges_collinear(plan):
    steps, _ = translate(plan)
    rev = step_of(steps, "shaft_revolve", "feature.revolve")
    ents = rev.params["sketch"]["entities"]
    assert ents[0]["type"] == "centerline"
    lines = ents[1:]
    for a, b in zip(lines, lines[1:] + lines[:1]):
        assert a["p2"] == b["p1"]
    # 3 steps -> axis, 3 tops, 2 risers + 2 end faces = 8 lines
    assert len(lines) == 8


def test_hex_datum_at_mid_length_and_symmetric_depth(plan):
    steps, _ = translate(plan)
    dtm, ext = step_of(steps, "hex_body", "datum.offset_plane"), step_of(steps, "hex_body", "feature.extrude")
    assert dtm.params == {"ref": "RIGHT", "distance": 70.0, "name": "HEX_BODY_MID"}
    assert ext.params["depth"] == 100
    assert len(ext.params["sketch"]["entities"]) == 6
    zs = sorted({round(p[2], 9) for p in sketch_points(ext)})
    assert zs[0] == pytest.approx(-12) and zs[-1] == pytest.approx(12)   # flats at +-AF/2 in Z


def test_hole_is_revolve_cut_with_drill_tip(plan):
    steps, _ = translate(plan)
    h = step_of(steps, "radial_m5_a", "feature.revolve")
    assert h.params["cut"] is True and h.params["sketch"]["plane"] == "TOP"
    pts = list(sketch_points(h))
    zs = [p[2] for p in pts]
    tip = 2.1 / math.tan(math.radians(59))
    assert max(zs) == pytest.approx(13)                 # 1 mm above the flat at z = 12
    assert min(zs) == pytest.approx(12 - 10 - tip)      # drill depth 10 + 118 deg point


def test_slot_plane_and_depth(plan):
    steps, _ = translate(plan)
    dtm, cut = step_of(steps, "right_keyway", "datum.offset_plane"), step_of(steps, "right_keyway", "feature.extrude")
    assert dtm.params["ref"] == "FRONT"
    assert dtm.params["distance"] == pytest.approx(8 - (3 - 1) / 2)       # mid of z in [5, 9]
    assert cut.params["depth"] == pytest.approx(4) and cut.params["cut"] is True
    assert [e["type"] for e in cut.params["sketch"]["entities"]] == ["line", "arc", "line", "arc"]


def test_expected_volume_and_bbox(plan):
    _, exp = translate(plan)
    af = 24
    hex_area = 0.5 * 6 * (af / 2 / math.cos(math.pi / 6)) ** 2 * math.sin(math.pi / 3)
    body = math.pi * 10 ** 2 * 20 + hex_area * 100 + math.pi * 8 ** 2 * 40
    tip5 = 2.1 / math.tan(math.radians(59))
    tip6 = 2.5 / math.tan(math.radians(59))
    holes = 2 * (math.pi * 2.1 ** 2 * 10 + math.pi * 2.1 ** 2 * tip5 / 3) \
        + (math.pi * 2.5 ** 2 * 12 + math.pi * 2.5 ** 2 * tip6 / 3)
    assert exp.volume < body - holes                     # keyway removes something
    assert exp.volume > body - holes - 25 * 5 * 3        # ...but less than a flat-topped slot
    circum = 12 / math.cos(math.pi / 6)
    assert exp.bbox_min == pytest.approx([0, -circum, -12])
    assert exp.bbox_max == pytest.approx([160, circum, 12])


def test_sketch_refs_avoid_geometry(plan):
    """The rigid-solve csys sits where the two sketch refs cross; that point must
    not be a sketch vertex. The shaft profile starts at the origin -> helper datum."""
    steps, _ = translate(plan)
    helper = step_of(steps, "shaft_revolve", "datum.offset_plane")
    rev = step_of(steps, "shaft_revolve", "feature.revolve")
    assert helper.params == {"ref": "RIGHT", "distance": -10.0, "name": "SHAFT_REVOLVE_SKREF"}
    assert rev.params["sketch"]["refs"] == ["SHAFT_REVOLVE_SKREF", "TOP"]
    hole = step_of(steps, "radial_m5_a", "feature.revolve")
    assert hole.params["sketch"]["refs"] == ["RIGHT", "FRONT"]     # origin is clear here
    for s in steps:
        if "sketch" in s.params:
            assert len(s.params["sketch"]["refs"]) == 2


def test_unsupported_hole_placement_raises():
    plan = ModelPlan(part_name="X", source=SourceInfo(format="test"), features=[
        SteppedRevolve(id="r", name="R", axis_origin=[0, 0, 0], axis_direction=[1, 0, 0],
                       segments=[RevolveSegment(start=0, end=10, radius=5)]),
        Hole(id="h", name="H", kind="simple", entry_point=[5, 3, 4], direction=[0, -3, -4],
             diameter=1, depth=2)])
    with pytest.raises(PlanError, match="no default datum plane"):
        translate(plan)


# ---- build loop against a fake bridge -----------------------------------

class FakeBridge:
    def __init__(self, volume, bbox_min, bbox_max, fail_on=None):
        self.calls = []
        self.volume, self.bbox_min, self.bbox_max, self.fail_on = volume, bbox_min, bbox_max, fail_on

    def call(self, cmd, **params):
        self.calls.append((cmd, params))
        if cmd == self.fail_on:
            raise BridgeError(cmd, "boom", "PRO_TK_GENERAL_ERROR")
        if cmd == "part.create":
            return {"part": params["name"]}
        if cmd == "part.measure":
            return {"volume": self.volume, "bbox_min": self.bbox_min, "bbox_max": self.bbox_max}
        return {"feature_id": len(self.calls)}


def test_build_passes_when_creo_matches(plan):
    _, exp = translate(plan)
    fake = FakeBridge(exp.volume, exp.bbox_min, exp.bbox_max)
    rep = build(plan, fake)
    assert rep.ok and rep.error is None
    assert all(p.get("part") == "SAMPLE-0001" for c, p in fake.calls if c != "part.create")
    assert len(rep.steps) == 9


def test_build_reports_volume_mismatch(plan):
    _, exp = translate(plan)
    rep = build(plan, FakeBridge(exp.volume * 1.01, exp.bbox_min, exp.bbox_max))
    assert not rep.ok
    assert [c["name"] for c in rep.checks if not c["passed"]] == ["volume"]


def test_build_stops_at_failing_step(plan):
    rep = build(plan, FakeBridge(0, [0] * 3, [0] * 3, fail_on="feature.extrude"))
    assert not rep.ok and "step failed" in rep.error
    assert rep.steps[-1]["ok"] is False and len(rep.steps) == 4
