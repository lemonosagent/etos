#!/usr/bin/env python3
"""Build ETOS from an explicit capability set, or infer it from Lua manifests."""

from __future__ import annotations

import argparse
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
FIRMWARE = ROOT / "firmware"
FEATURES = {
    "xiaozhi": "WatchXiaozhi",
    "weather": "WatchWeather",
}
CORE_SERVICES = {"WatchClock", "WatchSystem", "WatchUI", "WatchHardware", "WatchFiles"}
SYSTEM_APPS = ("files", "config", "photos")
BOARD = "esp32_s3_touch_amoled_1_75c"


def activate() -> None:
    if os.environ.get("IDF_PATH") and shutil.which("idf.py"):
        return
    candidates = [
        os.environ.get("WATCH_IDF_EXPORT", ""),
        str(Path.home() / ".espressif/etos-export.sh"),
        str(Path.home() / "esp-idf-v6.0.3/export.sh"),
    ]
    export = next((p for p in candidates if p and Path(p).is_file()), None)
    if not export:
        raise ValueError("Activate ESP-IDF v6.0.3 with its export.sh first")
    os.execv("/bin/bash", [
        "bash", "-c", 'source "$1" >/dev/null && exec python "$2" "${@:3}"',
        "etos-build", export, str(Path(__file__).resolve()), *sys.argv[1:],
    ])


def read_config(text: str) -> dict[str, str]:
    result = {}
    for line in text.splitlines():
        match = re.fullmatch(r"(CONFIG_\w+)=(.*)", line)
        disabled = re.fullmatch(r"# (CONFIG_\w+) is not set", line)
        if match:
            result[match[1]] = match[2]
        elif disabled:
            result[disabled[1]] = "n"
    return result


def config_lines(options: dict[str, str]) -> str:
    return "".join(
        f"# {key} is not set\n" if value == "n" else f"{key}={value}\n"
        for key, value in sorted(options.items())
    )


def update_config(path: Path, options: dict[str, str]) -> None:
    text = path.read_text() if path.exists() else ""
    current = read_config(text)
    if path.exists() and all(current.get(key, "n") == value for key, value in options.items()):
        return
    lines = []
    for line in text.splitlines():
        key = re.match(r"(?:# )?(CONFIG_\w+)(?:=| is not set)", line)
        if not key or key[1] not in options:
            lines.append(line)
    updated = "\n".join(lines) + "\n" + config_lines(options)
    if updated != text:
        path.write_text(updated)


def select_features(args: argparse.Namespace) -> tuple[dict[str, bool], list[str]]:
    manifests = {}
    for path in sorted((ROOT / "apps").glob("*/manifest.json")):
        data = json.loads(path.read_text())
        manifests[path.parent.name] = data
    if args.apps is not None and args.profile is not None:
        raise ValueError("Choose --apps or --profile, not both")
    selected = list(SYSTEM_APPS)
    required = set()
    enabled = dict.fromkeys(FEATURES, args.apps is None and args.profile != "core")
    if args.apps is not None:
        requested = [name.strip() for name in args.apps.split(",") if name.strip()]
        for name in requested:
            if name not in manifests:
                raise ValueError(f"Unknown app {name!r}; choose from {', '.join(manifests)}")
        selected = sorted(set(selected + requested))
        owners = {service: feature for feature, service in FEATURES.items()}
        for name in selected:
            for service in manifests[name].get("services", []):
                service = service["name"]
                if service in owners:
                    enabled[owners[service]] = True
                    required.add(owners[service])
                elif service not in CORE_SERVICES:
                    raise ValueError(f"App {name!r} requires an unmapped service {service!r}")
    conflict = set(args.enable) & set(args.disable)
    if conflict:
        raise ValueError(f"Features both enabled and disabled: {', '.join(sorted(conflict))}")
    for feature in args.enable:
        enabled[feature] = True
    for feature in args.disable:
        if feature in required:
            raise ValueError(f"Selected apps require {feature}; cannot disable it")
        enabled[feature] = False
    return enabled, selected


def board_options(trim: bool) -> tuple[dict[str, str], list[str]]:
    import yaml

    board = FIRMWARE / "managed_components/espressif__brookesia_hal_boards/boards/waveshare" / BOARD
    devices = yaml.safe_load((board / "board_devices.yaml").read_text())["devices"]
    chips = sorted({d["chip"].upper() for d in devices if d.get("type") == "audio_codec"})
    kconfig = (FIRMWARE / "managed_components/espressif__esp_codec_dev/Kconfig").read_text()
    defaults = {}
    for match in re.finditer(r"(?m)^\s*config (CODEC_\w+_SUPPORT)\s*\n(.*?)(?=\n\s*config |\nendmenu|\Z)", kconfig, re.S):
        default = re.search(r"(?m)^\s*default ([yn])\s*$", match[2])
        if default:
            defaults["CONFIG_" + match[1]] = default[1]
    if not defaults:
        raise ValueError("Could not read codec support options from the pinned component")
    for chip in chips:
        if f"CONFIG_CODEC_{chip}_SUPPORT" not in defaults:
            raise ValueError(f"Board codec {chip!r} has no build option")
    options = defaults if not trim else {
        symbol: "y" if symbol in {f"CONFIG_CODEC_{chip}_SUPPORT" for chip in chips} else "n"
        for symbol in defaults
    }
    return options, chips


def run(command: list[str]) -> None:
    print("+", " ".join(command), flush=True)
    subprocess.run(command, cwd=ROOT, check=True)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--profile", choices=["full", "core"], help="Default: full capabilities")
    parser.add_argument("--apps", help="Comma-separated app directory names; infer native services")
    parser.add_argument("--enable", action="append", choices=FEATURES, default=[])
    parser.add_argument("--disable", action="append", choices=FEATURES, default=[])
    parser.add_argument("--no-board-trim", action="store_true", help="Use upstream codec defaults for comparison")
    parser.add_argument("--diagnostics", choices=["compact", "full"], default="compact",
                        help="Keep assertion checks, with compact or full failure descriptions (default: compact)")
    parser.add_argument("--build-dir", type=Path, help="Use a separate, dedicated build directory")
    parser.add_argument("--activate", action="store_true", help="Make this successful build the default for flash-watch.sh")
    parser.add_argument("--plan", action="store_true", help="Print the resolved plan without building")
    args = parser.parse_args()
    enabled, apps = select_features(args)
    activate()
    lock_path = FIRMWARE / "build/.profiles.lock"
    lock_path.parent.mkdir(parents=True, exist_ok=True)
    with lock_path.open("a") as lock:
        # Component Manager updates one shared managed_components tree even
        # when SDKCONFIG and dependency locks live in separate build folders.
        fcntl.flock(lock, fcntl.LOCK_EX)
        build_profile(args, enabled, apps)


def build_profile(args: argparse.Namespace, enabled: dict[str, bool], apps: list[str]) -> None:
    board_defaults = FIRMWARE / "components/gen_bmgr_codes/board_manager.defaults"
    if not board_defaults.exists():
        if args.plan:
            raise ValueError("Run tools/prepare-watch.sh once before requesting a plan")
        run([str(ROOT / "tools/prepare-watch.sh")])
    options, chips = board_options(not args.no_board_trim)
    options.update({f"CONFIG_WATCH_FEATURE_{key.upper()}": "y" if value else "n" for key, value in enabled.items()})
    base = read_config(board_defaults.read_text() + "\n" + (FIRMWARE / "sdkconfig.defaults").read_text())
    options["CONFIG_ESP_SYSTEM_BBPLL_RECALIB"] = base["CONFIG_ESP_SYSTEM_BBPLL_RECALIB"]
    board_ble = any(base.get(symbol) == "y" for symbol in [
        "CONFIG_BROOKESIA_HAL_ADAPTOR_ENABLE_BLE_DEVICE", "CONFIG_BROOKESIA_HAL_ADAPTOR_ENABLE_BT_DEVICE",
    ])
    options["CONFIG_BT_ENABLED"] = "y" if board_ble else "n"
    options.update({
        "CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE": "y",
        "CONFIG_BOOTLOADER_WDT_DISABLE_IN_USER_CODE": "y",
        "CONFIG_BOOTLOADER_CUSTOM_RESERVE_RTC": "y",
        "CONFIG_BOOTLOADER_CUSTOM_RESERVE_RTC_SIZE": "0x4",
        "CONFIG_LV_FONT_DEFAULT_MONTSERRAT_14": "n",
        "CONFIG_LV_FONT_DEFAULT_MONTSERRAT_20": "y",
        "CONFIG_COMPILER_OPTIMIZATION_ASSERTIONS_ENABLE": "y" if args.diagnostics == "full" else "n",
        "CONFIG_COMPILER_OPTIMIZATION_ASSERTIONS_SILENT": "y" if args.diagnostics == "compact" else "n",
        "CONFIG_COMPILER_OPTIMIZATION_ASSERTIONS_DISABLE": "n",
    })
    plan = {
        "profile": args.profile or ("apps" if args.apps is not None else "full"),
        "apps": apps,
        "features": enabled,
        "services": sorted(CORE_SERVICES | {FEATURES[key] for key, value in enabled.items() if value}),
        "board": BOARD,
        "board_codecs": chips,
        "trim_board_codecs": not args.no_board_trim,
        "diagnostics": args.diagnostics,
        "config": dict(sorted(options.items())),
    }
    digest = hashlib.sha256(json.dumps(plan, sort_keys=True).encode()).hexdigest()[:10]
    name = plan["profile"] + "-" + digest
    build = (args.build_dir or FIRMWARE / "build/profiles" / name).resolve()
    if args.plan:
        print(json.dumps({**plan, "build_directory": str(build)}, ensure_ascii=False, indent=2))
        return
    build.mkdir(parents=True, exist_ok=True)
    marker = build / "watch-build-plan.json"
    if (build / "sdkconfig").exists() and not marker.exists():
        raise ValueError(f"{build} contains an unmanaged sdkconfig; use a fresh build directory")
    marker.write_text(json.dumps(plan, ensure_ascii=False, indent=2) + "\n")
    profile = build / "sdkconfig.profile"
    profile_text = "# Generated by tools/build-watch.py\n" + config_lines(options)
    if not profile.exists() or profile.read_text() != profile_text:
        profile.write_text(profile_text)
    config = build / "sdkconfig"
    update_config(config, options)
    lock = build / "dependencies.lock"
    if not lock.exists():
        shutil.copyfile(FIRMWARE / "dependencies.lock", lock)
    print(json.dumps({"features": enabled, "board_codecs": chips, "build": str(build)}, indent=2), flush=True)
    run([
        "idf.py", "-C", str(FIRMWARE), "-B", str(build),
        "-D", f"SDKCONFIG={config}", "-D", f"WATCH_EXTRA_DEFAULTS={profile}",
        "-D", f"WATCH_DEPENDENCIES_LOCK={lock}", "build",
    ])
    actual = read_config(config.read_text())
    mismatches = {key: [value, actual.get(key)] for key, value in options.items() if actual.get(key, "n") != value}
    if mismatches:
        raise ValueError(f"Kconfig did not accept requested options: {mismatches}")
    image = build / "watch.bin"
    result = {"image": str(image), "bytes": image.stat().st_size,
              "sha256": hashlib.sha256(image.read_bytes()).hexdigest(),
              "features": enabled, "diagnostics": args.diagnostics}
    (build / "watch-build-result.json").write_text(json.dumps(result, indent=2) + "\n")
    if args.activate or args.build_dir is None:
        active = FIRMWARE / "build/active-profile.json"
        active.parent.mkdir(parents=True, exist_ok=True)
        temporary = active.with_suffix(".tmp")
        temporary.write_text(json.dumps({"build_directory": str(build), **result}, indent=2) + "\n")
        temporary.replace(active)
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError, subprocess.CalledProcessError) as error:
        print(f"ETOS build: {error}", file=sys.stderr)
        sys.exit(1)
