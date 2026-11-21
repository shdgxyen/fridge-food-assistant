#!/usr/bin/env bash
set -euo pipefail
fridge_root=$(cd "$(dirname "$0")/.." && pwd -P)
cd "$fridge_root"
mkdir -p .cache/tests
"${CXX:-clang++}" -std=c++17 -Wall -Wextra -Werror -pedantic \
  -fsanitize=address,undefined -g \
  -I firmware/components/fridge_core/include \
  firmware/components/fridge_core/fridge_core.cpp tests/fridge_core_test.cpp \
  -o .cache/tests/fridge_core_test
.cache/tests/fridge_core_test
node web/check_dashboard.mjs
python3 scripts/test_flash.py
python3 -m py_compile scripts/*.py
