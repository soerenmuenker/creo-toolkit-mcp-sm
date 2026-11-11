"""Drawing IR: normalized content of a 2D drawing (views, dimensions, GD&T).

Skeleton for Phase 4 (GD&T -> MBD) and for future inputs that are real
drawing exports. The current customer file carries none of this (see
docs/customer_json_analysis.md), so only the structure is defined here.
"""
from __future__ import annotations

from typing import Literal

from pydantic import BaseModel, ConfigDict, Field

SCHEMA_VERSION = "0.1"


class _Base(BaseModel):
    model_config = ConfigDict(extra="forbid")


class View(_Base):
    id: str
    kind: Literal["front", "top", "right", "left", "bottom", "back", "section", "detail", "auxiliary", "isometric"]
    projection: Literal["first_angle", "third_angle"] | None = None
    scale: float | None = None
    label: str | None = None


class Tolerance(_Base):
    kind: Literal["symmetric", "plus_minus", "limits", "fit", "general"]
    upper: float | None = None
    lower: float | None = None
    fit: str | None = Field(None, description='ISO fit code, e.g. "h6"')


class Dimension(_Base):
    id: str
    kind: Literal["linear", "diameter", "radius", "angular", "chamfer", "thread"]
    nominal: float
    tolerance: Tolerance | None = None
    view_id: str | None = None
    text: str | None = Field(None, description="Raw text as printed on the drawing")
    feature_ref: str | None = Field(None, description="Model Plan feature id it constrains, once mapped")


class DatumRef(_Base):
    label: str
    material_modifier: Literal["MMC", "LMC", "RFS"] | None = None


class GtolFrame(_Base):
    id: str
    characteristic: Literal[
        "straightness", "flatness", "circularity", "cylindricity", "profile_line", "profile_surface",
        "perpendicularity", "angularity", "parallelism", "position", "concentricity", "symmetry",
        "circular_runout", "total_runout",
    ]
    value: float
    diameter_zone: bool = False
    material_modifier: Literal["MMC", "LMC", "RFS"] | None = None
    datums: list[DatumRef] = Field(default_factory=list)
    view_id: str | None = None
    text: str | None = None
    feature_ref: str | None = None


class DatumFeature(_Base):
    label: str
    view_id: str | None = None
    feature_ref: str | None = None


class SurfaceFinish(_Base):
    id: str
    parameter: Literal["Ra", "Rz"] = "Ra"
    value: float
    feature_ref: str | None = None


class Note(_Base):
    id: str
    text: str


class TitleBlock(_Base):
    part_number: str | None = None
    material: str | None = None
    units: Literal["mm", "inch"] = "mm"
    general_tolerance: str | None = Field(None, description='e.g. "ISO 2768-mK"')


class DrawingIR(_Base):
    schema_version: Literal["0.1"] = SCHEMA_VERSION
    title_block: TitleBlock = Field(default_factory=TitleBlock)
    views: list[View] = Field(default_factory=list)
    dimensions: list[Dimension] = Field(default_factory=list)
    gtols: list[GtolFrame] = Field(default_factory=list)
    datum_features: list[DatumFeature] = Field(default_factory=list)
    surface_finishes: list[SurfaceFinish] = Field(default_factory=list)
    notes: list[Note] = Field(default_factory=list)
