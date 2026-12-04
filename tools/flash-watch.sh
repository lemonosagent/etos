#!/usr/bin/env bash
set -euo pipefail

target="${1:-app-flash}"
port="${2:-${WATCH_PORT:-}}"
root_dir="$(cd "$(dirname "$0")/.." && pwd)"

usage() {
    cat <<'EOF'
Usage: tools/flash-watch.sh [app-flash|flash|init-flash|install-fonts] [PORT]
  app-flash   Write the inactive system slot and trial boot it (default).
  flash       Same slot-only update as app-flash.
  init-flash  Provision an erased watch with the recovery system, ETOS and LittleFS.
  install-fonts  Stage the Chinese fonts over USB. Restart to apply.

PORT defaults to WATCH_PORT, or the only /dev/cu.usbmodem* device on macOS.
For flashing, activate ESP-IDF or set WATCH_IDF_EXPORT to its export.sh.
Uses the last activated build-watch.py profile, or WATCH_BUILD_DIR if set.
For install-fonts, install brookesia-usb.
EOF
}

watch_usb() {
    if command -v brookesia-usb >/dev/null; then
        brookesia-usb "$@"
    else
        local usb_src="${BROOKESIA_USB_SRC:-$HOME/.cache/watch-firmware/brookesia/tools/brookesia_usb/src}"
        if [[ ! -d "$usb_src" ]]; then
            echo "Install brookesia-usb, or set BROOKESIA_USB_SRC to its source directory." >&2
            return 1
        fi
        PYTHONPATH="$usb_src${PYTHONPATH:+:$PYTHONPATH}" python3 -m brookesia_usb.cli "$@"
    fi
}

case "$target" in
    -h|--help) usage; exit 0 ;;
    app-flash|flash|init-flash|install-fonts) ;;
    *) usage >&2; exit 2 ;;
esac
if (( $# > 2 )); then
    usage >&2
    exit 2
fi

if [[ -z "$port" ]]; then
    shopt -s nullglob
    ports=(/dev/cu.usbmodem*)
    if (( ${#ports[@]} != 1 )); then
        echo "Specify the watch serial port or set WATCH_PORT." >&2
        exit 2
    fi
    port="${ports[0]}"
fi
if [[ ! -c "$port" ]]; then
    echo "Serial port unavailable: $port" >&2
    exit 2
fi

if [[ "$target" == "install-fonts" ]]; then
    font_dir="$root_dir/firmware/littlefs/system/fonts"
    fonts=(watch_zh_20.wfnt watch_zh_28.wfnt)
    for font in "${fonts[@]}"; do
        if [[ ! -s "$font_dir/$font" ]]; then
            echo "Font is missing or empty: $font_dir/$font" >&2
            exit 1
        fi
    done
    for font in "${fonts[@]}"; do
        # The upload root is /littlefs. The loader validates and promotes from usb/ on boot.
        watch_usb --port "$port" put "$font_dir/$font" "usb/system/fonts/$font" --overwrite
    done
    echo "Chinese fonts staged. Restart the watch to apply them."
    exit 0
fi

if ! command -v idf.py >/dev/null; then
    default_export="$HOME/.cache/watch-firmware/esp-idf/export.sh"
    idf_export="${WATCH_IDF_EXPORT:-$default_export}"
    if [[ ! -f "$idf_export" ]]; then
        echo "Activate ESP-IDF v6.0.3 or set WATCH_IDF_EXPORT." >&2
        exit 1
    fi
    # shellcheck disable=SC1090
    source "$idf_export"
fi

cd "$root_dir/firmware"

build_args=()
build_dir="${WATCH_BUILD_DIR:-}"
if [[ -z "$build_dir" && -f "$root_dir/firmware/build/active-profile.json" ]]; then
    build_dir="$(python3 - "$root_dir/firmware/build/active-profile.json" <<'PY'
import json
import sys
with open(sys.argv[1]) as source:
    print(json.load(source)["build_directory"])
PY
    )"
fi
if [[ -n "$build_dir" ]]; then
    if [[ "$build_dir" != /* ]]; then build_dir="$root_dir/$build_dir"; fi
    if [[ ! -f "$build_dir/watch-build-plan.json" ]]; then
        echo "Build profile unavailable: $build_dir. Run tools/build-watch.py first." >&2
        exit 1
    fi
    build_args=(-B "$build_dir")
    echo "[flash-watch] Using build profile: $build_dir"
else
    build_dir="$root_dir/firmware/build"
fi

if [[ "$target" == "init-flash" ]]; then
    idf.py "${build_args[@]}" build check_init_fonts littlefs_littlefs_data_bin
    idf.py -C "$root_dir/firmware/recovery" build
    cd "$root_dir"
    exec python3 "$root_dir/tools/watch-layout.py" --main-build "$build_dir" --port "$port"
fi

idf.py "${build_args[@]}" app
# A watch already in recovery can proceed even if the ETOS service is unavailable.
if watch_usb --port "$port" --timeout 3 call WatchSystem RestartToRecovery '{}' >/dev/null 2>&1; then
    sleep 2
fi
python3 "$root_dir/tools/watch-recovery.py" --port "$port" flash auto "$build_dir/watch.bin"
python3 "$root_dir/tools/watch-recovery.py" --port "$port" boot default
