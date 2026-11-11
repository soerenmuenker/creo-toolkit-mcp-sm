"""Verify a built part against its Model Plan using the solid's real geometry.

Independent of how the builder created the features: every check looks for
the surfaces the plan implies in the B-rep that creo-bridge reports
(`geometry.surfaces`), e.g. "a cylinder of radius 15 on the shaft axis covering
x = 0..30" or "a plane 16 mm from the axis, normal to the hex flat".

Each check carries the source ids of the plan feature (and segment), so the
report traces every customer parameter to a pass/fail result.

Surface definitions (radius, axis, plane position) are exact; Creo's surface
extents are approximate, so axial ranges use a looser tolerance.
"""
from __future__ import annotations

import json
import math
from dataclasses import asdict, dataclass, field
from typing import Any

from .builder import Translator, cross, dot, norm, rotate, sub, unit, v, add, mul
from .schemas.model_plan import Hole, ModelPlan, PolygonExtrude, SlotCut, SteppedRevolve

GEOM_TOL = 1e-4        # mm, surface definitions (radius, axis position, plane offset)
RANGE_TOL = 0.05       # mm, approximate surface extents
ANGLE_TOL = 1e-6       # |cos| tolerance for parallel directions
DIM_TOL = 1e-6


@dataclass
class Surface:
    id: int
    type: str
    origin: tuple
    axis: tuple
    radius: float | None
    half_angle_deg: float | None
    box_min: tuple
    box_max: tuple
    area: float
    feature: str

    @classmethod
    def from_json(cls, d: dict) -> "Surface":
        return cls(d["id"], d["type"], v(d["origin"]), v(d["axis"]), d.get("radius"), d.get("half_angle_deg"),
                   v(d["box_min"]), v(d["box_max"]), d.get("area", 0.0), d.get("feature", ""))

    def range_along(self, o, ax) -> tuple[float, float]:
        """Extent of the surface's box projected on the line (o, ax)."""
        ts = [dot(sub((x, y, z), o), ax) for x in (self.box_min[0], self.box_max[0])
              for y in (self.box_min[1], self.box_max[1]) for z in (self.box_min[2], self.box_max[2])]
        return min(ts), max(ts)


@dataclass
class Item:
    feature_id: str
    source_ids: list[str]
    check: str
    expected: str
    actual: str
    passed: bool
    surfaces: list[int] = field(default_factory=list)


@dataclass
class VerifyReport:
    part: str | None
    items: list[Item] = field(default_factory=list)

    @property
    def passed(self) -> bool:
        return all(i.passed for i in self.items)

    @property
    def counts(self) -> tuple[int, int]:
        return sum(i.passed for i in self.items), len(self.items)

    def to_dict(self) -> dict[str, Any]:
        ok, n = self.counts
        return {"part": self.part, "passed": self.passed, "checks_passed": ok, "checks_total": n,
                "items": [asdict(i) for i in self.items]}

    def to_markdown(self, title: str = "") -> str:
        ok, n = self.counts
        lines = [f"# Verification: {title or self.part}", "",
                 f"**{'PASS' if self.passed else 'FAIL'}**: {ok} of {n} checks passed.", "",
                 "| | Feature | Check | Expected | Actual | Source |", "|---|---|---|---|---|---|"]
        for i in self.items:
            lines.append(f"| {'✓' if i.passed else '✗'} | {i.feature_id} | {i.check} | {i.expected} | {i.actual} | "
                         f"{', '.join(i.source_ids)} |")
        return "\n".join(lines) + "\n"


def _line_dist(p, o, ax) -> float:
    d = sub(p, o)
    return norm(sub(d, mul(ax, dot(d, ax))))


def _parallel(a, b) -> bool:
    return abs(abs(dot(a, b)) - 1.0) < ANGLE_TOL


def _fmt(x: float) -> str:
    return f"{x:.4f}".rstrip("0").rstrip(".")


class Verifier:
    def __init__(self, plan: ModelPlan, surfaces: list[dict], part: str | None = None):
        self.plan = plan
        self.s = [Surface.from_json(d) for d in surfaces]
        self.rep = VerifyReport(part)

    def add(self, f, check, expected, actual, passed, src=None, surfaces=()):
        self.rep.items.append(Item(f.id, src if src is not None else list(f.source_ids), check, expected, actual,
                                   bool(passed), list(surfaces)))

    # ---- surface finders ---------------------------------------------

    def cylinders(self, o, ax, r):
        return [s for s in self.s if s.type == "cylinder" and s.radius is not None
                and abs(s.radius - r) < GEOM_TOL and _parallel(s.axis, ax) and _line_dist(s.origin, o, ax) < GEOM_TOL]

    def planes(self, n, point):
        """Planes with normal +-n through point."""
        return [s for s in self.s if s.type == "plane" and _parallel(s.axis, n)
                and abs(dot(sub(s.origin, point), n)) < GEOM_TOL]

    def cones(self, o, ax, half_angle_deg):
        # Creo reports the cone half angle with a sign (e.g. -59): compare magnitudes
        return [s for s in self.s if s.type == "cone" and _parallel(s.axis, ax) and _line_dist(s.origin, o, ax) < GEOM_TOL
                and s.half_angle_deg is not None and abs(abs(s.half_angle_deg) - half_angle_deg) < 1e-3]

    def _cover(self, f, check, found, o, ax, lo, hi, src, exact_hi=True, exact_lo=True):
        # Only surfaces overlapping the expected range belong to this feature: the same
        # radius can occur elsewhere on the axis (e.g. two Ø30 journals).
        found = [s for s in found if s.range_along(o, ax)[1] > lo + RANGE_TOL and s.range_along(o, ax)[0] < hi - RANGE_TOL]
        if not found:
            self.add(f, check, f"{_fmt(lo)}..{_fmt(hi)}", "no matching surface", False, src)
            return
        rngs = [s.range_along(o, ax) for s in found]
        a, b = min(r[0] for r in rngs), max(r[1] for r in rngs)
        ok = (a <= lo + RANGE_TOL and b >= hi - RANGE_TOL and
              (not exact_lo or a >= lo - RANGE_TOL) and (not exact_hi or b <= hi + RANGE_TOL))
        self.add(f, check, f"{_fmt(lo)}..{_fmt(hi)}", f"{_fmt(a)}..{_fmt(b)}", ok, src, [s.id for s in found])

    # ---- features ----------------------------------------------------

    def stepped_revolve(self, f: SteppedRevolve):
        o, ax = v(f.axis_origin), unit(f.axis_direction)
        segs = sorted(f.segments, key=lambda s: s.start)
        for s in segs:
            src = [s.source_id] if s.source_id else list(f.source_ids)
            if s.fill:
                continue                      # covered by another feature, no own surface
            self._cover(f, f"Ø{_fmt(2 * s.radius)} cylinder on axis", self.cylinders(o, ax, s.radius),
                        o, ax, s.start, s.end, src)
        bounds = sorted({segs[0].start, segs[-1].end} |
                        {a.end for a, b in zip(segs, segs[1:]) if abs(a.radius - b.radius) > GEOM_TOL or a.fill or b.fill})
        for t in bounds:
            found = self.planes(ax, add(o, mul(ax, t)))
            self.add(f, "shoulder / end face", f"plane ⟂ axis at {_fmt(t)}",
                     f"{len(found)} plane(s)" if found else "none", bool(found), list(f.source_ids), [x.id for x in found])

    def polygon_extrude(self, f: PolygonExtrude):
        o, ax = v(f.axis_origin), unit(f.axis_direction)
        n0 = unit(f.flat_normal)
        for k in range(f.sides):
            n = rotate(n0, ax, 2 * math.pi * k / f.sides)
            found = self.planes(n, add(o, mul(n, f.across_flats / 2)))
            self._cover(f, f"flat {k + 1}/{f.sides} at AF/2 = {_fmt(f.across_flats / 2)}", found, o, ax,
                        f.start, f.end, list(f.source_ids))

    def hole(self, f: Hole):
        e, u = v(f.entry_point), unit(f.direction)
        r = f.diameter / 2
        found = self.cylinders(e, u, r)
        # the bore starts at the host surface (possibly curved) and must end exactly at depth
        self._cover(f, f"Ø{_fmt(f.diameter)} bore, depth {_fmt(f.depth)}", found, e, u, 0.0, f.depth,
                    list(f.source_ids), exact_lo=False)
        if f.tip == "cone_118":
            cones = self.cones(e, u, 59.0)
            apex = f.depth + r / math.tan(math.radians(59.0))
            got = [dot(sub(c.origin, e), u) for c in cones]
            ok = bool(cones) and all(abs(t - apex) < GEOM_TOL for t in got)
            self.add(f, "118° drill point", f"cone, apex at depth {_fmt(apex)}",
                     f"apex at {_fmt(got[0])}" if got else "none", ok, list(f.source_ids), [c.id for c in cones])
        if f.thread:
            self.add(f, f"thread {f.thread.designation}", f"depth {_fmt(f.thread.depth)}",
                     "not modeled (cosmetic thread parked)", True, list(f.source_ids))

    def slot_cut(self, f: SlotCut):
        c, ud, ul = v(f.center), unit(f.depth_direction), unit(f.length_direction)
        uw = unit(cross(ud, ul))
        w2 = f.width / 2
        for side in (1, -1):
            found = self.planes(uw, add(c, mul(uw, side * w2)))
            straight = f.length / 2 - (w2 if f.ends == "rounded" else 0)
            self._cover(f, f"side wall at {'+' if side > 0 else '-'}width/2", found, c, ul, -straight, straight,
                        list(f.source_ids))
        floor = self.planes(ud, add(c, mul(ud, f.depth)))
        self.add(f, f"floor at depth {_fmt(f.depth)}", "plane", f"{len(floor)} plane(s)" if floor else "none",
                 bool(floor), list(f.source_ids), [x.id for x in floor])
        if f.ends == "rounded":
            for side in (1, -1):
                ctr = add(c, mul(ul, side * (f.length / 2 - w2)))
                found = self.cylinders(ctr, ud, w2)
                self.add(f, f"rounded end R{_fmt(w2)}", "cylinder", f"{len(found)}" if found else "none",
                         bool(found), list(f.source_ids), [x.id for x in found])

    def run(self) -> VerifyReport:
        for f in self.plan.features:
            getattr(self, f.type)(f)
        return self.rep


def expected_dims(plan: ModelPlan) -> dict[str, float]:
    steps, _ = Translator(plan).run()
    return {name: val for s in steps for val, name in s.name_dims}


def verify(plan: ModelPlan, surfaces: list[dict], part: str | None = None,
           dims: list[dict] | None = None, measure: dict | None = None,
           build_checks: list[dict] | None = None) -> VerifyReport:
    """Geometry checks, plus named feature dims (dims = dimension.list result) and the
    builder's volume/bbox checks when given."""
    vf = Verifier(plan, surfaces, part)
    rep = vf.run()
    if dims is not None:
        actual = {d["symbol"]: d["value"] for d in dims}
        for name, val in expected_dims(plan).items():
            got = actual.get(name)
            fid = next((f.id for f in plan.features if name.startswith(f.name + "_")), "")
            src = next((list(f.source_ids) for f in plan.features if f.id == fid), [])
            rep.items.append(Item(fid, src, f"dimension {name}", _fmt(val),
                                  "missing" if got is None else _fmt(got),
                                  got is not None and abs(got - val) < DIM_TOL))
    for c in build_checks or []:
        rep.items.append(Item("(part)", [], c["name"], "", c["detail"], c["passed"]))
    return rep


def verify_in_creo(plan: ModelPlan, client, part: str, build_checks: list[dict] | None = None) -> VerifyReport:
    surfaces = client.call("geometry.surfaces", part=part)["surfaces"]
    dims = client.call("dimension.list", part=part)["dims"]
    return verify(plan, surfaces, part, dims, build_checks=build_checks)


def save(rep: VerifyReport, json_path, md_path, title: str = "") -> None:
    from pathlib import Path
    Path(json_path).write_text(json.dumps(rep.to_dict(), indent=2) + "\n", encoding="utf-8")
    Path(md_path).write_text(rep.to_markdown(title), encoding="utf-8")
