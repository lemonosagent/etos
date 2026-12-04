"""Capability inference must never remove a selected app's native provider."""

import argparse
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch


spec = importlib.util.spec_from_file_location("build_watch", Path(__file__).parents[1] / "build-watch.py")
build = importlib.util.module_from_spec(spec)
spec.loader.exec_module(build)
flash_spec = importlib.util.spec_from_file_location("flash_watch_app", Path(__file__).parents[1] / "flash-watch-app.py")
flash_app = importlib.util.module_from_spec(flash_spec)
flash_spec.loader.exec_module(flash_app)


def arguments(**kwargs):
    values = dict(apps=None, profile=None, enable=[], disable=[])
    values.update(kwargs)
    return argparse.Namespace(**values)


class BuildSelectionTest(unittest.TestCase):
    def test_selected_apps_bring_only_their_optional_services(self):
        features, apps = build.select_features(arguments(apps="timer,xiaozhi,nomi"))
        self.assertEqual(features, dict(xiaozhi=True, weather=False))
        self.assertTrue(set(build.SYSTEM_APPS).issubset(apps))

    def test_cannot_remove_a_selected_apps_provider(self):
        with self.assertRaisesRegex(ValueError, "require xiaozhi"):
            build.select_features(arguments(apps="xiaozhi", disable=["xiaozhi"]))

    def test_unknown_apps_do_not_silently_generate_core_firmware(self):
        with self.assertRaisesRegex(ValueError, "Unknown app"):
            build.select_features(arguments(apps="misspelled-app"))

    def test_explicit_capability_can_be_kept_without_its_lua_package(self):
        features, _ = build.select_features(arguments(apps="calculator", enable=["weather"]))
        self.assertEqual(features, dict(xiaozhi=False, weather=True))

    def test_default_keeps_all_existing_capabilities(self):
        features, _ = build.select_features(arguments())
        self.assertEqual(features, dict(xiaozhi=True, weather=True))

    def test_nomi_uses_only_core_services(self):
        features, _ = build.select_features(arguments(apps="nomi"))
        self.assertFalse(any(features.values()))

    def test_profile_switch_replaces_both_forms_of_old_values(self):
        with tempfile.TemporaryDirectory() as temporary:
            config = Path(temporary) / "sdkconfig"
            config.write_text('CONFIG_BT_ENABLED=y\n# CONFIG_WATCH_FEATURE_WEATHER is not set\nCONFIG_OTHER_SETTING="keep"\n')
            build.update_config(config, {"CONFIG_BT_ENABLED": "n", "CONFIG_WATCH_FEATURE_WEATHER": "y"})
            expected = {"CONFIG_BT_ENABLED": "n", "CONFIG_WATCH_FEATURE_WEATHER": "y", "CONFIG_OTHER_SETTING": '"keep"'}
            self.assertEqual(build.read_config(config.read_text()), expected)
            first = config.read_text()
            build.update_config(config, {"CONFIG_BT_ENABLED": "n", "CONFIG_WATCH_FEATURE_WEATHER": "y"})
            self.assertEqual(config.read_text(), first)

    def test_board_only_enables_the_codecs_named_by_its_hardware(self):
        with tempfile.TemporaryDirectory() as temporary:
            firmware = Path(temporary)
            board = firmware / "managed_components/espressif__brookesia_hal_boards/boards/waveshare" / build.BOARD
            board.mkdir(parents=True)
            (board / "board_devices.yaml").write_text(
                "devices:\n  - {type: audio_codec, chip: es8311}\n  - {type: audio_codec, chip: es7210}\n"
            )
            codec = firmware / "managed_components/espressif__esp_codec_dev"
            codec.mkdir(parents=True)
            (codec / "Kconfig").write_text(
                "menu codec\n"
                "config CODEC_ES8311_SUPPORT\n    bool\n    default y\n"
                "config CODEC_ES7210_SUPPORT\n    bool\n    default y\n"
                "config CODEC_ES8389_SUPPORT\n    bool\n    default y\nendmenu\n"
            )
            with patch.object(build, "FIRMWARE", firmware):
                options, chips = build.board_options(True)
                self.assertEqual(chips, ["ES7210", "ES8311"])
                self.assertEqual(options["CONFIG_CODEC_ES8389_SUPPORT"], "n")
                self.assertEqual(options["CONFIG_CODEC_ES8311_SUPPORT"], "y")
                untrimmed, _ = build.board_options(False)
                self.assertEqual(untrimmed["CONFIG_CODEC_ES8389_SUPPORT"], "y")
                (board / "board_devices.yaml").write_text("devices:\n  - {type: audio_codec, chip: unknown}\n")
                with self.assertRaisesRegex(ValueError, "no build option"):
                    build.board_options(True)

    def test_flash_uses_the_activated_profile_for_build_and_write(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            tools = root / "tools"
            tools.mkdir()
            shutil.copyfile(build.ROOT / "tools/flash-watch.sh", tools / "flash-watch.sh")
            (tools / "watch-recovery.py").write_text(
                'import os,sys,json\n'
                'with open(os.environ["ETOS_TEST_LOG"], "a") as output:\n'
                '    output.write(json.dumps(sys.argv[1:])+"\\n")\n'
            )
            profile = root / "firmware/build/profile with spaces"
            profile.mkdir(parents=True)
            (profile / "watch-build-plan.json").write_text("{}")
            (profile.parent / "active-profile.json").write_text(json.dumps({"build_directory": str(profile)}))
            binaries = root / "bin"
            binaries.mkdir()
            (binaries / "idf.py").write_text(
                '#!/usr/bin/env python3\nimport os,sys,json\n'
                'with open(os.environ["ETOS_TEST_LOG"], "a") as output:\n'
                '    output.write(json.dumps(sys.argv[1:])+"\\n")\n'
            )
            (binaries / "brookesia-usb").write_text("#!/bin/sh\nexit 0\n")
            for executable in binaries.iterdir():
                executable.chmod(0o755)
            log = root / "calls.jsonl"
            env = {**os.environ, "PATH": str(binaries) + os.pathsep + os.environ["PATH"], "ETOS_TEST_LOG": str(log)}
            env.pop("WATCH_BUILD_DIR", None)
            subprocess.run(["/bin/bash", str(tools / "flash-watch.sh"), "app-flash", "/dev/null"],
                           env=env, check=True, capture_output=True, text=True)
            calls = [json.loads(line) for line in log.read_text().splitlines()]
            self.assertEqual(calls, [
                ["-B", str(profile), "app"],
                ["--port", "/dev/null", "flash", "auto", str(profile / "watch.bin")],
                ["--port", "/dev/null", "boot", "default"],
            ])

    def test_app_flash_rejects_bootmgr_at_legacy_ota_offset(self):
        bootmgr = SimpleNamespace(name="bootmgr", offset=0x20000, size=0x160000, type=0, subtype=0)
        ota = SimpleNamespace(name="ota_0", offset=0x180000, size=0x600000, type=0, subtype=0x10)
        with self.assertRaisesRegex(ValueError, "not the start of an A/B application partition"):
            flash_app.verify_ota_target([bootmgr, ota], 0x20000, 0x100000)
        self.assertIs(flash_app.verify_ota_target([bootmgr, ota], 0x180000, 0x5A0000), ota)
        with self.assertRaisesRegex(ValueError, "does not fit"):
            flash_app.verify_ota_target([bootmgr, ota], 0x180000, 0x600001)


if __name__ == "__main__":
    unittest.main()
