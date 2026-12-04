"""Serialize host bridge requests to the watch's single USB session."""
import fcntl
import hashlib
import json
import re
import secrets
import sys
from pathlib import Path
from tempfile import gettempdir

source = Path.home() / ".cache/watch-firmware/brookesia/tools/brookesia_usb/src"
if source.is_dir():
    sys.path.insert(0, str(source))

from brookesia_usb.cli import UsbClient


class WatchClient(UsbClient):
    def read_json(self):
        for _ in range(128):
            line = self.serial.readline()
            if not line:
                raise TimeoutError("No USB response")
            # Startup logs already queued in the console can precede a control reply.
            if re.match(rb"(?:\x1b\[[0-9;]+m)?[IWEVD] \(\d+\) ", line):
                continue
            try:
                response = json.loads(line)
            except (json.JSONDecodeError, UnicodeDecodeError):
                if self.session_active:
                    raise
                continue
            if isinstance(response, dict):
                return response
        raise RuntimeError("No USB control reply in serial output")


def call_watch(port, service, function, args=None):
    device = str(Path(port).resolve()).replace("/dev/tty.", "/dev/cu.", 1)
    key = hashlib.sha256(device.encode()).hexdigest()[:24]
    try:
        with (Path(gettempdir()) / ("etos-watch-" + key + ".lock")).open("a") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            with WatchClient(port, 115200, 4) as watch:
                watch.request_id = secrets.randbelow((1 << 31) - 1) + 1
                watch.hello()
                return watch.call(service, function, args or {})
    except (OSError, TimeoutError, RuntimeError, ValueError) as error:
        print(f"[watch] {service}.{function} failed: {error}", file=sys.stderr)
        return None
