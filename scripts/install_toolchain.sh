#!/usr/bin/env bash
# Installs only inside this project. Existing ESP-IDF installations are untouched.
set -euo pipefail
fridge_root=$(cd "$(dirname "$0")/.." && pwd -P)
cd "$fridge_root"
mkdir -p .cache
python3 - <<'PY'
import json
from pathlib import Path
import subprocess
lock = json.loads(Path("upstream.lock.json").read_text())["esp_idf"]
destination = Path(".cache/esp-idf")
if not destination.exists():
    subprocess.run(["git", "clone", "--depth", "1", "--branch", lock["tag"], "--recursive", "--shallow-submodules", lock["repository"], str(destination)], check=True)
commit = subprocess.check_output(["git", "-C", str(destination), "rev-parse", "HEAD"], text=True).strip()
if commit != lock["commit"]:
    raise SystemExit("Unexpected ESP-IDF checkout; expected the commit from upstream.lock.json")
subprocess.run(["git", "-C", str(destination), "submodule", "update", "--init", "--recursive", "--depth", "1"], check=True)
PY
export IDF_TOOLS_PATH="$fridge_root/.cache/espressif"
"$fridge_root/.cache/esp-idf/install.sh" esp32s3
python3 "$fridge_root/.cache/esp-idf/tools/idf_tools.py" install cmake ninja
