#!/usr/bin/env bash
# Usage: bash scripts/build.sh [--battery-adc]
# --battery-adc requires the documented external battery divider on GPIO1.
set -eo pipefail
fridge_root=$(cd "$(dirname "$0")/.." && pwd -P)
cd "$fridge_root"
if [[ ! -f .cache/esp-idf/export.sh ]]; then
    printf '%s\n' 'First run: bash scripts/install_toolchain.sh' >&2
    exit 1
fi
export IDF_TOOLS_PATH="$fridge_root/.cache/espressif"
# The committed component lock is intentional; avoid querying newer releases on
# every configure pass. Missing locked packages can still be downloaded.
export IDF_COMPONENT_CHECK_NEW_VERSION=0
python3 "$fridge_root/scripts/patch_idf.py"
source "$fridge_root/.cache/esp-idf/export.sh"
python "$fridge_root/scripts/prepare.py" "$@"
cd "$fridge_root/.cache/xiaozhi-upstream"
python scripts/build.py fridge-bread-s3 --name fridge-bread-s3 --language zh-CN --wake-word nihaoxiaozhi
python "$fridge_root/scripts/package_firmware.py"
