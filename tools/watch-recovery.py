#!/usr/bin/env python3
"""Talk to the ETOS recovery image over the ESP32-S3 USB serial port."""

import argparse
import hashlib
from pathlib import Path
import re
import sys
import time

import serial


class RecoveryError(Exception):
    pass


def line(port):
    data = port.readline()
    if not data.endswith(b"\n"):
        raise RecoveryError("No complete reply from the recovery firmware")
    return data.decode("ascii", errors="replace").strip()


def expect(port, prefix):
    for _ in range(4):
        reply = line(port)
        if reply.startswith("OK RECOVERY/1 "):
            read_status_lines(port, reply)
        elif reply.startswith(prefix):
            return reply
        else:
            raise RecoveryError(reply)
    raise RecoveryError("Received status replies without a command result")


def send(port, command):
    port.write(f"{command}\n".encode("ascii"))


def read_status(port):
    deadline = time.monotonic() + 15
    port.timeout = 1
    send(port, "\nstatus")
    while time.monotonic() < deadline:
        data = port.readline()
        if data.startswith(b"OK RECOVERY/1 ") and data.endswith(b"\n"):
            break
        if not data:
            send(port, "status")
    else:
        raise RecoveryError("No reply from the recovery firmware")
    port.timeout = 15
    return read_status_lines(port, data.decode("ascii", errors="replace").strip())


def read_status_lines(port, header):
    messages = [header]
    for _ in range(2):
        reply = line(port)
        if reply == "END":
            return messages
        if not reply.startswith("SLOT "):
            raise RecoveryError(reply)
        messages.append(reply)
    if line(port) != "END":
        raise RecoveryError("Unexpected end of recovery status")
    return messages


def flash(port, slot, path):
    size_limit = 6 * 1024 * 1024
    with path.open("rb") as source:
        image = source.read(size_limit + 1)
    if not 4096 <= len(image) <= size_limit:
        raise RecoveryError("Firmware must be a standalone ETOS app image no larger than 6 MiB")
    digest = hashlib.sha256(image).hexdigest()
    send(port, f"flash {slot} {len(image)} {digest}")
    expect(port, "READY 4096")
    for offset in range(0, len(image), 4096):
        port.write(image[offset:offset + 4096])
        if offset + 4096 < len(image):
            if expect(port, "ACK") != "ACK":
                raise RecoveryError("Unexpected block acknowledgement")
            if (offset + 4096) % (512 * 1024) == 0:
                print(f"Sent {offset + 4096:,}/{len(image):,} bytes", flush=True)
    print(expect(port, "OK "))


def backup(port, path, size):
    with path.open("xb") as output:
        send(port, f"backup {size}")
        if expect(port, "DATA ") != f"DATA {size}":
            raise RecoveryError("Device reported the wrong backup size")
        remaining = size
        while remaining:
            requested = min(remaining, 4096)
            data = port.read(requested)
            if len(data) != requested:
                raise RecoveryError(f"Backup interrupted after {size - remaining:,} bytes")
            output.write(data)
            remaining -= len(data)
        print(expect(port, "OK "))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("status")
    commands.add_parser("names", help="List image names and identifiers for A/B")
    rename = commands.add_parser("rename", help="Name an image, or omit the name to clear it")
    rename.add_argument("slot", choices=("A", "B"))
    rename.add_argument("name", nargs="?", default="")
    commands.add_parser("health")
    commands.add_parser("boot").add_argument("slot", choices=("A", "B", "default"))
    commands.add_parser("once").add_argument("slot", choices=("A", "B"))
    update = commands.add_parser("flash")
    update.add_argument("slot", choices=("A", "B", "auto"))
    update.add_argument("image", type=Path)
    export = commands.add_parser("backup")
    export.add_argument("image", type=Path)
    export.add_argument("--size", type=int, required=True, help="Size in bytes from status (or smaller for a partial read)")
    args = parser.parse_args()
    if args.command == "rename":
        args.name = args.name.strip()
        if not re.fullmatch(r"[A-Za-z0-9 ._-]{0,24}", args.name):
            parser.error("Names may use up to 24 ASCII letters, digits, spaces, dots, dashes or underscores")

    try:
        with serial.Serial(args.port, baudrate=115200, timeout=15, write_timeout=15) as port:
            # Releasing DTR while RTS is asserted resets the ESP32-S3.
            port.rts = False
            port.dtr = False
            port.reset_input_buffer()
            state = read_status(port)
            if args.command == "status":
                print("\n".join(state))
            elif args.command == "names":
                send(port, "names")
                print("\n".join(read_status_lines(port, expect(port, "OK NAMES"))))
            elif args.command == "rename":
                command = f"rename {args.slot}"
                send(port, f"{command} {args.name}" if args.name else command)
                print(expect(port, "OK name saved"))
            elif args.command == "health":
                send(port, "health")
                print("\n".join(read_status_lines(port, expect(port, "OK HEALTH "))))
            elif args.command in ("boot", "once"):
                send(port, f"{args.command} {args.slot}")
                print(expect(port, "OK "))
            elif args.command == "flash":
                flash(port, args.slot, args.image)
            else:
                if not 0 < args.size <= 32 * 1024 * 1024:
                    parser.error("--size must be between 1 byte and 32 MiB")
                backup(port, args.image, args.size)
    except (OSError, RecoveryError, serial.SerialException) as error:
        print(f"Recovery: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
