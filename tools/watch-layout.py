#!/usr/bin/env python3
"""Assemble and verify the 32 MiB ETOS layout before writing any device."""

import argparse
import binascii
import hashlib
import io
import os
from pathlib import Path
import struct
import sys

from esptool.bin_image import ESP32S3FirmwareImage

FLASH_SIZE = 32 * 1024 * 1024
SECTOR = 4096
TABLE_ADDRESS = 0x8000
LEGACY = {
    "nvs": (0x9000, 0x6000),
    "otadata": (0xF000, 0x2000),
    "phy_init": (0x11000, 0x1000),
    "ota_0": (0x20000, 0x600000),
    "ota_1": (0x620000, 0x600000),
    "littlefs_data": (0xC20000, 0x1200000),
}
LAYOUT = {
    "nvs": (0x9000, 0x6000),
    "otadata": (0xF000, 0x2000),
    "phy_init": (0x11000, 0x1000),
    "bootmgr": (0x20000, 0x160000),
    "ota_0": (0x180000, 0x600000),
    "ota_1": (0x780000, 0x600000),
    "littlefs_data": (0xD80000, 0x1280000),
}


def flash_map(data):
    sdk = Path(os.environ["IDF_PATH"])
    sys.path.insert(0, str(sdk / "components/partition_table"))
    import gen_esp32part

    gen_esp32part.offset_part_table = TABLE_ADDRESS
    table = gen_esp32part.PartitionTable.from_binary(data)
    table.verify()
    table.verify_size_fits(FLASH_SIZE)
    return {entry.name: (entry.offset, entry.size) for entry in table}


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def read_backup(directory):
    image = (directory / "flash.bin").read_bytes()
    expected = (directory / "SHA256SUMS").read_text().split()[0]
    if len(image) != FLASH_SIZE or sha256(image) != expected:
        raise ValueError("The original Flash backup failed size or SHA-256 validation")
    if flash_map(image[TABLE_ADDRESS:TABLE_ADDRESS + 0xC00]) != LEGACY:
        raise ValueError("The backup does not contain the supported legacy ETOS layout")
    return image


def partition(data, entry):
    offset, size = entry
    return data[offset:offset + size]


def firmware(image, name=None):
    parsed = ESP32S3FirmwareImage(io.BytesIO(image))
    if parsed.chip_id != 9 or not parsed.append_digest or parsed.stored_digest != parsed.calc_digest:
        raise ValueError("Invalid ESP32-S3 image digest")
    if parsed.checksum != parsed.calculate_checksum():
        raise ValueError("Invalid ESP32-S3 image checksum")
    if name and image[0x50:0x70].split(b"\0", 1)[0] != name:
        raise ValueError(f"Expected project {name.decode()}")
    return image[:parsed.data_length + 32]


def expanded_littlefs(image, size):
    from littlefs import LittleFS
    from littlefs.context import UserContext

    context = UserContext(size)
    context.buffer[:len(image)] = image

    def mount():
        # Open explicitly so a mount failure can never cause a format.
        fs = LittleFS(context=context, mount=False, block_size=SECTOR, block_count=0,
                      read_size=128, prog_size=128, cache_size=512, lookahead_size=128)
        fs.mount()
        return fs

    fs = mount()
    old_blocks = fs.fs_stat().block_count
    if old_blocks * SECTOR != len(image):
        raise ValueError("LittleFS on-disk size does not match its original partition")
    if old_blocks * SECTOR != size:
        fs.fs_grow(size // SECTOR)
    fs.unmount()
    fs = mount()
    if fs.fs_stat().block_count * SECTOR != size:
        raise ValueError("Expanded LittleFS failed the remount size check")
    fs.unmount()
    if context.buffer[2 * SECTOR:len(image)] != image[2 * SECTOR:]:
        raise ValueError("LittleFS expansion changed blocks outside the superblock pair")
    return bytes(context.buffer)


def ota_record(sequence, state):
    raw = struct.pack("<I", sequence)
    return (raw + b"\xff" * 20 + struct.pack("<II", state, binascii.crc32(raw, 0xFFFFFFFF))).ljust(SECTOR, b"\xff")


def insert(target, offset, size, contents, label):
    if not 0 < len(contents) <= size:
        raise ValueError(f"{label} does not fit its Flash region")
    target[offset:offset + size] = contents.ljust(size, b"\xff")


def assemble(main_build, recovery_build, backup=None):
    table = (recovery_build / "partition_table/partition-table.bin").read_bytes()
    if flash_map(table) != LAYOUT:
        raise ValueError("The recovery build partition table does not match the ETOS layout")
    main_table = (main_build / "partition_table/partition-table.bin").read_bytes()
    if table != main_table:
        raise ValueError("Main and recovery builds use different partition tables")
    loader = firmware((recovery_build / "bootloader/bootloader.bin").read_bytes())
    rescue = firmware((recovery_build / "watch_recovery.bin").read_bytes(), b"watch_recovery")
    primary = firmware((main_build / "watch.bin").read_bytes(), b"watch")
    target = bytearray(b"\xff" * FLASH_SIZE)
    if backup is not None:
        target[:0x20000] = backup[:0x20000]
        # Move the proven legacy A image to B. The old B had a different OS.
        secondary = firmware(partition(backup, LEGACY["ota_0"]), b"watch")
        storage = expanded_littlefs(partition(backup, LEGACY["littlefs_data"]), LAYOUT["littlefs_data"][1])
        # Sequence 3 maps to A and is a new image. Sequence 2 is the verified B fallback.
        ota = ota_record(3, 0) + ota_record(2, 2)
    else:
        secondary = None
        storage = (main_build / "littlefs_data.bin").read_bytes()
        if len(storage) != LAYOUT["littlefs_data"][1]:
            raise ValueError("Build the LittleFS seed for the 18.5 MiB partition")
        ota = ota_record(1, 0) + b"\xff" * SECTOR

    insert(target, 0, TABLE_ADDRESS, loader, "bootloader")
    insert(target, TABLE_ADDRESS, SECTOR, table, "partition table")
    for name, contents in (("otadata", ota), ("bootmgr", rescue), ("ota_0", primary), ("littlefs_data", storage)):
        insert(target, *LAYOUT[name], contents, name)
    if secondary is not None:
        insert(target, *LAYOUT["ota_1"], secondary, "ota_1")
    return target


def save_live_partition(directory, name, data):
    path = directory / f"{name}-live-{sha256(data)[:12]}.bin"
    if not path.exists():
        with open(path, "xb", opener=lambda filename, flags: os.open(filename, flags, 0o600)) as handle:
            handle.write(data)


def preserve_live_data(stub, target, backup, directory):
    address, size = LEGACY["nvs"]
    nvs = stub.read_flash(address, size)
    if nvs != partition(backup, LEGACY["nvs"]):
        save_live_partition(directory, "nvs", nvs)
        print("Saved newer live NVS; its Flash sectors will stay in place.", flush=True)
    target[address:address + size] = nvs

    address, size = LEGACY["littlefs_data"]
    storage = bytearray(partition(backup, LEGACY["littlefs_data"]))
    stride = 0x100000
    changed = False
    for offset in range(0, size, stride):
        length = min(stride, size - offset)
        expected = hashlib.md5(storage[offset:offset + length]).hexdigest()
        if stub.flash_md5sum(address + offset, length) != expected:
            storage[offset:offset + length] = stub.read_flash(address + offset, length)
            changed = True
    if changed:
        save_live_partition(directory, "littlefs", storage)
        insert(target, *LAYOUT["littlefs_data"],
               expanded_littlefs(storage, LAYOUT["littlefs_data"][1]), "live LittleFS")
        print("Saved and expanded newer live LittleFS.", flush=True)
    return nvs


def write_device(port, target, backup, backup_dir):
    import esptool
    from esptool.cmds import detect_flash_size

    rom = esptool.detect_chip(port, connect_attempts=4)
    try:
        if rom.CHIP_NAME != "ESP32-S3" or rom.secure_download_mode or rom.get_secure_boot_enabled() or rom.get_flash_encryption_enabled():
            raise ValueError("Expected an ESP32-S3 with plain Flash and normal ROM download access")
        stub = esptool.run_stub(rom)
        esptool.attach_flash(stub)
        if detect_flash_size(stub) != "32MB":
            raise ValueError("Target must have 32 MiB Flash")
        live_table = stub.read_flash(TABLE_ADDRESS, SECTOR)
        if backup is not None:
            if live_table != backup[TABLE_ADDRESS:TABLE_ADDRESS + SECTOR]:
                raise ValueError("Live legacy partition table differs from the backup")
            if stub.read_flash(LEGACY["ota_0"][0], SECTOR) != partition(backup, LEGACY["ota_0"])[:SECTOR]:
                raise ValueError("Live legacy system A differs from the backup")
            nvs = preserve_live_data(stub, target, backup, backup_dir)
        elif live_table != b"\xff" * SECTOR:
            raise ValueError("Fresh provisioning requires an erased device")

        # Write overlapping payload regions from high to low, then commit the
        # startup records, table and bootloader. No reset occurs between writes.
        stride = 0x200000
        for end in range(FLASH_SIZE, 0x20000, -stride):
            start = max(0x20000, end - stride)
            esptool.write_flash(stub, [(start, bytes(target[start:end]))])
        ota_address, ota_size = LAYOUT["otadata"]
        esptool.write_flash(stub, [(ota_address, bytes(target[ota_address:ota_address + ota_size]))])
        esptool.write_flash(stub, [(TABLE_ADDRESS, bytes(target[TABLE_ADDRESS:TABLE_ADDRESS + SECTOR]))])
        esptool.write_flash(stub, [(0, bytes(target[:TABLE_ADDRESS]))])
        if stub.read_flash(TABLE_ADDRESS, SECTOR) != target[TABLE_ADDRESS:TABLE_ADDRESS + SECTOR]:
            raise ValueError("New partition table failed readback")
        if backup is not None and stub.read_flash(*LAYOUT["nvs"]) != nvs:
            raise ValueError("NVS failed readback")
        esptool.reset_chip(stub)
    finally:
        rom._port.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--main-build", type=Path, default=Path("firmware/build"))
    parser.add_argument("--recovery-build", type=Path, default=Path("firmware/recovery/build"))
    parser.add_argument("--backup", type=Path, help="Directory with the legacy Flash image and SHA256SUMS")
    parser.add_argument("--output", type=Path, help="Create a sensitive, complete 32 MiB image at this path")
    parser.add_argument("--port", help="Write the validated layout to this device; omit for offline validation")
    args = parser.parse_args()
    if not (args.port or args.output):
        parser.error("Specify --output and/or --port")
    try:
        backup = read_backup(args.backup) if args.backup else None
        target = assemble(args.main_build, args.recovery_build, backup)
        if args.output:
            with open(args.output, "xb", opener=lambda path, flags: os.open(path, flags, 0o600)) as handle:
                handle.write(target)
            print(f"Prepared {args.output} ({len(target):,} bytes, SHA-256 {sha256(target)})", flush=True)
        if args.port:
            write_device(args.port, target, backup, args.backup)
    except (ImportError, KeyError, OSError, ValueError) as error:
        parser.exit(1, f"watch-layout: {error}\n")


if __name__ == "__main__":
    main()
