import os
from itertools import batched
from pathlib import Path

try:
    Import("env")
    project_dir = Path(env.subst("$PROJECT_DIR"))
except NameError:
    project_dir = Path(__file__).resolve().parent.parent

assets_dir = project_dir / "assets"
output_path = project_dir / "src" / "web_assets.c"


def c_bytes(path: Path) -> str:
  data = path.read_bytes()
  lines = [
      "    " + ", ".join(f"0x{b:02x}" for b in chunk)
      for chunk in batched(data, 16)
  ]
  body = ",\n".join(lines)
  return f"{{\n{body}\n}}"


def generate() -> str:
  parts = [
      "#include <stdint.h>",
      "",
      f"const uint8_t web_index_html[] = {c_bytes(assets_dir / 'index.html')};",
      "",
      (
          "const uint8_t web_openapi_yaml[] ="
          f" {c_bytes(assets_dir / 'openapi.yaml')};"
      ),
      "",
      f"const uint8_t web_404_html[] = {c_bytes(assets_dir / '404.html')};",
      "",
  ]
  return "\n".join(parts)


content = generate()
current = output_path.read_text(encoding="utf-8") if output_path.exists() else None
if current != content:
    output_path.write_text(content, encoding="utf-8")
    print(f"Generated {output_path}")
