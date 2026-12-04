#!/usr/bin/env bash
set -euo pipefail

root_dir="$(cd "$(dirname "$0")/.." && pwd)"
cd "$root_dir/firmware"

if ! command -v idf.py >/dev/null || [[ -z "${IDF_PATH:-}" ]]; then
    echo "Activate ESP-IDF v6.0.3 with its export.sh first." >&2
    exit 1
fi

generator=managed_components/espressif__esp_board_manager/gen_bmgr_config_codes.py
board=esp32_s3_touch_amoled_1_75c
board_dir="managed_components/espressif__brookesia_hal_boards/boards/waveshare/$board"

if [[ ! -f "$generator" || ! -f "$board_dir/board_devices.yaml" ]]; then
    echo "Downloading ESP-IDF components for the 1.75C board..."
    bootstrap_dir="$(mktemp -d)"
    trap 'rm -rf "$bootstrap_dir"' EXIT

    # Component Manager downloads the board sources before CMake resolves the
    # missing board components. Keep the intermediate config and lock temporary.
    if ! idf.py -B "$bootstrap_dir/build" \
        -D "SDKCONFIG=$bootstrap_dir/sdkconfig" \
        -D "WATCH_BOOTSTRAP_LOCK=$bootstrap_dir/dependencies.lock" reconfigure \
        >"$bootstrap_dir/configure.log" 2>&1; then
        if ! grep -Eq "Failed to resolve component '(gen_bmgr_codes|waveshare__esp_lcd_touch_cst9217)'" "$bootstrap_dir/configure.log"; then
            cat "$bootstrap_dir/configure.log" >&2
            exit 1
        fi
    fi
fi

if [[ ! -f "$generator" || ! -f "$board_dir/board_devices.yaml" ]]; then
    echo "Board Manager or the 1.75C board definition is missing after dependency setup." >&2
    exit 1
fi

python "$generator" -b "$PWD/$board_dir" --project-dir "$PWD"
