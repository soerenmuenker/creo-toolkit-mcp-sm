"""Build a Model Plan in Creo through creo-bridge, then verify the result.

Translation (pure, testable without Creo):
  stepped_revolve  -> revolve of the stepped half-profile on a default datum plane containing the axis
  polygon_extrude  -> datum plane at the prism's mid-length + symmetric extrude of the polygon
  hole             -> revolve cut of the drill profile (cylinder + 118° tip) on a default plane
                      containing the hole axis; thread data is kept in the plan (cosmetic thread /
                      standard hole come later)
  slot_cut         -> datum plane at the cut's mid-depth + symmetric extrude cut of the slot outline

Extrudes are always symmetric about a datum plane placed at the middle of the
material range, so no extrude-direction conventions are involved.

Verification: the expected volume and bounding box are computed analytically
from the plan and compared with what Creo reports.
"""
from __future__ import annotations

import argparse
import json
import math
import sys
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

from .bridge_client import BridgeClient, BridgeError
from .schemas.model_plan import Hole, ModelPlan, PolygonExtrude, SlotCut, SteppedRevolve

# Default datum planes of the Creo start part: name -> normal (planes pass through the origin)
DEFAULT_PLANES = {"FRONT": (0.0, 0.0, 1.0), "TOP": (0.0, 1.0, 0.0), "RIGHT": (1.0, 0.0, 0.0)}
CUT_MARGIN = 1.0          # mm a cut profile reaches outside the material
VOLUME_RTOL = 1e-3        # relative volume tolerance for verification
BBOX_TOL = 1e-2           # mm; Creo's regeneration outline is padded (~0.006 mm on round faces)
DRILL_POINT_DEG = 118.0


class PlanError(ValueError):
    """The plan contains geometry this builder cannot translate (yet)."""


# --------------------------------------------------------------------------
# Vector helpers
# --------------------------------------------------------------------------

Vec = tuple[float, float, float]


def v(a) -> Vec: return (float(a[0]), float(a[1]), float(a[2]))
def add(a, b) -> Vec: return (a[0] + b[0], a[1] + b[1], a[2] + b[2])
def sub(a, b) -> Vec: return (a[0] - b[0], a[1] - b[1], a[2] - b[2])
def mul(a, s) -> Vec: return (a[0] * s, a[1] * s, a[2] * s)
def dot(a, b) -> float: return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
def cross(a, b) -> Vec: return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])
def norm(a) -> float: return math.sqrt(dot(a, a))
def unit(a) -> Vec:
    n = norm(a)
    if n == 0:
        raise PlanError("zero-length direction vector")
    return mul(a, 1.0 / n)


def rotate(vec, axis, angle) -> Vec:
    """Rodrigues rotation of vec about unit axis by angle (rad)."""
    k = unit(axis)
    c, s = math.cos(angle), math.sin(angle)
    return add(add(mul(vec, c), mul(cross(k, vec), s)), mul(k, dot(k, vec) * (1 - c)))


def rnd(p) -> list[float]:
    """Round for JSON (kills -0.0 and 1e-17 noise)."""
    return [0.0 if abs(x) < 1e-12 else round(x, 10) for x in p]


def line(p1, p2) -> dict: return {"type": "line", "p1": rnd(p1), "p2": rnd(p2)}
def centerline(p1, p2) -> dict: return {"type": "centerline", "p1": rnd(p1), "p2": rnd(p2)}
def arc(a, m, b) -> dict: return {"type": "arc", "start": rnd(a), "mid": rnd(m), "end": rnd(b)}


def polyline(points) -> list[dict]:
    """Closed polyline, skipping zero-length and merging collinear consecutive edges."""
    pts = []
    for p in points:
        if not pts or norm(sub(p, pts[-1])) > 1e-9:
            pts.append(p)
    if norm(sub(pts[0], pts[-1])) <= 1e-9:
        pts.pop()
    changed = True
    while changed and len(pts) > 3:
        changed = False
        for i in range(len(pts)):
            a, b, c = pts[i - 1], pts[i], pts[(i + 1) % len(pts)]
            if norm(cross(sub(b, a), sub(c, b))) <= 1e-9 and dot(sub(b, a), sub(c, b)) > 0:
                pts.pop(i)
                changed = True
                break
    return [line(pts[i], pts[(i + 1) % len(pts)]) for i in range(len(pts))]


def plane_containing(point, direction) -> tuple[str, Vec]:
    """A default datum plane that contains the line (point, direction); returns (name, in-plane perpendicular)."""
    d = unit(direction)
    for name, n in DEFAULT_PLANES.items():
        if abs(dot(n, d)) < 1e-9 and abs(dot(n, point)) < 1e-9:
            return name, unit(cross(n, d))
    raise PlanError(f"no default datum plane contains the axis through {rnd(point)} along {rnd(d)} "
                    "(needs a datum plane through the axis - not supported yet)")


def plane_normal_to(direction) -> tuple[str, float]:
    """A default datum plane whose normal is parallel to direction; returns (name, sign of the match)."""
    d = unit(direction)
    for name, n in DEFAULT_PLANES.items():
        c = dot(n, d)
        if abs(abs(c) - 1.0) < 1e-9:
            return name, (1.0 if c > 0 else -1.0)
    raise PlanError(f"direction {rnd(d)} is not parallel to a default datum plane normal (not supported yet)")


# --------------------------------------------------------------------------
# Translation: plan -> bridge steps
# --------------------------------------------------------------------------

@dataclass
class Step:
    feature_id: str
    cmd: str
    params: dict[str, Any]
    label: str
    name_dims: list[tuple[float, str]] = field(default_factory=list)   # (value, symbol) to rename
    fallback: dict[str, Any] | None = None    # {"pre": [Step], "params": {...}} if the step fails
    optional: bool = False                    # failure is reported but does not stop the build


@dataclass
class Expected:
    volume: float = 0.0
    bbox_min: list[float] = field(default_factory=lambda: [math.inf] * 3)
    bbox_max: list[float] = field(default_factory=lambda: [-math.inf] * 3)
    notes: list[str] = field(default_factory=list)

    def include(self, p) -> None:
        for i in range(3):
            self.bbox_min[i] = min(self.bbox_min[i], p[i])
            self.bbox_max[i] = max(self.bbox_max[i], p[i])


HELPER_OFFSETS = (-10.0, -17.3, -31.7)   # candidate offsets for a helper reference plane
DIM_DEC_PLACES = 8                        # autodim rounds sketch dims to default_dec_places
REF_ORDER = ("RIGHT", "TOP", "FRONT")     # same preference order as the bridge's defaults


def _sketch_points(ents: list[dict]):
    for e in ents:
        for k in ("p1", "p2", "start", "end", "center"):
            if k in e:
                yield e[k]


def dim_symbol(feature_name: str, suffix: str) -> str:
    """Dimension symbol <feature>_<suffix>, max 31 chars."""
    return f"{feature_name[:31 - len(suffix) - 1]}_{suffix}"


class Translator:
    """Plan -> bridge steps.

    dimensioned=True (default): sketches carry explicit dimensions that follow the
    design intent (step diameters, shoulder positions, hole diameter and position,
    across-flats, slot width); autodim adds the rest, with default_dec_places raised
    so no value is rounded. Each such step keeps a rigid-solve fallback.
    dimensioned=False: rigid sketches only (no feature dimensions)."""

    def __init__(self, plan: ModelPlan, dimensioned: bool = True):
        self.plan = plan
        self.dimensioned = dimensioned
        self.steps: list[Step] = []
        self.expected = Expected()
        self.revolve: SteppedRevolve | None = None
        # every plane usable as sketch plane/reference: name -> (unit normal, signed distance from origin)
        self.planes: dict[str, tuple[Vec, float]] = {n: (v(nv), 0.0) for n, nv in DEFAULT_PLANES.items()}
        self.relations: list[tuple[str, str]] = []      # (driven symbol, driving symbol)
        self._mirror_of: dict[str, tuple[int, Vec, Vec]] = {}   # feature id -> (pair index, point, normal)
        self._mirror_pos: dict[int, list[str]] = {}               # pair index -> POS dim symbols
        for k, di in enumerate(plan.design_intent):
            if di.kind == "mirror_pair":
                for fid in di.feature_ids:
                    self._mirror_of[fid] = (k, v(di.plane_point), unit(di.plane_normal))

    def _datum_step(self, feature_id: str, ref: str, distance: float, name: str, label: str,
                    optional: bool = False) -> Step:
        n, d0 = self.planes[ref]
        self.planes[name] = (n, d0 + distance)
        return Step(feature_id, "datum.offset_plane", {"ref": ref, "distance": distance, "name": name},
                    label, optional=optional)

    def _datum(self, feature_id: str, ref: str, distance: float, name: str, label: str) -> None:
        self.steps.append(self._datum_step(feature_id, ref, distance, name, label))

    def _plane_at(self, feature_id: str, point: Vec, normal: Vec, name: str) -> str:
        """Name of a plane through point with the given normal; creates a datum if none exists."""
        for pname, (n, d) in self.planes.items():
            if abs(abs(dot(n, normal)) - 1) < 1e-9 and abs(dot(n, point) - d) < 1e-6:
                return pname
        ref, _ = plane_normal_to(normal)
        self._datum(feature_id, ref, dot(point, DEFAULT_PLANES[ref]), name, f"datum {name} (mirror plane)")
        return name

    def _sketched(self, f, cmd: str, params: dict, label: str, plane: str, ents: list[dict],
                  dims: list[dict] | None = None, name_dims: list[tuple[float, str]] | None = None,
                  ref0: str | None = None) -> None:
        """Appends a sketched-feature step (dimensioned with rigid fallback, or rigid)."""
        rigid, pre = self._sketch(f.id, f.name, plane, ents, ref0)
        if not (self.dimensioned and dims):
            self.steps += pre
            self.steps.append(Step(f.id, cmd, dict(params, sketch=rigid), label))
            return
        dimmed = {"plane": plane, "refs": self._base_refs(f.id, plane, ref0), "entities": ents,
                  "solve_mode": "autodim", "dec_places": DIM_DEC_PLACES, "dims": dims}
        self.steps.append(Step(f.id, cmd, dict(params, sketch=dimmed), label, name_dims=name_dims or [],
                               fallback={"pre": pre, "params": dict(params, sketch=rigid)}))

    def _base_refs(self, feature_id: str, plane: str, ref0: str | None = None) -> list[str]:
        n, _ = self.planes[plane]
        refs = [r for r in REF_ORDER if r != plane and abs(dot(self.planes[r][0], n)) < 1e-9][:2]
        if len(refs) < 2:
            raise PlanError(f"{feature_id}: sketch plane {plane} has fewer than two default reference planes")
        if ref0:
            n0 = self.planes[ref0][0]
            other = [r for r in refs if abs(abs(dot(self.planes[r][0], n0)) - 1) > 1e-9]
            if abs(dot(n0, n)) > 1e-9 or not other:
                raise PlanError(f"{feature_id}: {ref0} cannot be a sketch reference on {plane}")
            refs = [ref0, other[0]]
        return refs

    def _sketch(self, feature_id: str, feature_name: str, plane: str, ents: list[dict],
                ref0: str | None = None) -> tuple[dict, list[Step]]:
        """Rigid sketch dict with explicit references, plus the steps it needs first.

        Rigid solving puts the sketch csys where the two references cross; that point
        must not coincide with sketch geometry (found empirically in Creo 13). If it
        does, a helper datum plane parallel to the first reference is added."""
        refs = self._base_refs(feature_id, plane, ref0)
        n, d = self.planes[plane]
        pre: list[Step] = []

        def crossing(r0: str, r1: str) -> Vec:
            # point on the sketch plane that lies on both reference planes
            n0, d0 = self.planes[r0]
            n1, d1 = self.planes[r1]
            # solve [n; n0; n1] p = [d; d0; d1] (the three normals are orthogonal unit vectors)
            return add(add(mul(n, d), mul(n0, d0)), mul(n1, d1))

        def clashes(p: Vec) -> bool:
            return any(norm(sub(v(q), p)) < 1e-6 for q in _sketch_points(ents))

        if clashes(crossing(*refs)):
            helper = f"{feature_name[:22]}_SKREF"
            for off in HELPER_OFFSETS:
                n0, d0 = self.planes[refs[0]]
                if not clashes(add(crossing(refs[0], refs[1]), mul(n0, off))):
                    pre.append(self._datum_step(feature_id, refs[0], off, helper,
                                                f"helper datum {helper} (sketch reference off the geometry)"))
                    refs = [helper, refs[1]]
                    break
            else:
                raise PlanError(f"{feature_id}: no clear position for the sketch csys")
        return {"plane": plane, "refs": refs, "entities": ents}, pre

    def run(self) -> tuple[list[Step], Expected]:
        for f in self.plan.features:
            handler = getattr(self, f"_{f.type}", None)
            if handler is None:
                raise PlanError(f"feature type '{f.type}' not supported by the builder")
            handler(f)
        if self.dimensioned:
            # mirror pair: the second hole's distance from the mirror plane follows the first
            for syms in self._mirror_pos.values():
                if len(syms) == 2:
                    self.relations.append((syms[1], syms[0]))
        return self.steps, self.expected

    # ---- stepped revolve ---------------------------------------------

    def _stepped_revolve(self, f: SteppedRevolve) -> None:
        o, ax = v(f.axis_origin), unit(f.axis_direction)
        plane, radial = plane_containing(o, ax)
        segs = sorted(f.segments, key=lambda s: s.start)
        for a, b in zip(segs, segs[1:]):
            if abs(a.end - b.start) > 1e-9:
                raise PlanError(f"{f.id}: revolve segments are not contiguous ({a.end} -> {b.start})")

        def P(t, r):
            return add(add(o, mul(ax, t)), mul(radial, r))

        pts = [P(segs[0].start, 0.0)]
        for s in segs:
            pts += [P(s.start, s.radius), P(s.end, s.radius)]
        pts.append(P(segs[-1].end, 0.0))
        ents = [centerline(P(segs[0].start, 0.0), P(segs[-1].end, 0.0))] + polyline(pts)

        # Design-intent dims: every step diameter, every shoulder from the start face
        def along(e) -> tuple[float, float]:
            return dot(sub(v(e["p1"]), o), ax), dot(sub(v(e["p2"]), o), ax)

        def radial_of(p) -> float:
            return dot(sub(v(p), o), radial)

        dims, names = [], []
        start_face = next(i for i, e in enumerate(ents) if e["type"] == "line"
                          and all(abs(t - segs[0].start) < 1e-9 for t in along(e)))
        nd = npos = 0
        for i, e in enumerate(ents):
            if e["type"] != "line":
                continue
            t1, t2 = along(e)
            r1, r2 = radial_of(e["p1"]), radial_of(e["p2"])
            if abs(r1 - r2) < 1e-9 and r1 > 1e-9:            # cylinder step
                nd += 1
                dims.append({"type": "line_line", "refs": [{"ent": i}, {"ent": 0}], "diameter": True,
                             "place": rnd(add(P((t1 + t2) / 2, 0), mul(radial, r1 + 5)))})
                names.append((2 * r1, dim_symbol(f.name, f"DIA{nd}")))
            elif abs(t1 - t2) < 1e-9 and i != start_face:   # shoulder / end face
                npos += 1
                dims.append({"type": "line_line", "refs": [{"ent": i}, {"ent": start_face}],
                             "place": rnd(P(t1, max(r1, r2) + 8))})
                names.append((t1 - segs[0].start, dim_symbol(f.name, f"POS{npos}")))
        self._sketched(f, "feature.revolve", {"name": f.name, "angle": 360.0},
                       f"revolve {f.name} on {plane}", plane, ents, dims, names)
        self.revolve = f

        perp2 = cross(ax, radial)
        for s in segs:
            self.expected.volume += math.pi * s.radius ** 2 * (s.end - s.start)
            for t in (s.start, s.end):
                for d in (radial, perp2):
                    self.expected.include(add(P(t, 0), mul(d, s.radius)))
                    self.expected.include(add(P(t, 0), mul(d, -s.radius)))

    # ---- polygon extrude -----------------------------------------------

    def _polygon_extrude(self, f: PolygonExtrude) -> None:
        o, ax = v(f.axis_origin), unit(f.axis_direction)
        ref, sign = plane_normal_to(ax)
        mid_t = (f.start + f.end) / 2.0
        length = f.end - f.start
        center = add(o, mul(ax, mid_t))
        dtm = f"{f.name[:24]}_MID"
        n0 = unit(f.flat_normal)
        if abs(dot(n0, ax)) > 1e-9:
            raise PlanError(f"{f.id}: flat_normal must be perpendicular to the axis")
        apothem = f.across_flats / 2.0
        circum = apothem / math.cos(math.pi / f.sides)
        verts = [add(center, mul(rotate(n0, ax, math.pi / f.sides + 2 * math.pi * k / f.sides), circum))
                 for k in range(f.sides)]

        self._datum(f.id, ref, dot(center, DEFAULT_PLANES[ref]), dtm, f"datum {dtm} at mid-length of {f.name}")
        ents = polyline(verts)
        dims, names = [], []
        if f.sides % 2 == 0 and len(ents) == f.sides:        # across flats: opposite sides
            dims.append({"type": "line_line", "refs": [{"ent": 0}, {"ent": f.sides // 2}],
                         "place": rnd(add(center, mul(n0, apothem * 0.3)))})
            names.append((f.across_flats, dim_symbol(f.name, "AF")))
        self._sketched(f, "feature.extrude", {"name": f.name, "depth": length},
                       f"extrude {f.name} (symmetric {length:g})", dtm, ents, dims, names)

        area = 0.5 * f.sides * circum ** 2 * math.sin(2 * math.pi / f.sides)
        fill = self._fill_radius(f)
        self.expected.volume += (area - math.pi * fill ** 2) * length if fill else area * length
        if fill is None:
            self.expected.notes.append(f"{f.id}: no revolve fill found; prism volume added in full")
        for p in verts:
            self.expected.include(add(p, mul(ax, length / 2)))
            self.expected.include(add(p, mul(ax, -length / 2)))

    def _fill_radius(self, f: PolygonExtrude) -> float | None:
        if not self.revolve:
            return None
        for s in self.revolve.segments:
            if s.fill and abs(s.start - f.start) < 1e-9 and abs(s.end - f.end) < 1e-9:
                return s.radius
        return None

    # ---- hole (revolve cut) -------------------------------------------

    def _hole(self, f: Hole) -> None:
        e, u = v(f.entry_point), unit(f.direction)
        plane, rv = plane_containing(e, u)
        r = f.diameter / 2.0
        tip = r / math.tan(math.radians(DRILL_POINT_DEG / 2)) if f.tip == "cone_118" else 0.0
        top = sub(e, mul(u, CUT_MARGIN))
        bottom = add(e, mul(u, f.depth))
        apex = add(e, mul(u, f.depth + tip))
        pts = [top, add(top, mul(rv, r)), add(bottom, mul(rv, r))]
        pts += [apex] if tip > 0 else [bottom]
        ents = [centerline(top, apex)] + polyline(pts)
        label = f"hole {f.name} " + (f"{f.thread.designation} " if f.thread else "") + \
                f"Ø{f.diameter:g} x {f.depth:g} (revolve cut on {plane})"

        # Dims: drill diameter; axis position from the mirror plane (pairs) or from the
        # sketch reference perpendicular to the axis direction in the sketch.
        dims, names, ref0 = [], [], None
        wall = next(i for i, en in enumerate(ents) if en["type"] == "line"
                    and abs(dot(sub(v(en["p2"]), v(en["p1"])), rv)) < 1e-9
                    and abs(dot(sub(v(en["p1"]), e), rv) - r) < 1e-9)
        dims.append({"type": "line_line", "refs": [{"ent": wall}, {"ent": 0}], "diameter": True,
                     "place": rnd(add(add(e, mul(u, f.depth / 2)), mul(rv, r + 4)))})
        names.append((f.diameter, dim_symbol(f.name, "DIA")))
        if f.id in self._mirror_of:
            k, mp, mn = self._mirror_of[f.id]
            ref0 = self._plane_at(f.id, mp, mn, f"MIRROR_PLANE_{k + 1}")
        else:
            pn = self.planes[plane][0]
            ref0 = next(rf for rf in self._base_refs(f.id, plane)
                        if abs(dot(self.planes[rf][0], u)) < 1e-9 and abs(dot(self.planes[rf][0], pn)) < 1e-9)
        rn, rd = self.planes[ref0]
        pos = abs(dot(e, rn) - rd)
        if pos > 1e-6:                                        # an axis on the reference needs no dim
            dims.append({"type": "line_line", "refs": [{"ent": 0}, {"ref": 0}],
                         "place": rnd(sub(add(e, mul(rn, -(dot(e, rn) - rd) / 2)), mul(u, 4)))})
            names.append((pos, dim_symbol(f.name, "POS")))
            if f.id in self._mirror_of:
                self._mirror_pos.setdefault(self._mirror_of[f.id][0], []).append(names[-1][1])
        self._sketched(f, "feature.revolve", {"name": f.name, "angle": 360.0, "cut": True}, label,
                       plane, ents, dims, names, ref0=ref0)
        self.expected.volume -= math.pi * r * r * f.depth + math.pi * r * r * tip / 3.0
        if f.thread:
            self._thread(f, e, u)

    def _thread(self, f: Hole, e: Vec, u: Vec) -> None:
        """Cosmetic thread: datum plane at the entry point, normal to the hole axis."""
        try:
            ref, _ = plane_normal_to(u)
        except PlanError as err:
            self.expected.notes.append(f"{f.id}: no cosmetic thread ({err})")
            return
        start = dim_symbol(f.name, "TST")
        self.steps.append(self._datum_step(f.id, ref, dot(e, DEFAULT_PLANES[ref]), start,
                                           f"datum {start} (thread start)", optional=True))
        t = f.thread
        self.steps.append(Step(f.id, "feature.cosmetic_thread",
                               {"name": dim_symbol(f.name, "THREAD"), "hole": f.name, "start_plane": start,
                                "diameter": t.nominal_diameter, "depth": t.depth},
                               f"cosmetic thread {t.designation}x{t.pitch:g} depth {t.depth:g} in {f.name}",
                               optional=True))

    # ---- slot cut ------------------------------------------------------

    def _slot_cut(self, f: SlotCut) -> None:
        c, ud, ul = v(f.center), unit(f.depth_direction), unit(f.length_direction)
        if abs(dot(ud, ul)) > 1e-9:
            raise PlanError(f"{f.id}: length and depth directions must be perpendicular")
        ref, _ = plane_normal_to(ud)
        uw = unit(cross(ud, ul))
        # material range along ud: from -CUT_MARGIN (outside) to +depth
        mid = add(c, mul(ud, (f.depth - CUT_MARGIN) / 2.0))
        total = f.depth + CUT_MARGIN
        dtm = f"{f.name[:24]}_MID"
        w2, h = f.width / 2.0, f.length / 2.0
        if f.ends == "rounded":
            s = h - w2
            if s < 0:
                raise PlanError(f"{f.id}: rounded slot shorter than its width")
            A, B = add(add(mid, mul(ul, s)), mul(uw, w2)), add(add(mid, mul(ul, -s)), mul(uw, w2))
            C, D = add(add(mid, mul(ul, -s)), mul(uw, -w2)), add(add(mid, mul(ul, s)), mul(uw, -w2))
            ents = [line(A, B), arc(B, add(mid, mul(ul, -h)), C), line(C, D), arc(D, add(mid, mul(ul, h)), A)]
        else:
            ents = polyline([add(add(mid, mul(ul, sx * h)), mul(uw, sy * w2))
                             for sx, sy in ((1, 1), (-1, 1), (-1, -1), (1, -1))])

        self._datum(f.id, ref, dot(mid, DEFAULT_PLANES[ref]), dtm, f"datum {dtm} at mid-depth of {f.name}")
        # width between the two straight sides (entities 0 and 2 in both outlines)
        dims = [{"type": "line_line", "refs": [{"ent": 0}, {"ent": 2}], "place": rnd(add(mid, mul(ul, h * 0.5)))}]
        names = [(f.width, dim_symbol(f.name, "W"))]
        self._sketched(f, "feature.extrude", {"name": f.name, "depth": total, "cut": True},
                       f"cut {f.name} {f.length:g}x{f.width:g}x{f.depth:g}", dtm, ents, dims, names)
        self.expected.volume -= self._slot_removed_volume(f, c, ud, ul)

    def _slot_removed_volume(self, f: SlotCut, c, ud, ul) -> float:
        """Material removed by the slot. On a revolve host the top is curved, so integrate."""
        w2 = f.width / 2.0
        straight = f.length - f.width if f.ends == "rounded" else f.length
        host_r = None
        if self.revolve:
            o, ax = v(self.revolve.axis_origin), unit(self.revolve.axis_direction)
            rel = sub(c, o)
            t = dot(rel, ax)
            radial = norm(sub(rel, mul(ax, t)))
            for s in self.revolve.segments:
                if s.start - 1e-9 <= t <= s.end + 1e-9 and abs(s.radius - radial) < 1e-6 and not s.fill:
                    host_r = s.radius
        if host_r is None:
            area = straight * f.width + (math.pi * w2 * w2 if f.ends == "rounded" else 0.0)
            self.expected.notes.append(f"{f.id}: host not round; flat-surface slot volume assumed")
            return area * f.depth

        floor = host_r - f.depth                      # floor height above the axis
        n = 2000
        total = 0.0
        for i in range(n):                            # midpoint rule across the width
            y = -w2 + (i + 0.5) * f.width / n
            height = math.sqrt(host_r * host_r - y * y) - floor
            if height <= 0:
                continue
            length_at_y = straight + (2 * math.sqrt(max(w2 * w2 - y * y, 0.0)) if f.ends == "rounded" else 0.0)
            total += height * length_at_y * (f.width / n)
        return total


def translate(plan: ModelPlan, dimensioned: bool = True) -> tuple[list[Step], Expected]:
    return Translator(plan, dimensioned).run()


# --------------------------------------------------------------------------
# Execution + verification
# --------------------------------------------------------------------------

@dataclass
class BuildReport:
    part: str | None = None
    ok: bool = False
    steps: list[dict[str, Any]] = field(default_factory=list)
    volume: float | None = None
    expected_volume: float | None = None
    bbox_min: list[float] | None = None
    bbox_max: list[float] | None = None
    expected_bbox_min: list[float] | None = None
    expected_bbox_max: list[float] | None = None
    checks: list[dict[str, Any]] = field(default_factory=list)
    dimensions: dict[str, float] = field(default_factory=dict)   # named feature dims
    relations: list[str] = field(default_factory=list)
    notes: list[str] = field(default_factory=list)
    error: str | None = None
    seconds: float = 0.0

    def to_dict(self) -> dict[str, Any]:
        return self.__dict__.copy()


def _name_dims(client: BridgeClient, part: str, s: Step, res: dict, rep: BuildReport) -> None:
    """Renames the feature dims created for s.name_dims (matched by value, in creation order)."""
    pool = list(res.get("dims", []))
    for value, symbol in s.name_dims:
        hit = next((d for d in pool if abs(d["value"] - value) < 1e-6), None)
        if hit is None:
            rep.notes.append(f"{s.feature_id}: no feature dimension with value {value:g} for {symbol}")
            continue
        pool.remove(hit)
        try:
            client.call("dimension.set", part=part, symbol=hit["symbol"], rename=symbol)
            rep.dimensions[symbol] = hit["value"]
        except BridgeError as e:
            rep.notes.append(f"{s.feature_id}: rename {hit['symbol']} -> {symbol} failed: {e}")


def _drop_unused_helper(client: BridgeClient, rep: BuildReport, failed: Step) -> None:
    """If an optional feature failed right after the optional datum created for it
    (thread start plane), delete that datum so no orphan is left in the model."""
    ok = [x for x in rep.steps if x["ok"]]
    prev = ok[-1] if ok else None
    if (failed.cmd == "feature.cosmetic_thread" and prev and prev["feature"] == failed.feature_id
            and "feature_id" in (prev.get("result") or {}) and prev["step"].startswith("datum ")):
        try:
            client.call("feature.delete", part=rep.part, id=prev["result"]["feature_id"])
            prev["removed"] = True
        except BridgeError:
            pass


def build(plan: ModelPlan, client: BridgeClient, part_name: str | None = None,
          dimensioned: bool = True) -> BuildReport:
    rep = BuildReport()
    t0 = time.perf_counter()
    try:
        tr = Translator(plan, dimensioned)
        steps, exp = tr.run()
    except PlanError as e:
        rep.error = f"plan not buildable: {e}"
        return rep
    rep.expected_volume = exp.volume
    rep.expected_bbox_min, rep.expected_bbox_max = rnd(exp.bbox_min), rnd(exp.bbox_max)
    rep.notes += exp.notes

    def run(s: Step, params: dict) -> dict:
        t = time.perf_counter()
        res = client.call(s.cmd, part=rep.part, **params)
        rep.steps.append({"feature": s.feature_id, "step": s.label, "ok": True,
                          "ms": round((time.perf_counter() - t) * 1000, 1), "result": res})
        return res

    try:
        rep.part = client.call("part.create", name=part_name or plan.part_name)["part"]
        for s in steps:
            try:
                res = run(s, s.params)
                if s.name_dims:
                    _name_dims(client, rep.part, s, res, rep)
            except BridgeError as e:
                if s.fallback:
                    rep.notes.append(f"{s.feature_id}: dimensioned sketch failed ({e}); rigid fallback used")
                    try:
                        for pre in s.fallback["pre"]:
                            run(pre, pre.params)
                        run(s, s.fallback["params"])
                        continue
                    except BridgeError as e2:
                        e = e2
                rep.steps.append({"feature": s.feature_id, "step": s.label, "ok": False, "error": str(e)})
                if s.optional:
                    rep.notes.append(f"{s.feature_id}: optional step skipped: {s.label}: {e}")
                    _drop_unused_helper(client, rep, s)
                    continue
                rep.error = f"step failed: {s.label}: {e}"
                return rep

        # design intent as relations (only between dims that were actually named)
        rels = [f"{a} = {b}" for a, b in tr.relations if a in rep.dimensions and b in rep.dimensions]
        if rels:
            try:
                rep.relations = client.call("part.relations", part=rep.part, set=rels)["relations"]
            except BridgeError as e:
                rep.notes.append(f"relations not set: {e}")
        m = client.call("part.measure", part=rep.part)
        try:
            client.call("view.fit", part=rep.part)
        except BridgeError:
            pass
    except BridgeError as e:
        rep.error = str(e)
        return rep
    finally:
        rep.seconds = round(time.perf_counter() - t0, 3)

    rep.volume, rep.bbox_min, rep.bbox_max = m["volume"], m["bbox_min"], m["bbox_max"]
    vol_ok = abs(rep.volume - exp.volume) <= VOLUME_RTOL * abs(exp.volume)
    bbox_ok = all(abs(a - b) <= BBOX_TOL for a, b in zip(rep.bbox_min + rep.bbox_max,
                                                          exp.bbox_min + exp.bbox_max))
    rep.checks = [
        {"name": "volume", "passed": vol_ok,
         "detail": f"{rep.volume:.3f} vs expected {exp.volume:.3f} "
                   f"({(rep.volume - exp.volume) / exp.volume * 100:+.4f} %)"},
        {"name": "bounding_box", "passed": bbox_ok,
         "detail": f"{rnd(rep.bbox_min)}..{rnd(rep.bbox_max)} vs {rep.expected_bbox_min}..{rep.expected_bbox_max}"},
    ]
    rep.ok = vol_ok and bbox_ok
    return rep


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Build a Model Plan in Creo via creo-bridge")
    ap.add_argument("plan", help="Model Plan JSON")
    ap.add_argument("--part-name", help="override the Creo part name")
    ap.add_argument("--dry-run", action="store_true", help="only print the bridge steps")
    ap.add_argument("--rigid", action="store_true", help="rigid sketches only (no feature dimensions)")
    ap.add_argument("-o", "--report", help="write the build report JSON here")
    a = ap.parse_args(argv)

    plan = ModelPlan.model_validate_json(Path(a.plan).read_text(encoding="utf-8"))
    if a.dry_run:
        tr = Translator(plan, not a.rigid)
        steps, exp = tr.run()
        for s in steps:
            print(f"{s.cmd:24s} {s.label}" + (f"  dims: {[n for _, n in s.name_dims]}" if s.name_dims else ""))
        for r in tr.relations:
            print(f"relation                 {r[0]} = {r[1]}")
        print(f"expected volume {exp.volume:.3f}  bbox {rnd(exp.bbox_min)}..{rnd(exp.bbox_max)}")
        return 0

    with BridgeClient() as client:
        rep = build(plan, client, a.part_name, dimensioned=not a.rigid)

    for s in rep.steps:
        print(f"  {'ok ' if s['ok'] else 'ERR'} {s['step']}" + (f"  ({s['ms']} ms)" if s.get("ms") else ""))
    if rep.dimensions:
        print("  dims: " + ", ".join(f"{k}={v:g}" for k, v in rep.dimensions.items()))
    for r in rep.relations:
        print(f"  relation: {r}")
    for c in rep.checks:
        print(f"  {'PASS' if c['passed'] else 'FAIL'} {c['name']}: {c['detail']}")
    for n in rep.notes:
        print(f"  note: {n}")
    if rep.error:
        print(f"ERROR: {rep.error}")
    print(f"{'BUILD OK' if rep.ok else 'BUILD FAILED'}: {rep.part}  ({rep.seconds} s)")
    if a.report:
        Path(a.report).write_text(json.dumps(rep.to_dict(), indent=2) + "\n", encoding="utf-8")
    return 0 if rep.ok else 1


if __name__ == "__main__":
    sys.exit(main())
