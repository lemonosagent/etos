# ETOS

[简体中文](README.md) · **English**

**ESP32-S3 firmware and a Lua app platform for a round smartwatch.**

[License](LICENSE) · Source available for noncommercial learning, development, and testing

| First-boot watch face | Launcher | Quick controls |
| :---: | :---: | :---: |
| <img src="docs/screenshots/readme/watch-face.png" width="220" alt="ETOS watch face prompting for Wi-Fi on first boot"> | <img src="docs/screenshots/readme/launcher.png" width="220" alt="ETOS launcher with Settings, App Manager, Files, and Standby"> | <img src="docs/screenshots/readme/quick-controls.png" width="220" alt="ETOS quick controls with brightness and volume sliders"> |

[Tested hardware](#tested-hardware) · [Capabilities](#capabilities) · [Install on the watch](#install-on-the-watch) · [Use the watch](#use-the-watch) · [Install and build apps](#install-and-build-apps) · [License and distribution](#license-and-distribution)

ETOS provides an English and Simplified Chinese interface with edge gestures and hardware buttons. The ESP-IDF firmware runs the watch face, launcher, and system services. You can write extensions in Lua and install them as individual `.bpk` packages.

## Tested hardware

- **Waveshare ESP32-S3-Touch-AMOLED-1.75C**. The ETOS configuration uses 32 MiB of flash, 8 MiB of octal PSRAM, and a 466 × 466 round AMOLED touchscreen. The build and flashing steps below apply to this board.
- **Stopwatch**. This is the name of the other test device. Its exact board model is pending confirmation.

## Capabilities

| Feature | What you can do |
| --- | --- |
| **Watch faces and controls** | Switch between digital, analog, photo, and weather faces. Adjust brightness and volume from Quick Controls, and configure sleep, buttons, Wi-Fi, and BLE in Settings. Weather data requires QWeather credentials. |
| **Offline utilities** | Install Timer, Pomodoro, Stopwatch, Calculator, Breathe, Level, or Mic Test. Timer and Pomodoro can keep counting on the watch face and wake the display when time is up. |
| **Files, photos, and music** | Browse local content with the built-in Files and Photos apps. Import files or images with a browser on the local network. Install Music to play local PCM WAV files. |
| **Weather and voice** | Enter the region, API host, and API key for Weather in App Manager. Connect [ET Assistant](apps/xiaozhi/README.md) to Xiaozhi for voice conversations. |
| **Updates and recovery** | USB recovery manages two firmware slots. Updates write to the spare slot for a trial boot. You can also choose a slot from the recovery screen. |

| Calculator | Pomodoro | Watch face picker |
| :---: | :---: | :---: |
| <img src="docs/screenshots/migrated-apps/calculator.png" width="220" alt="ETOS calculator with a round-screen keypad"> | <img src="docs/screenshots/migrated-apps/pomodoro.png" width="220" alt="ETOS Pomodoro app set to a 25-minute focus session"> | <img src="docs/screenshots/readme/face-picker.png" width="220" alt="Digital watch face preview in the ETOS Standby picker"> |

## Install on the watch

You need the Waveshare board listed above, a USB data cable, and **ESP-IDF v6.0.3**. See the [device setup guide](docs/device-bringup.md#1-安装工具并构建) for toolchain setup, then build from source.

```bash
git clone https://github.com/lemonosagent/etos.git
cd etos
source /path/to/esp-idf/export.sh
tools/prepare-watch.sh
idf.py -C firmware build
```

**First install.** Verify the serial port and flash size. If the watch is running factory or other firmware, [back up the whole flash chip before erasing](docs/device-bringup.md#3-备份与首次刷机). Initial flashing provisions the bootloader, recovery system, ETOS, and a LittleFS image with Chinese fonts. Use the update process below for an existing ETOS watch. For an older partition layout, see [data-preserving migration](docs/device-bringup.md#旧版-etos-保数据迁移).

```bash
python -m serial.tools.list_ports -v
export WATCH_PORT=/dev/cu.usbmodemXXXX  # Replace with your device's serial port.
tools/flash-watch.sh init-flash "$WATCH_PORT"
```

**Update an existing ETOS watch.** Serve the web flasher locally with the command below. Open `http://127.0.0.1:8765/` in desktop Chrome or Edge, connect the watch, and select the built `firmware/build/watch.bin`. For a command-line update, hold the center of the screen while the watch starts to enter recovery, then run `tools/flash-watch.sh app-flash "$WATCH_PORT"`. Both methods require the ETOS recovery firmware with USB update support. [Browser update steps](docs/device-bringup.md#用浏览器更新-etos) · [Recovery firmware](firmware/recovery/README.md)

```bash
python3 -m http.server 8765 --bind 127.0.0.1 --directory tools/web-flash
```

## Use the watch

| Action | How |
| --- | --- |
| Open the launcher | Swipe up from the bottom edge of the watch face. With the default bindings, you can also press `BOOT`. |
| Open Quick Controls | Swipe down from the top edge for brightness and volume. |
| Go back | Swipe right from the left edge, or tap the back button where shown. |
| Change the watch face | Open **Standby** in the launcher, swipe left or right to preview, then tap **Set as Standby**. |
| Wake or turn off the display | Press `PWR` with the default bindings. You can change the assignments in Settings. |
| Connect, set the time, or switch languages | Connect to 2.4 GHz Wi-Fi in Settings for automatic time sync. The firmware currently uses UTC+8. Use **Settings → Language** to switch between English and Simplified Chinese. |
| Import photos | Choose **Import Photos** in Photos. Open the address shown on the watch from a device on the same network and enter the six-digit pairing code. |

## Install and build apps

1. Connect the watch and your computer or phone to the same Wi-Fi network. Open **App Manager** on the watch, visit the displayed address in a browser, and enter the **four-digit pairing code**.
2. Upload a `.bpk` package, then open the installed app from the launcher. You can also upload a single `.lua` file with ETOS lifecycle callbacks. Browser uploads accept packages up to 512 KiB. Use [USB installation](docs/runtime-app-guide.md#打包并安装倒计时) for larger packages.
3. To update an app and keep its data, keep the same `package.id`, bump the version, and select the option to replace the installed app with the same ID.

Try the Calculator app. With Node.js and npm installed, run the commands from the repo root and upload the resulting `.bpk` in App Manager.

```bash
npm install -g esp-brookesia-toolkit@1.1.0
mkdir -p apps/dist
brookesia pack --source-dir apps/calculator --output apps/dist/watch.app.calculator.bpk
```

To write your own app, start with the [Timer example](apps/timer/) and its `manifest.json`, `app/app.lua`, and `res/`. Use `WatchUI` for shared round-screen controls. Weather and Xiaozhi need their corresponding native firmware services. [App development guide](docs/runtime-app-guide.md) · [Firmware build profiles](docs/firmware-build-profiles.md) · [Virtual watch development](docs/virtual-watch-development.md)

## License and distribution

You may build, modify, and share original ETOS material for noncommercial learning, development, evaluation, or testing. Keep the copyright notices and full license when sharing, and identify your changes. Commercial use and production deployment are prohibited. The OSI Open Source Definition requires allowing commercial use, so ETOS describes these terms as source available. [ETOS Noncommercial Testing License](LICENSE) · [OSI Open Source Definition](https://opensource.org/osd)

Third-party code and fonts are subject to their respective rights and terms. The initial 1.0 release includes the system, Lua apps, weather, and voice features. Its firmware source excludes the AirPlay receiver. [Font licenses](firmware/main/fonts/LICENSE.txt)

## Project resources

| Area | Resources |
| --- | --- |
| [`firmware/`](firmware/) | System firmware and board configuration · [Architecture](docs/architecture.md) · [Recovery](firmware/recovery/README.md) |
| [`apps/`](apps/) | Lua app source, manifests, and assets |
| [`tools/`](tools/) | Build, flashing, and USB utilities |
| [`docs/`](docs/) | [Round-screen design](docs/design-system.md) · [Battery and charging](docs/battery-soc-algorithm.md) |
| Hardware | [Waveshare board documentation](https://docs.waveshare.net/ESP32-S3-Touch-AMOLED-1.75C/) · [Official example source](https://github.com/waveshareteam/ESP32-S3-Touch-AMOLED-1.75C/tree/9b295b183746e96dad519f47575b787a014b3fec) |
| Third-party material | [Upstream notice and licenses](firmware/components/iphone_bridge/README.md) · [Font licenses](firmware/main/fonts/LICENSE.txt) |
