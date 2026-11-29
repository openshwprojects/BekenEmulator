"""Build the real ESP-IDF Bluetooth controller/VHCI fixture with installed tools.

Activate an ESP-IDF 5.x environment first, then run:
  python tests/esp/build_bt_smoke.py --idf-path /path/to/esp-idf --jobs 4
  esp_firmware --firmware build/esp-bt-smoke/esp_bt_smoke_flash.bin --chip ESP32 \
    --boot-marker "Loaded app from partition" --app-marker BT_HCI_VERSION_OK

Supply ESP32_ROM for the simulator: this fixture needs the actual Bluetooth ROM.
Success requires genuine controller HCI Reset and Read Local Version command
complete events. This tests controller initialization/transport, not BLE air
traffic. Existing SDK/compiler/Python dependencies are used without downloading
or modifying installed packages. All generated files stay in the output folder.
"""
import argparse
import os
from pathlib import Path
import shutil
import sys
from idf_fixture import describe_build, merge_firmware, run, sha256


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--idf-path", type=Path, default=os.environ.get("IDF_PATH"))
    parser.add_argument("--output", type=Path, default=Path("build/esp-bt-smoke"))
    parser.add_argument("--mode", choices=("ble", "classic", "btdm"), default="ble")
    parser.add_argument("--modem-sleep", action="store_true",
                        help="enable controller modem sleep and idle before each HCI command")
    parser.add_argument("--advertising", action="store_true",
                        help="also request nonconnectable BLE advertising (command acceptance only)")
    parser.add_argument("--connectable-advertising", action="store_true",
                        help="advertise connectably and require a real LE connection and received ACL data")
    parser.add_argument("--scanning", action="store_true",
                        help="require a genuine LE Advertising Report from passive scanning")
    parser.add_argument("--active-scanning", action="store_true",
                        help="enable active BLE scanning and require actual scan-response reports")
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--merge-only", action="store_true",
                        help="merge an existing build and record its provenance")
    args = parser.parse_args()
    args.scanning = args.scanning or args.active_scanning
    args.advertising = args.advertising or args.connectable_advertising
    if not args.idf_path or args.jobs < 1:
        parser.error("provide --idf-path (or IDF_PATH) and a positive --jobs count")
    if (args.advertising or args.scanning) and args.mode == "classic":
        parser.error("advertising/scanning requires BLE or BTDM controller mode")
    if args.advertising and args.scanning:
        parser.error("use separate fixtures for advertising and scanning")
    sdk = args.idf_path.resolve()
    idf = sdk / "tools/idf.py"
    if not idf.is_file():
        parser.error(f"ESP-IDF tools/idf.py is missing: {idf}")
    source = Path(__file__).resolve().with_name("bt_smoke")
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    modes = {"ble": "BLE_ONLY", "classic": "BR_EDR_ONLY", "btdm": "BTDM"}
    config = output / "sdkconfig"
    required_mode = "CONFIG_BTDM_CTRL_MODE_" + modes[args.mode] + "=y"
    if config.is_file() and required_mode not in config.read_text(encoding="utf-8").splitlines():
        parser.error("existing SDK configuration has a different controller mode; use a separate --output folder")
    if config.is_file() and (("CONFIG_BTDM_CTRL_MODEM_SLEEP=y" in config.read_text(encoding="utf-8").splitlines()) != args.modem_sleep):
        parser.error("existing SDK configuration has a different modem-sleep setting; use a separate --output folder")
    env = dict(os.environ, IDF_PATH=str(sdk), IDF_TARGET="esp32",
               IDF_COMPONENT_MANAGER="0", CMAKE_BUILD_PARALLEL_LEVEL=str(args.jobs))
    if not args.merge_only:
        ninja = shutil.which("ninja")
        if not ninja or not shutil.which("cmake"):
            parser.error("activate the installed ESP-IDF environment (CMake/Ninja are required)")
        mode_defaults = output / "controller-mode.defaults"
        mode_defaults.write_text("".join("CONFIG_BTDM_CTRL_MODE_" + name + "=" +
                                         ("y" if name == modes[args.mode] else "n") + "\n"
                                         for name in modes.values()) +
                                 "CONFIG_BTDM_CTRL_MODEM_SLEEP=" + ("y" if args.modem_sleep else "n") + "\n",
                                 encoding="utf-8")
        run([sys.executable, idf, "-C", source, "-B", output,
             "-D", "SDKCONFIG=" + str(config),
             "-D", "BT_SMOKE_ADVERTISING=" + ("ON" if args.advertising else "OFF"),
             "-D", "BT_SMOKE_CONNECTABLE_ADVERTISING=" + ("ON" if args.connectable_advertising else "OFF"),
             "-D", "BT_SMOKE_SCANNING=" + ("ON" if args.scanning else "OFF"),
             "-D", "BT_SMOKE_ACTIVE_SCANNING=" + ("ON" if args.active_scanning else "OFF"),
             "-D", "SDKCONFIG_DEFAULTS=" + str(source / "sdkconfig.defaults") + ";" + str(mode_defaults),
             "reconfigure"], env)
        run([ninja, "-C", output, "-j", args.jobs, "all"], env)
    try:
        description = describe_build(output, source, sdk)
    except ValueError as error:
        parser.error(str(error))
    if required_mode not in config.read_text(encoding="utf-8").splitlines():
        parser.error("SDK did not enable the requested controller mode")
    if ("CONFIG_BTDM_CTRL_MODEM_SLEEP=y" in config.read_text(encoding="utf-8").splitlines()) != args.modem_sleep:
        parser.error("SDK did not apply the requested modem-sleep setting")
    advertising_cache = "BT_SMOKE_ADVERTISING:BOOL=" + ("ON" if args.advertising else "OFF")
    if advertising_cache not in (output / "CMakeCache.txt").read_text(encoding="utf-8").splitlines():
        parser.error("existing build does not match the requested advertising setting")
    connectable_cache = "BT_SMOKE_CONNECTABLE_ADVERTISING:BOOL=" + ("ON" if args.connectable_advertising else "OFF")
    if connectable_cache not in (output / "CMakeCache.txt").read_text(encoding="utf-8").splitlines():
        parser.error("existing build does not match the requested connectable-advertising setting")
    scanning_cache = "BT_SMOKE_SCANNING:BOOL=" + ("ON" if args.scanning else "OFF")
    if scanning_cache not in (output / "CMakeCache.txt").read_text(encoding="utf-8").splitlines():
        parser.error("existing build does not match the requested scanning setting")
    active_cache = "BT_SMOKE_ACTIVE_SCANNING:BOOL=" + ("ON" if args.active_scanning else "OFF")
    if active_cache not in (output / "CMakeCache.txt").read_text(encoding="utf-8").splitlines():
        parser.error("existing build does not match the requested active-scanning setting")
    controller = sdk / "components/bt/controller/lib_esp32/esp32/libbtdm_app.a"
    record = {
        "scope": ("ESP32 ESP-IDF Bluetooth controller/VHCI with a real LE connection and received ACL data"
                  if args.connectable_advertising else "ESP32 ESP-IDF Bluetooth controller/VHCI and actual active-scan response reports"
                  if args.active_scanning else "ESP32 ESP-IDF Bluetooth controller/VHCI and actual LE Advertising Reports"
                  if args.scanning else "ESP32 ESP-IDF Bluetooth controller/VHCI HCI Reset and Read Local Version"),
        "controller_mode": args.mode,
        "modem_sleep": args.modem_sleep,
        "advertising_commands": args.advertising,
        "connectable_advertising": args.connectable_advertising,
        "scanning_report": args.scanning,
        "active_scanning": args.active_scanning,
        "reused_build": args.merge_only,
        "controller_sha256": sha256(controller),
    }
    try:
        merge_firmware(output, source, description, env, "esp_bt_smoke", record)
    except ValueError as error:
        parser.error(str(error))
    return 0


if __name__ == "__main__":
    sys.exit(main())
