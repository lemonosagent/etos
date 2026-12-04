#!/usr/bin/env python3
"""Verify the live OTA partition before writing an ETOS application image."""

import argparse
import json
import os
from pathlib import Path
import sys


def verify_ota_target(partitions, offset, image_size):
    target = next((partition for partition in partitions if partition.offset == offset), None)
    if target is None or target.type != 0 or target.subtype not in (0x10, 0x11):
        raise ValueError(f"{offset:#x} is not the start of an A/B application partition")
    if not 0 < image_size <= target.size:
        raise ValueError(f"Application image does not fit in {target.name} at {offset:#x}")
    return target


def flash_app(port, build):
    from esptool.cmds import attach_flash, read_flash, reset_chip, run_stub, write_flash
    from esptool.targets.esp32s3 import ESP32S3ROM

    sys.path.insert(0, str(Path(os.environ["IDF_PATH"]) / "components/partition_table"))
    import gen_esp32part

    arguments = json.loads((build / "flasher_args.json").read_text())
    app = arguments["app"]
    table = arguments["partition-table"]
    offset = int(app["offset"], 0)
    table_offset = int(table["offset"], 0)
    gen_esp32part.offset_part_table = table_offset
    image = (build / app["file"]).read_bytes()
    planned = gen_esp32part.PartitionTable.from_binary((build / table["file"]).read_bytes())
    planned.verify()
    expected = verify_ota_target(planned, offset, len(image))
    if app["encrypted"] != "false" or image[0] != 0xE9:
        raise ValueError("Expected an unencrypted ESP application image")

    device = ESP32S3ROM(port)
    connected = False
    try:
        device.connect(arguments["extra_esptool_args"]["before"])
        connected = True
        if device.get_flash_encryption_enabled():
            raise ValueError("App-only flashing requires an unencrypted diagnostic connection")
        device = run_stub(device)
        attach_flash(device)
        device.change_baud(460800)
        live = gen_esp32part.PartitionTable.from_binary(read_flash(device, table_offset, 0x1000, no_progress=True))
        live.verify()
        target = verify_ota_target(live, offset, len(image))
        if target.subtype != expected.subtype or target.size != expected.size or target.encrypted:
            raise ValueError(f"The device partition at {offset:#x} differs from the build's OTA partition")
        print(f"Verified device target {target.name} at {offset:#x}", flush=True)
        write_flash(device, [(offset, image)], **arguments["flash_settings"])
    finally:
        try:
            if connected:
                reset_chip(device, arguments["extra_esptool_args"]["after"])
        finally:
            device._port.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port")
    parser.add_argument("build", type=Path)
    args = parser.parse_args()
    try:
        flash_app(args.port, args.build)
    except (KeyError, OSError, ValueError) as error:
        parser.exit(1, f"App flash failed: {error}\n")


if __name__ == "__main__":
    main()
