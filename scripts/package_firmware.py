#!/usr/bin/env python3
"""Copy only verified build outputs, plus hashes and flash offsets, for delivery."""
from __future__ import annotations

import hashlib
import gzip
import json
from pathlib import Path
import re
import shutil

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / ".cache/xiaozhi-upstream/build"


def main() -> None:
    upstream = BUILD.parent
    for source in (ROOT / "firmware").glob("fridge_app.*"):
        if source.read_bytes() != (upstream / "main/fridge" / source.name).read_bytes():
            raise SystemExit(f"Source changed during build: {source.name}; rerun scripts/build.sh")
    for source in (ROOT / "firmware/components/fridge_core").rglob("*"):
        if source.is_file():
            relative = source.relative_to(ROOT / "firmware/components/fridge_core")
            if source.read_bytes() != (upstream / "components/fridge_core" / relative).read_bytes():
                raise SystemExit(f"Core source changed during build: {relative}; rerun scripts/build.sh")
    header = (upstream / "main/fridge/web_embed.h").read_text()
    compressed = bytes(int(value, 16) for value in re.findall(r"0x([0-9a-f]{2})", header))
    if gzip.decompress(compressed) != (ROOT / "web/index.html").read_bytes():
        raise SystemExit("Dashboard changed during build; rerun scripts/build.sh")
    flash = json.loads((BUILD / "flasher_args.json").read_text())
    sdk = (BUILD.parent / "sdkconfig").read_text()
    for required in ("CONFIG_IDF_TARGET_ESP32S3=y", "CONFIG_BOARD_TYPE_FRIDGE_BREAD_S3=y", "CONFIG_LCD_ST7789_240X240=y", "CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y", "CONFIG_SPIRAM_MODE_OCT=y"):
        if required not in sdk.splitlines():
            raise SystemExit(f"Refusing to package a different hardware configuration: {required}")
    adc = "CONFIG_FRIDGE_BATTERY_ADC_ENABLED=y" in sdk
    destination = ROOT / "dist" / ("fridge-s3-adc" if adc else "fridge-s3")
    destination.mkdir(parents=True, exist_ok=True)
    files = []
    for offset, source in flash["flash_files"].items():
        source_path = BUILD / source
        relative = Path(source)
        if relative.is_absolute() or ".." in relative.parts:
            raise SystemExit(f"Unsafe build output path: {source}")
        target = destination / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(source_path, target)
        files.append({"path": relative.as_posix(), "offset": offset, "size": target.stat().st_size, "sha256": hashlib.sha256(target.read_bytes()).hexdigest()})
    merged = BUILD / "merged-binary.bin"
    if not merged.is_file():
        raise SystemExit("Missing merged-binary.bin; run the canonical build script first")
    if merged.stat().st_size > 0xFC0000:
        raise SystemExit("Merged image overlaps reserved food NVS; refusing to package it")
    shutil.copy2(merged, destination / merged.name)
    files.append({"path": merged.name, "offset": "0x0", "size": merged.stat().st_size, "sha256": hashlib.sha256(merged.read_bytes()).hexdigest()})
    metadata = {
        "board": "fridge-bread-s3", "chip": "esp32s3", "flash_mb": 16, "psram_mb": 8,
        "display": "ST7789 240x240", "battery_adc": adc,
        "upstream": json.loads((ROOT / "upstream.lock.json").read_text()),
        "files": files,
        "flash_settings": flash.get("flash_settings", {}),
        "tested_on_hardware": False,
        "warning": "Merged image is for initial installation and can clear Wi-Fi settings. Never erase flash to preserve the food ledger. Back up before changing partition layouts."
    }
    (destination / "manifest.json").write_text(json.dumps(metadata, ensure_ascii=False, indent=2) + "\n")
    (destination / "SHA256SUMS").write_text("".join(f"{f['sha256']}  {f['path']}\n" for f in files))
    shutil.copy2(ROOT / "scripts/flash.py", destination / "flash.py")
    for name in ("使用与接线.md", "小智角色提示词.txt"):
        shutil.copy2(ROOT / "docs" / name, destination / name)
    shutil.make_archive(str(destination), "zip", root_dir=destination)
    print(f"Packaged {destination}")


if __name__ == "__main__":
    main()
