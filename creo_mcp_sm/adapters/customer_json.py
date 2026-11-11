"""Adapter: customer "feature list" JSON  ->  Model Plan.

The customer format (see docs/customer_json_analysis.md) already describes the
part in 3D: a `base` solid plus `features[]`, each with `kind` and
`parameters` (positions in mm). This adapter
  * merges coaxial cylinders/prisms into one stepped revolve + polygon extrudes,
  * merges each tapped hole with its `*_drill_extension` into one standard hole,
  * turns keyways into slot cuts,
  * checks geometry consistency (continuity, holes on surfaces / inside material,
    tap-drill sizes),
  * detects mirror-symmetric hole pairs (design intent),
  * records every assumption it had to make as an ambiguity for the AI / user.

CLI:  creo-plan-from-customer input.json [-o plan.json] [--part-name NAME]
"""
from __future__ import annotations

import argparse
import json
import math
import re
import sys
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

from ..schemas.model_plan import (
    Ambiguity,
    Check,
    DesignIntent,
    Hole,
    ModelPlan,
    PolygonExtrude,
    RevolveSegment,
    SlotCut,
    SourceInfo,
    SteppedRevolve,
    ThreadSpec,
)
from ..standards import metric_thread

FORMAT_NAME = "customer_feature_list_v1"
TOL = 1e-6          # geometric equality tolerance (mm)
DRILL_TOL = 0.05    # tap drill diameter tolerance (mm)
FILL_FACTOR = 0.9   # revolve fill radius inside a prism, as a fraction of its inscribed radius

AXES = {"x": (1.0, 0.0, 0.0), "y": (0.0, 1.0, 0.0), "z": (0.0, 0.0, 1.0)}
BODY_KINDS = {"cylinder", "stepped_cylinder", "hexagonal_prism"}
TAPPED_KINDS = {"radial_tapped_hole", "axial_tapped_hole"}
HOLE_KINDS = TAPPED_KINDS | {"blind_hole"}
SLOT_KINDS = {"keyway"}
SUPPORTED_KINDS = BODY_KINDS | HOLE_KINDS | SLOT_KINDS


class AdapterError(ValueError):
    """The input cannot be converted (unsupported content or broken structure)."""


# --------------------------------------------------------------------------
# Small vector helpers
# --------------------------------------------------------------------------

def _add(a, b): return [a[i] + b[i] for i in range(3)]
def _sub(a, b): return [a[i] - b[i] for i in range(3)]
def _mul(a, s): return [a[i] * s for i in range(3)]
def _dot(a, b): return sum(a[i] * b[i] for i in range(3))
def _norm(a): return math.sqrt(_dot(a, a))
def _close(a: float, b: float, tol: float = TOL) -> bool: return abs(a - b) <= tol
def _vclose(a, b, tol: float = TOL) -> bool: return all(_close(a[i], b[i], tol) for i in range(3))


def _fmt(v: float) -> str:
    return f"{v:g}"


def creo_name(raw: str) -> str:
    """Customer id -> valid Creo feature name (uppercase, max 31 chars)."""
    name = re.sub(r"[^A-Z0-9_]", "_", raw.upper())
    if not name or not name[0].isalpha():
        name = "F_" + name
    return name[:31]


# --------------------------------------------------------------------------
# Raw input model
# --------------------------------------------------------------------------

@dataclass
class RawFeature:
    id: str
    kind: str
    p: dict[str, Any]
    source_observation_ids: list[str]

    @classmethod
    def from_json(cls, d: dict[str, Any], where: str) -> "RawFeature":
        try:
            return cls(str(d["id"]), str(d["kind"]), dict(d.get("parameters") or {}),
                       list(d.get("source_observation_ids") or []))
        except (KeyError, TypeError) as e:
            raise AdapterError(f"{where}: malformed feature ({e})") from None

    def num(self, key: str) -> float:
        if key not in self.p:
            raise AdapterError(f"feature '{self.id}' ({self.kind}) is missing parameter '{key}'")
        try:
            return float(self.p[key])
        except (TypeError, ValueError):
            raise AdapterError(f"feature '{self.id}': parameter '{key}' is not a number") from None

    @property
    def origin(self) -> list[float]:
        return [self.num("origin_x"), self.num("origin_y"), self.num("origin_z")]

    def axis_vec(self) -> list[float]:
        axis = str(self.p.get("axis", "")).lower()
        if axis not in AXES:
            raise AdapterError(f"feature '{self.id}': unsupported axis '{self.p.get('axis')}'")
        return list(AXES[axis])

    def direction_vec(self) -> list[float]:
        sign = self.num("direction") if "direction" in self.p else 1.0
        return _mul(self.axis_vec(), 1.0 if sign >= 0 else -1.0)


# --------------------------------------------------------------------------
# Body (shaft) model used for checks
# --------------------------------------------------------------------------

@dataclass
class BodySegment:
    raw: RawFeature
    start: float
    end: float
    shape: str                    # "round" | "polygon"
    radius: float = 0.0           # round
    across_flats: float = 0.0     # polygon
    sides: int = 0
    flat_normals: list[list[float]] = field(default_factory=list)


class Body:
    """Coaxial stack of round / polygon segments along one axis."""

    def __init__(self, axis_origin: list[float], axis_dir: list[float], segments: list[BodySegment]):
        self.axis_origin = axis_origin
        self.axis_dir = axis_dir
        self.segments = segments

    @property
    def start(self) -> float: return self.segments[0].start

    @property
    def end(self) -> float: return self.segments[-1].end

    def _split(self, p):
        rel = _sub(p, self.axis_origin)
        t = _dot(rel, self.axis_dir)
        perp = _sub(rel, _mul(self.axis_dir, t))
        return t, perp

    def segment_at(self, t: float) -> BodySegment | None:
        for s in self.segments:
            if s.start - TOL <= t <= s.end + TOL:
                return s
        return None

    @staticmethod
    def _radial_extent(seg: BodySegment, perp) -> float:
        """Signed 'distance' measure compared against the segment boundary (0 = on surface)."""
        if seg.shape == "round":
            return _norm(perp) - seg.radius
        return max(_dot(perp, n) for n in seg.flat_normals) - seg.across_flats / 2.0

    def is_inside(self, p, tol: float = TOL) -> bool:
        t, perp = self._split(p)
        seg = self.segment_at(t)
        return seg is not None and self._radial_extent(seg, perp) <= tol

    def on_lateral_surface(self, p, tol: float = TOL) -> BodySegment | None:
        t, perp = self._split(p)
        seg = self.segment_at(t)
        if seg and abs(self._radial_extent(seg, perp)) <= tol:
            return seg
        return None

    def on_end_face(self, p, tol: float = TOL) -> bool:
        t, perp = self._split(p)
        for pos, seg in ((self.start, self.segments[0]), (self.end, self.segments[-1])):
            if _close(t, pos, tol) and self._radial_extent(seg, perp) <= tol:
                return True
        return False


# --------------------------------------------------------------------------
# Conversion
# --------------------------------------------------------------------------

class _Converter:
    def __init__(self, data: dict[str, Any], file: str | None, part_name: str | None):
        self.data = data
        self.file = file
        self.part_name = part_name
        self.checks: list[Check] = []
        self.ambiguities: list[Ambiguity] = []

    def check(self, name: str, passed: bool, detail: str = "") -> None:
        self.checks.append(Check(name=name, passed=bool(passed), detail=detail))

    def ambiguity(self, aid: str, question: str, assumption: str, feature_ids: list[str] | None = None) -> None:
        self.ambiguities.append(Ambiguity(id=aid, question=question, assumption=assumption,
                                          feature_ids=feature_ids or []))

    # ---- input --------------------------------------------------------

    def read_features(self) -> list[RawFeature]:
        units = str(self.data.get("units", "")).lower()
        if units != "mm":
            raise AdapterError(f"only units 'mm' are supported (got '{self.data.get('units')}')")
        if "base" not in self.data:
            raise AdapterError("input has no 'base' feature")
        feats = [RawFeature.from_json(self.data["base"], "base")]
        for i, f in enumerate(self.data.get("features") or []):
            feats.append(RawFeature.from_json(f, f"features[{i}]"))

        ids = [f.id for f in feats]
        dupes = sorted({i for i in ids if ids.count(i) > 1})
        if dupes:
            raise AdapterError(f"duplicate feature ids: {', '.join(dupes)}")
        unsupported = sorted({f"{f.id} ({f.kind})" for f in feats if f.kind not in SUPPORTED_KINDS})
        if unsupported:
            raise AdapterError("unsupported feature kinds: " + ", ".join(unsupported))
        return feats

    # ---- body -------------------------------------------------------

    def build_body(self, feats: list[RawFeature]) -> Body:
        body_feats = [f for f in feats if f.kind in BODY_KINDS]
        if not body_feats:
            raise AdapterError("no body features (cylinders / prisms) found")

        axis = body_feats[0].axis_vec()
        for f in body_feats:
            if f.axis_vec() != axis:
                raise AdapterError(f"body feature '{f.id}' is not on the common axis")
            o = f.origin
            perp = _sub(o, _mul(axis, _dot(o, axis)))
            if _norm(perp) > TOL:
                raise AdapterError(f"body feature '{f.id}' is not coaxial (origin off-axis)")

        segs: list[BodySegment] = []
        for f in body_feats:
            start = _dot(f.origin, axis)
            end = start + f.num("length")
            if f.kind == "hexagonal_prism":
                rot = math.radians(f.num("rotation_degrees") if "rotation_degrees" in f.p else 0.0)
                normals = [self._hex_normal(axis, rot + k * math.pi / 3) for k in range(6)]
                segs.append(BodySegment(f, start, end, "polygon", across_flats=f.num("across_flats"),
                                        sides=6, flat_normals=normals))
            else:
                segs.append(BodySegment(f, start, end, "round", radius=f.num("radius")))
        segs.sort(key=lambda s: s.start)

        gaps = []
        for a, b in zip(segs, segs[1:]):
            if not _close(a.end, b.start):
                gaps.append(f"{a.raw.id} ends at {_fmt(a.end)}, {b.raw.id} starts at {_fmt(b.start)}")
        self.check("body_continuous", not gaps,
                   "; ".join(gaps) if gaps else
                   f"{len(segs)} segments, {_fmt(segs[0].start)} to {_fmt(segs[-1].end)} "
                   f"(length {_fmt(segs[-1].end - segs[0].start)})")
        return Body([0.0, 0.0, 0.0], axis, segs)

    @staticmethod
    def _hex_normal(axis, angle: float) -> list[float]:
        """Flat normal for rotation `angle` about `axis`; angle 0 -> flat facing +Z
        (or +Y when the axis is Z). Inferred convention, see ambiguity 'hex_orientation'."""
        ref = [0.0, 0.0, 1.0] if abs(axis[2]) < 0.5 else [0.0, 1.0, 0.0]
        other = [axis[1] * ref[2] - axis[2] * ref[1],
                 axis[2] * ref[0] - axis[0] * ref[2],
                 axis[0] * ref[1] - axis[1] * ref[0]]          # axis x ref
        c, s = math.cos(angle), math.sin(angle)
        return [ref[i] * c - other[i] * s for i in range(3)]

    def body_features(self, body: Body) -> list:
        out: list = []
        revolve_segments = []
        for s in body.segments:
            if s.shape == "round":
                revolve_segments.append(RevolveSegment(start=s.start, end=s.end, radius=s.radius, source_id=s.raw.id))
            else:
                # Fill the revolve through the prism so it stays one closed profile; the
                # prism extrude adds the rest. The fill stays clearly INSIDE the prism:
                # a cylinder tangent to the flats gives tangent faces, which is poor
                # modelling and made Creo's volume off by ~0.2 % of the prism.
                revolve_segments.append(RevolveSegment(start=s.start, end=s.end,
                                                       radius=FILL_FACTOR * s.across_flats / 2.0,
                                                       source_id=s.raw.id, fill=True))
        out.append(SteppedRevolve(
            id="shaft_revolve", name="SHAFT_REVOLVE",
            source_ids=[s.raw.id for s in body.segments if s.shape == "round"],
            axis_origin=body.axis_origin, axis_direction=body.axis_dir,
            segments=revolve_segments,
            notes=[f"All round segments as one revolve; prism regions filled at {FILL_FACTOR:g} x their "
                   "inscribed radius (no faces tangent to the prism flats)."]))

        for s in body.segments:
            if s.shape != "polygon":
                continue
            out.append(PolygonExtrude(
                id=s.raw.id, name=creo_name(s.raw.id), source_ids=[s.raw.id],
                axis_origin=body.axis_origin, axis_direction=body.axis_dir,
                start=s.start, end=s.end, sides=s.sides, across_flats=s.across_flats,
                flat_normal=[round(v, 12) for v in s.flat_normals[0]]))
            self.ambiguity(
                "hex_orientation",
                f"'{s.raw.id}': which way does a flat face at rotation_degrees="
                f"{_fmt(s.raw.num('rotation_degrees') if 'rotation_degrees' in s.raw.p else 0)}?",
                "rotation 0 = one flat facing +Z (consistent with radial holes starting at z = across_flats/2)",
                [s.raw.id])
        return out

    # ---- holes --------------------------------------------------------

    def holes(self, feats: list[RawFeature], body: Body) -> list[Hole]:
        tapped = [f for f in feats if f.kind in TAPPED_KINDS]
        blind = [f for f in feats if f.kind == "blind_hole"]
        used: set[str] = set()
        out: list[Hole] = []

        for t in tapped:
            d = t.direction_vec()
            depth = t.num("depth")
            ext = self._find_extension(t, d, depth, blind, used)
            drill_depth = depth + (ext.num("depth") if ext else 0.0)
            if ext:
                used.add(ext.id)

            desig = str(t.p.get("thread_designation", "")).strip()
            th = metric_thread(desig) if desig else None
            dia = 2.0 * t.num("radius")
            if th is None:
                raise AdapterError(f"hole '{t.id}': unknown or unsupported thread '{desig}'")
            self.check(f"tap_drill_{t.id}", abs(dia - th.tap_drill) <= DRILL_TOL,
                       f"{desig}: diameter {_fmt(dia)} vs ISO tap drill {_fmt(th.tap_drill)}")
            if not ext:
                self.ambiguity(f"drill_depth_{t.id}",
                               f"'{t.id}' has no drill extension: is the drill depth equal to the thread depth?",
                               "drill depth = thread depth (blind thread to the bottom)", [t.id])

            out.append(Hole(
                id=t.id, name=creo_name(t.id), kind="tapped",
                source_ids=[t.id] + ([ext.id] if ext else []),
                entry_point=t.origin, direction=d, diameter=dia, depth=drill_depth,
                thread=ThreadSpec(designation=th.designation, nominal_diameter=th.nominal_diameter,
                                  pitch=th.pitch, depth=depth),
                notes=[f"merged with '{ext.id}'"] if ext else []))

        for b in blind:
            if b.id in used:
                continue
            out.append(Hole(id=b.id, name=creo_name(b.id), kind="simple", source_ids=[b.id],
                            entry_point=b.origin, direction=b.direction_vec(),
                            diameter=2.0 * b.num("radius"), depth=b.num("depth")))

        for h in out:
            self._check_hole(h, body)
        if out:
            self.ambiguity("drill_tip", "Drilled holes: 118° drill point or flat bottom?",
                           "118° drill point (cone_118) for all blind holes", [h.id for h in out])
        return out

    @staticmethod
    def _find_extension(t: RawFeature, d, depth: float, blind: list[RawFeature], used: set[str]) -> RawFeature | None:
        expected_start = _add(t.origin, _mul(d, depth / _norm(d)))
        for b in blind:
            if b.id in used:
                continue
            if (_close(b.num("radius"), t.num("radius")) and _vclose(b.direction_vec(), d)
                    and _vclose(b.origin, expected_start)):
                return b
        return None

    def _check_hole(self, h: Hole, body: Body) -> None:
        u = _mul(h.direction, 1.0 / _norm(h.direction))
        axial = abs(abs(_dot(u, body.axis_dir)) - 1.0) <= TOL
        if axial:
            ok_entry = body.on_end_face(h.entry_point)
            where = "end face"
        else:
            seg = body.on_lateral_surface(h.entry_point)
            ok_entry = seg is not None
            where = f"surface of '{seg.raw.id}'" if seg else "a lateral surface"
        self.check(f"hole_entry_{h.id}", ok_entry,
                   f"entry {[_fmt(v) for v in h.entry_point]} {'on' if ok_entry else 'NOT on'} {where}")

        bottom = _add(h.entry_point, _mul(u, h.depth))
        inside = body.is_inside(bottom)
        self.check(f"hole_inside_{h.id}", inside,
                   f"drill bottom {[_fmt(v) for v in bottom]} {'inside' if inside else 'OUTSIDE'} material")
        if h.thread:
            self.check(f"thread_depth_{h.id}", h.thread.depth <= h.depth + TOL,
                       f"thread {_fmt(h.thread.depth)} <= drill {_fmt(h.depth)}")

    # ---- slots --------------------------------------------------------

    def slots(self, feats: list[RawFeature], body: Body) -> list[SlotCut]:
        out = []
        for k in (f for f in feats if f.kind in SLOT_KINDS):
            length, width, depth = k.num("length"), k.num("width"), k.num("depth")
            center = k.origin
            depth_dir = k.direction_vec()
            t_center = _dot(_sub(center, body.axis_origin), body.axis_dir)

            host_center = body.segment_at(t_center)
            fits_center = (host_center is not None
                           and host_center.start - TOL <= t_center - length / 2
                           and t_center + length / 2 <= host_center.end + TOL)
            host_start = body.segment_at(t_center)
            fits_start = (host_start is not None
                          and t_center + length <= host_start.end + TOL)

            slot_check = "fits" if fits_center else "does NOT fit"
            self.check(f"slot_within_host_{k.id}", fits_center,
                       f"as centred slot {_fmt(t_center - length / 2)}..{_fmt(t_center + length / 2)} "
                       f"{slot_check} in '{host_center.raw.id if host_center else '?'}'")
            on_surf = body.on_lateral_surface(center) is not None
            self.check(f"slot_on_surface_{k.id}", on_surf,
                       f"slot centre {[_fmt(v) for v in center]} {'on' if on_surf else 'NOT on'} the surface")

            reason = ("reading it as the slot start would run past the end of "
                      f"'{host_start.raw.id}'" if host_start and not fits_start else
                      "both readings fit, so this needs confirmation")
            self.ambiguity(f"slot_origin_{k.id}",
                           f"'{k.id}': is origin_x the slot centre or its start?",
                           f"centre ({reason})", [k.id])
            self.ambiguity(f"slot_ends_{k.id}", f"'{k.id}': rounded (DIN 6885 form A) or square ends?",
                           "rounded ends", [k.id])

            out.append(SlotCut(id=k.id, name=creo_name(k.id), source_ids=[k.id],
                               center=center, length_direction=body.axis_dir, depth_direction=depth_dir,
                               length=length, width=width, depth=depth, ends="rounded"))
        return out

    # ---- design intent ------------------------------------------------

    def mirror_pairs(self, holes: list[Hole], body: Body) -> list[DesignIntent]:
        def spec(h: Hole):
            th = (h.thread.designation, h.thread.depth) if h.thread else None
            return (h.kind, round(h.diameter, 6), round(h.depth, 6), th, tuple(round(v, 6) for v in h.direction))

        intents: list[DesignIntent] = []
        used: set[str] = set()
        for i, a in enumerate(holes):
            for b in holes[i + 1:]:
                if a.id in used or b.id in used or spec(a) != spec(b):
                    continue
                ta = _dot(a.entry_point, body.axis_dir)
                tb = _dot(b.entry_point, body.axis_dir)
                seg_a, seg_b = body.segment_at(ta), body.segment_at(tb)
                if seg_a is None or seg_a is not seg_b:
                    continue
                mid = (seg_a.start + seg_a.end) / 2.0
                pa = _sub(a.entry_point, _mul(body.axis_dir, ta))
                pb = _sub(b.entry_point, _mul(body.axis_dir, tb))
                if _close(ta + tb, 2 * mid) and _vclose(pa, pb):
                    used.update((a.id, b.id))
                    intents.append(DesignIntent(
                        kind="mirror_pair", feature_ids=[a.id, b.id],
                        plane_point=_mul(body.axis_dir, mid), plane_normal=list(body.axis_dir),
                        note=f"symmetric about the mid-plane of '{seg_a.raw.id}' at {_fmt(mid)}"))
        return intents

    # ---- top level ------------------------------------------------------

    def run(self) -> ModelPlan:
        feats = self.read_features()
        body = self.build_body(feats)
        features = self.body_features(body)
        holes = self.holes(feats, body)
        slots = self.slots(feats, body)
        features += holes + slots

        if all(not f.source_observation_ids for f in feats):
            self.ambiguity("no_traceability",
                           "All source_observation_ids are empty: which drawing annotations belong to which feature?",
                           "none; geometry is taken as given. GD&T / tolerances must come from another source",
                           [])
        # This format has no fields for tolerances / GD&T at all.
        self.ambiguity("no_tolerances",
                       "The input has no dimensions, tolerances, datums, GD&T or surface finish.",
                       "model is built at nominal size; MBD needs the full export or the drawing PDF", [])

        doc_id = str(self.data.get("id")) if self.data.get("id") is not None else None
        part = self.part_name or re.sub(r"[^A-Z0-9_-]", "_", (doc_id or "PART").upper())[:31]
        return ModelPlan(
            part_name=part,
            source=SourceInfo(format=FORMAT_NAME, document_id=doc_id, file=self.file),
            features=features,
            design_intent=self.mirror_pairs(holes, body),
            ambiguities=self.ambiguities,
            checks=self.checks)


def convert(data: dict[str, Any], file: str | None = None, part_name: str | None = None) -> ModelPlan:
    """Convert parsed customer JSON into a Model Plan. Raises AdapterError."""
    return _Converter(data, file, part_name).run()


def convert_file(path: str | Path, part_name: str | None = None) -> ModelPlan:
    p = Path(path)
    try:
        data = json.loads(p.read_text(encoding="utf-8"))
    except json.JSONDecodeError as e:
        raise AdapterError(f"{p.name}: invalid JSON ({e})") from None
    return convert(data, file=p.name, part_name=part_name)


# --------------------------------------------------------------------------
# CLI
# --------------------------------------------------------------------------

def summarize(plan: ModelPlan) -> str:
    lines = [f"Model Plan for {plan.part_name}  ({len(plan.features)} features)"]
    for f in plan.features:
        src = f" <- {', '.join(f.source_ids)}" if f.source_ids else ""
        lines.append(f"  {f.type:16s} {f.name}{src}")
    if plan.design_intent:
        lines.append("Design intent:")
        lines += [f"  {d.kind}: {' + '.join(d.feature_ids)} ({d.note})" for d in plan.design_intent]
    failed = plan.failed_checks
    lines.append(f"Checks: {len(plan.checks) - len(failed)}/{len(plan.checks)} passed")
    lines += [f"  FAILED {c.name}: {c.detail}" for c in failed]
    lines.append(f"Ambiguities ({len(plan.ambiguities)}):")
    lines += [f"  - {a.question}\n      assumed: {a.assumption}" for a in plan.ambiguities]
    return "\n".join(lines)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Convert customer feature-list JSON into a Model Plan")
    ap.add_argument("input")
    ap.add_argument("-o", "--output", help="write the plan JSON here (default: print summary only)")
    ap.add_argument("--part-name", help="Creo model name (default: document id)")
    a = ap.parse_args(argv)

    try:
        plan = convert_file(a.input, a.part_name)
    except AdapterError as e:
        print(f"ERROR: {e}", file=sys.stderr)
        return 2

    print(summarize(plan))
    if a.output:
        Path(a.output).parent.mkdir(parents=True, exist_ok=True)
        Path(a.output).write_text(plan.model_dump_json(indent=2) + "\n", encoding="utf-8")
        print(f"\nwrote {a.output}")
    return 1 if plan.failed_checks else 0


if __name__ == "__main__":
    sys.exit(main())
