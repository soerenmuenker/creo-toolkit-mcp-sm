"""Verifier tests on surfaces recorded from Creo (sample shaft, not customer data)."""
import copy
import json
from pathlib import Path

import pytest

from creo_mcp_sm.adapters.customer_json import convert
from creo_mcp_sm.verify import expected_dims, verify

FIX = Path(__file__).parent / "fixtures"


@pytest.fixture(scope="module")
def plan():
    return convert(json.loads((FIX / "sample_shaft.json").read_text(encoding="utf-8")))


@pytest.fixture(scope="module")
def rec():
    return json.loads((FIX / "sample_shaft_creo.json").read_text(encoding="utf-8"))


def failed(rep):
    return [(i.feature_id, i.check) for i in rep.items if not i.passed]


def test_recorded_part_passes(plan, rec):
    rep = verify(plan, rec["surfaces"], "SAMPLE_REC", rec["dims"])
    assert rep.passed, failed(rep)
    checks = {i.check for i in rep.items}
    assert any(c.startswith("flat 6/6") for c in checks)                  # hex flats
    assert any(c.startswith("118° drill point") for c in checks)
    assert any(c.startswith("floor at depth") for c in checks)            # keyway
    assert {f"dimension {n}" for n in expected_dims(plan)} <= checks


def test_every_feature_and_segment_source_is_covered(plan, rec):
    rep = verify(plan, rec["surfaces"], "SAMPLE_REC", rec["dims"])
    covered = {s for i in rep.items for s in i.source_ids}
    sources = {s for f in plan.features for s in f.source_ids}
    sources |= {seg.source_id for f in plan.features if f.type == "stepped_revolve"
                for seg in f.segments if seg.source_id and not seg.fill}
    assert sources <= covered


def test_wrong_diameter_is_found_and_traced(plan, rec):
    surfaces = copy.deepcopy(rec["surfaces"])
    rev = next(f for f in plan.features if f.type == "stepped_revolve")
    seg = next(s for s in rev.segments if not s.fill)
    for s in surfaces:
        if s["type"] == "cylinder" and abs(s["radius"] - seg.radius) < 1e-6 and abs(s["axis"][0]) > 0.99:
            s["radius"] += 0.05
    rep = verify(plan, surfaces)
    bad = [i for i in rep.items if not i.passed]
    assert bad and all(i.feature_id == rev.id for i in bad)
    assert any(seg.source_id in i.source_ids for i in bad)


def test_missing_drill_point_and_wrong_depth(plan, rec):
    hole = next(f for f in plan.features if f.type == "hole")
    surfaces = [s for s in rec["surfaces"] if not (s["type"] == "cone" and s["feature"] == hole.name)]
    rep = verify(plan, surfaces)
    assert (hole.id, "118° drill point") in failed(rep)

    deeper = plan.model_copy(deep=True)
    next(f for f in deeper.features if f.id == hole.id).depth += 1.0
    rep = verify(deeper, rec["surfaces"])
    assert any(fid == hole.id and "bore" in chk for fid, chk in failed(rep))


def test_dimension_mismatch_and_missing(plan, rec):
    dims = copy.deepcopy(rec["dims"])
    name = next(iter(expected_dims(plan)))
    for d in dims:
        if d["symbol"] == name:
            d["value"] += 0.1
    rep = verify(plan, rec["surfaces"], dims=dims)
    assert any(chk == f"dimension {name}" for _, chk in failed(rep))
    rep = verify(plan, rec["surfaces"], dims=[])
    assert len(failed(rep)) == len(expected_dims(plan))


def test_report_markdown(plan, rec):
    rep = verify(plan, rec["surfaces"], "SAMPLE_REC", rec["dims"])
    md = rep.to_markdown()
    assert md.startswith("# Verification: SAMPLE_REC") and "**PASS**" in md
    assert md.count("| ✓ |") == len(rep.items)
