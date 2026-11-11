"""Small engineering-standard tables used by adapters and checks."""
from __future__ import annotations

from dataclasses import dataclass


@dataclass(frozen=True)
class MetricThread:
    designation: str
    nominal_diameter: float
    pitch: float
    tap_drill: float


# ISO 261 / ISO 2306 metric coarse threads: nominal, pitch, tap drill (mm)
_ISO_COARSE = [
    ("M2", 2.0, 0.4, 1.6), ("M2.5", 2.5, 0.45, 2.05), ("M3", 3.0, 0.5, 2.5),
    ("M4", 4.0, 0.7, 3.3), ("M5", 5.0, 0.8, 4.2), ("M6", 6.0, 1.0, 5.0),
    ("M8", 8.0, 1.25, 6.8), ("M10", 10.0, 1.5, 8.5), ("M12", 12.0, 1.75, 10.2),
    ("M14", 14.0, 2.0, 12.0), ("M16", 16.0, 2.0, 14.0), ("M20", 20.0, 2.5, 17.5),
    ("M24", 24.0, 3.0, 21.0), ("M30", 30.0, 3.5, 26.5),
]
ISO_METRIC_COARSE = {d: MetricThread(d, n, p, t) for d, n, p, t in _ISO_COARSE}


def metric_thread(designation: str) -> MetricThread | None:
    """Look up a coarse thread, e.g. "M6" or "m6" (fine threads like "M6x0.75" -> None)."""
    return ISO_METRIC_COARSE.get(designation.strip().upper())
