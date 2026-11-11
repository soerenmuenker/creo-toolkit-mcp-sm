"""Export the pydantic models as JSON Schema files."""
import json
import sys
from pathlib import Path

from . import ALL_SCHEMAS


def main() -> None:
    out = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parents[2] / "schemas"
    out.mkdir(parents=True, exist_ok=True)
    for name, model in ALL_SCHEMAS.items():
        path = out / f"{name}.schema.json"
        path.write_text(json.dumps(model.model_json_schema(), indent=2) + "\n", encoding="utf-8")
        print(f"wrote {path}")


if __name__ == "__main__":
    main()
