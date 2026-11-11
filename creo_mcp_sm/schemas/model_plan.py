"""Model Plan: the ordered list of Creo features creo-bridge should build.

Produced by adapters (e.g. from the customer feature-list JSON) or by the AI
from a Drawing IR. Consumed by the bridge batch command `build_model_plan`.

Conventions
-----------
* Units: millimetres, degrees.
* Coordinates are part coordinates (the template's default csys:
  RIGHT = YZ plane, TOP = XZ plane, FRONT = XY plane).
* Vectors are 3-element lists and need not be unit length.
* A hole/cut "direction" points INTO the material.
"""
from __future__ import annotations

from typing import Annotated, Literal, Union

from pydantic import BaseModel, ConfigDict, Field

SCHEMA_VERSION = "0.1"

Vec3 = Annotated[list[float], Field(min_length=3, max_length=3)]
CreoName = Annotated[str, Field(pattern=r"^[A-Z][A-Z0-9_]{0,30}$", description="Creo feature name (max 31 chars)")]
PartName = Annotated[str, Field(pattern=r"^[A-Z0-9][A-Z0-9_-]{0,30}$", description="Creo model name (max 31 chars)")]


class _Base(BaseModel):
    model_config = ConfigDict(extra="forbid")


class _FeatureBase(_Base):
    id: str = Field(description="Stable id within the plan")
    name: CreoName
    source_ids: list[str] = Field(default_factory=list, description="Ids in the source document this feature came from")
    notes: list[str] = Field(default_factory=list)


# --------------------------------------------------------------------------
# Features
# --------------------------------------------------------------------------

class RevolveSegment(_Base):
    start: float = Field(description="Position along the axis where the segment starts")
    end: float
    radius: float = Field(gt=0)
    source_id: str | None = None
    fill: bool = Field(False, description="True if the segment only fills space covered by another feature (e.g. core under a hex)")


class SteppedRevolve(_FeatureBase):
    """Solid of revolution made from consecutive cylindrical steps along an axis."""
    type: Literal["stepped_revolve"] = "stepped_revolve"
    axis_origin: Vec3
    axis_direction: Vec3
    segments: list[RevolveSegment] = Field(min_length=1)


class PolygonExtrude(_FeatureBase):
    """Regular prism (e.g. hex body) extruded along an axis."""
    type: Literal["polygon_extrude"] = "polygon_extrude"
    axis_origin: Vec3
    axis_direction: Vec3
    start: float
    end: float
    sides: int = Field(ge=3)
    across_flats: float = Field(gt=0)
    flat_normal: Vec3 = Field(description="Outward normal of one flat face")


class ThreadSpec(_Base):
    designation: str = Field(description='e.g. "M6"')
    nominal_diameter: float
    pitch: float
    depth: float = Field(gt=0, description="Full thread depth from the entry point")
    standard: str = "ISO metric coarse"


class Hole(_FeatureBase):
    type: Literal["hole"] = "hole"
    kind: Literal["simple", "tapped"]
    entry_point: Vec3 = Field(description="Point on the surface where the hole starts")
    direction: Vec3 = Field(description="Into the material")
    diameter: float = Field(gt=0, description="Drill diameter (tap drill for tapped holes)")
    depth: float = Field(gt=0, description="Drill depth to the shoulder, excluding the tip")
    tip: Literal["cone_118", "flat"] = "cone_118"
    thread: ThreadSpec | None = None


class SlotCut(_FeatureBase):
    """Straight slot / keyway milled into a surface."""
    type: Literal["slot_cut"] = "slot_cut"
    center: Vec3 = Field(description="Centre of the slot on the surface before cutting")
    length_direction: Vec3
    depth_direction: Vec3 = Field(description="Into the material")
    length: float = Field(gt=0, description="Overall length including rounded ends")
    width: float = Field(gt=0)
    depth: float = Field(gt=0)
    ends: Literal["rounded", "square"] = "rounded"


Feature = Annotated[Union[SteppedRevolve, PolygonExtrude, Hole, SlotCut], Field(discriminator="type")]


# --------------------------------------------------------------------------
# Plan-level information
# --------------------------------------------------------------------------

class DesignIntent(_Base):
    kind: Literal["mirror_pair"]
    feature_ids: list[str] = Field(min_length=2, max_length=2)
    plane_point: Vec3
    plane_normal: Vec3
    note: str = ""


class Ambiguity(_Base):
    id: str
    feature_ids: list[str] = Field(default_factory=list)
    question: str
    assumption: str
    resolution: str | None = Field(None, description="Decision taken (by the user or AI), if any; None = assumption still open")


class Check(_Base):
    name: str
    passed: bool
    detail: str = ""


class SourceInfo(_Base):
    format: str
    document_id: str | None = None
    file: str | None = None


class ModelPlan(_Base):
    schema_version: Literal["0.1"] = SCHEMA_VERSION
    part_name: PartName
    units: Literal["mm"] = "mm"
    source: SourceInfo
    features: list[Feature] = Field(description="Build order")
    design_intent: list[DesignIntent] = Field(default_factory=list)
    ambiguities: list[Ambiguity] = Field(default_factory=list)
    checks: list[Check] = Field(default_factory=list)

    @property
    def failed_checks(self) -> list[Check]:
        return [c for c in self.checks if not c.passed]
