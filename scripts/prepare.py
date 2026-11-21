#!/usr/bin/env python3
"""Create the reproducible XiaoZhi overlay in ignored .cache/.

Only the exact locked upstream commit is accepted. Original upstream files are
read from Git, so running this command twice never stacks patches.
"""
from __future__ import annotations

import argparse
import gzip
import json
from pathlib import Path
import re
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[1]
UPSTREAM = ROOT / ".cache" / "xiaozhi-upstream"
BOARD = "fridge-bread-s3"


def run(*args: str, cwd: Path = ROOT) -> str:
    return subprocess.check_output(args, cwd=cwd, text=True).strip()


def original(path: str) -> str:
    return subprocess.check_output(["git", "show", f"HEAD:{path}"], cwd=UPSTREAM, text=True)


def replace_once(text: str, old: str, new: str) -> str:
    if text.count(old) != 1:
        raise RuntimeError(f"Upstream patch anchor must occur once: {old[:100]!r}")
    return text.replace(old, new, 1)


def write(path: str, text: str) -> None:
    target = UPSTREAM / path
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_text(text, encoding="utf-8")


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--battery-adc", action="store_true", help="Only after wiring the documented GPIO1 divider")
    args = parser.parse_args()
    lock = json.loads((ROOT / "upstream.lock.json").read_text())["xiaozhi"]
    if not UPSTREAM.exists():
        UPSTREAM.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run(["git", "clone", "--depth", "1", "--branch", lock["tag"], lock["repository"], str(UPSTREAM)], check=True)
    if run("git", "rev-parse", "HEAD", cwd=UPSTREAM) != lock["commit"]:
        raise SystemExit("Unexpected upstream checkout. Move .cache/xiaozhi-upstream aside before retrying.")
    component_lock = ROOT / "firmware/dependencies.lock"
    if component_lock.is_file():
        shutil.copy2(component_lock, UPSTREAM / "dependencies.lock")

    shutil.copytree(ROOT / "firmware/components/fridge_core", UPSTREAM / "components/fridge_core", dirs_exist_ok=True)
    app_dir = UPSTREAM / "main/fridge"
    app_dir.mkdir(exist_ok=True)
    sources = list((ROOT / "firmware").glob("fridge_app.*"))
    if not any(p.suffix in (".cc", ".cpp") for p in sources):
        raise SystemExit("firmware/fridge_app.cc (or .cpp) is not ready")
    for path in sources:
        shutil.copy2(path, app_dir / path.name)
    html = (ROOT / "web/index.html").read_bytes()
    compressed = gzip.compress(html, compresslevel=9, mtime=0)
    rows = [", ".join(f"0x{x:02x}" for x in compressed[i:i + 16]) for i in range(0, len(compressed), 16)]
    write("main/fridge/web_embed.h", "#pragma once\n#include <cstddef>\ninline constexpr unsigned char kFridgeWebGzip[] = {\n    " + ",\n    ".join(rows) + "\n};\ninline constexpr std::size_t kFridgeWebGzipSize = sizeof(kFridgeWebGzip);\n")

    base = "main/boards/bread-compact-wifi-lcd"
    board = f"main/boards/{BOARD}"
    write(f"{board}/config.h", original(f"{base}/config.h"))
    source = original(f"{base}/compact_wifi_board_lcd.cc")
    source = replace_once(source, '#include "wifi_board.h"', '#include "wifi_board.h"\n#include "fridge_app.h"')
    source = replace_once(source, '#include "lamp_controller.h"\n', "")
    source = replace_once(source, "        static LampController lamp(LAMP_GPIO);", "        // Food tools are registered by FridgeApp; no unrelated lamp GPIO is driven.")
    source = source.replace("CompactWifiBoardLCD", "FridgeBreadS3")
    source = replace_once(source, "        InitializeTools();", "        InitializeTools();\n        FridgeApp::GetInstance().Start();")
    write(f"{board}/fridge_bread_s3.cc", source)
    options = [line.strip() for line in (ROOT / "firmware/sdkconfig.defaults.fridge").read_text().splitlines() if line.startswith("CONFIG_")]
    # The release profile is explicit for readers; upstream's board catalog
    # disallows repeating its 16 MB default in individual board descriptors.
    options = [option for option in options if option != "CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y"]
    if args.battery_adc:
        options = [s.replace("CONFIG_FRIDGE_BATTERY_ADC_ENABLED=n", "CONFIG_FRIDGE_BATTERY_ADC_ENABLED=y") for s in options]
    write(f"{board}/config.json", json.dumps({"type": BOARD, "target": "esp32s3", "builds": [{"name": BOARD, "sdkconfig_append": options}]}, indent=2) + "\n")
    write(f"{board}/README.md", "# Fridge Bread S3\n\nESP32-S3 N16R8, 240×240 ST7789 breadboard kit. GPIO mapping is unchanged from bread-compact-wifi-lcd. Food NVS occupies the last 256 KB. Built-in cloud firmware upgrade is disabled. See the parent overlay repository for wiring and installation instructions.\n")
    shutil.copy2(ROOT / "firmware/partitions.csv", UPSTREAM / "partitions/fridge-16m.csv")

    kconfig = original("main/Kconfig.projbuild")
    kconfig = replace_once(kconfig, "    config BOARD_TYPE_GENJUTECH_S3_1_54TFT\n", '    config BOARD_TYPE_FRIDGE_BREAD_S3\n        bool "Fridge Bread S3 N16R8 240x240"\n        depends on IDF_TARGET_ESP32S3\n    config BOARD_TYPE_GENJUTECH_S3_1_54TFT\n')
    kconfig = replace_once(kconfig, "    depends on BOARD_TYPE_BREAD_COMPACT_WIFI_LCD ||", "    depends on BOARD_TYPE_FRIDGE_BREAD_S3 || BOARD_TYPE_BREAD_COMPACT_WIFI_LCD ||")
    kconfig += '\nmenu "Fridge device"\n    config FRIDGE_BATTERY_ADC_ENABLED\n        bool "Enable GPIO1 battery voltage ADC (requires external divider)"\n        default n\nendmenu\n'
    write("main/Kconfig.projbuild", kconfig)
    cmake = original("main/CMakeLists.txt")
    cmake = replace_once(cmake, 'elseif(CONFIG_BOARD_TYPE_BREAD_COMPACT_WIFI_LCD)\n', 'elseif(CONFIG_BOARD_TYPE_FRIDGE_BREAD_S3)\n    set(BOARD_DIR "fridge-bread-s3")\n    set(BUILTIN_TEXT_FONT font_noto_sans_basic_16_4)\n    set(BUILTIN_ICON_FONT font_material_symbols_16_4)\n    set(DEFAULT_EMOJI_COLLECTION noto-color-emoji_32)\nelseif(CONFIG_BOARD_TYPE_BREAD_COMPACT_WIFI_LCD)\n')
    cmake = replace_once(cmake, "idf_component_register(SRCS ${SOURCES}", 'file(GLOB FRIDGE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/fridge/*.cc" "${CMAKE_CURRENT_SOURCE_DIR}/fridge/*.cpp")\nlist(APPEND SOURCES ${FRIDGE_SOURCES})\nlist(APPEND INCLUDE_DIRS "fridge")\nidf_component_register(SRCS ${SOURCES}')
    cmake = replace_once(cmake, "                    PRIV_REQUIRES\n", "                    PRIV_REQUIRES\n                        fridge_core\n                        esp_http_server\n                        nvs_flash\n                        esp_timer\n                        lwip\n")
    write("main/CMakeLists.txt", cmake)

    application = original("main/application.cc")
    application = replace_once(application, "if (ota_->HasNewVersion()) {", "// Fridge firmware is updated locally only; preserve the custom ledger and board.\n        if (false && ota_->HasNewVersion()) {")
    write("main/application.cc", application)
    ota = original("main/ota.cc")
    ota = replace_once(ota, '        cJSON *timezone_offset = cJSON_GetObjectItem(server_time, "timezone_offset");\n', "")
    ota = replace_once(ota, "            // 如果有时区偏移，计算本地时间\n            if (cJSON_IsNumber(timezone_offset)) {\n                ts += (timezone_offset->valueint * 60 * 1000); // 转换分钟为毫秒\n            }", "            // Store UTC epoch; the fridge service applies the local TZ when formatting.")
    write("main/ota.cc", ota)
    mcp = original("main/mcp_server.cc")
    mcp, count = re.subn(r'    // Firmware upgrade\n    AddUserOnlyTool\(\n        "self\.upgrade_firmware",.*?\n        \}\);', "    // Fridge firmware is updated locally; remote firmware replacement is disabled.", mcp, count=1, flags=re.S)
    if count != 1:
        raise RuntimeError("Missing firmware-upgrade tool patch anchor")
    mcp = replace_once(mcp, "                       (!context.modern ||\n                        (std::isfinite(value->valuedouble) &&\n                         std::trunc(value->valuedouble) == value->valuedouble &&\n                         value->valuedouble >= INT_MIN && value->valuedouble <= INT_MAX))) {", "                       (std::isfinite(value->valuedouble) &&\n                        std::trunc(value->valuedouble) == value->valuedouble &&\n                        value->valuedouble >= INT_MIN && value->valuedouble <= INT_MAX)) {")
    write("main/mcp_server.cc", mcp)
    print(f"Prepared {BOARD}; HTML {len(html)} bytes / gzip {len(compressed)} bytes; battery ADC {'on' if args.battery_adc else 'off'}")


if __name__ == "__main__":
    main()
