"""JSON schemas (as pydantic models) shared by adapters, the MCP server and the bridge.

`python -m creo_mcp_sm.schemas [out_dir]` writes them as JSON Schema files
(default: <repo>/schemas/).
"""
from .drawing_ir import DrawingIR
from .model_plan import ModelPlan

ALL_SCHEMAS = {
    "model_plan": ModelPlan,
    "drawing_ir": DrawingIR,
}

__all__ = ["DrawingIR", "ModelPlan", "ALL_SCHEMAS"]
