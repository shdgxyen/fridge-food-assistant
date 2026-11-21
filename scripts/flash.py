#!/usr/bin/env python3
"""Flash a prepared delivery folder with explicit mode and port.

No erase-flash command is issued. Use initial only for first installation; the
full image can reset normal XiaoZhi configuration, though the final food NVS
partition is not part of that image. Updates flash only the OTA-0 application;
this firmware disables network OTA and always uses the initial OTA-0 slot.
"""
import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import uuid


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True, help="Serial device, e.g. /dev/cu.usbmodem...")
    parser.add_argument("--mode", choices=("initial", "update"), required=True)
    parser.add_argument("--directory", type=Path, default=Path(__file__).resolve().parent)
    parser.add_argument("--initialize-ledger", action="store_true", help="Initial installation only: back up then erase the dedicated food partition. Existing food records will be cleared.")
    args = parser.parse_args()
    if args.initialize_ledger and args.mode != "initial":
        parser.error("--initialize-ledger is only allowed with --mode initial")
    directory = args.directory.resolve()
    manifest = json.loads((directory / "manifest.json").read_text())
    if manifest.get("board") != "fridge-bread-s3" or manifest.get("flash_mb") != 16:
        raise SystemExit("Unexpected firmware manifest")
    candidates = [f for f in manifest["files"] if f["path"] == "merged-binary.bin"] if args.mode == "initial" else [f for f in manifest["files"] if int(f["offset"], 0) == 0x20000]
    if len(candidates) != 1:
        raise SystemExit("Manifest must identify exactly one image for this mode")
    item = candidates[0]
    image = (directory / item["path"]).resolve()
    if not image.is_relative_to(directory) or hashlib.sha256(image.read_bytes()).hexdigest() != item["sha256"]:
        raise SystemExit("Firmware checksum/path check failed")
    base = [sys.executable, "-m", "esptool", "--chip", "esp32s3", "--port", args.port, "--baud", "460800"]
    if args.initialize_ledger:
        backups = Path.cwd() / "device_data"
        backups.mkdir(mode=0o700, exist_ok=True)
        stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%S")
        backup = backups / f"ledger-before-initial-{stamp}-{uuid.uuid4().hex[:8]}.bin"
        previous_umask = os.umask(0o077)
        try:
            subprocess.run(base + ["read-flash", "0xfc0000", "0x40000", str(backup)], check=True)
        finally:
            os.umask(previous_umask)
        if not backup.is_file() or backup.stat().st_size != 0x40000:
            raise SystemExit("Ledger backup failed size verification; nothing was erased")
        digest = hashlib.sha256(backup.read_bytes()).hexdigest()
        print(f"Saved ledger backup: {backup} (SHA256 {digest})")
        # Explicitly requested, bounded erase. Never reached for an update.
        subprocess.run(base + ["erase-region", "0xfc0000", "0x40000"], check=True)
    command = base + ["write-flash", item["offset"], str(image)]
    print(f"Flashing {args.mode}: {image.name}; ledger {'initialized after backup' if args.initialize_ledger else 'preserved'}")
    subprocess.run(command, check=True)


if __name__ == "__main__":
    main()
