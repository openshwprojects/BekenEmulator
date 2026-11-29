"""Build a real ESP-IDF ESP32 AP or station with HTTP, using installed SDK tools.

WPA2-PSK is the default; --auth open builds an unencrypted control. The public
test SSID/PSK are CodexESP32 / codex-test-123. The HTTP_SERVED UART marker requires
a real incoming GET; AP_READY only establishes initialization. All generated
files stay in the output directory. No installed packages are modified.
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
    parser.add_argument("--output", type=Path, default=Path("build/esp-wifi-smoke"))
    parser.add_argument("--auth", choices=("open", "wpa2"), default="wpa2")
    parser.add_argument("--role", choices=("ap", "sta"), default="ap")
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--merge-only", action="store_true")
    args = parser.parse_args()
    if not args.idf_path or args.jobs < 1:
        parser.error("provide --idf-path (or IDF_PATH) and a positive --jobs count")
    sdk = args.idf_path.resolve()
    idf = sdk / "tools/idf.py"
    if not idf.is_file():
        parser.error("ESP-IDF tools/idf.py is missing: " + str(idf))
    source = Path(__file__).resolve().with_name("wifi_smoke")
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, IDF_PATH=str(sdk), IDF_TARGET="esp32",
               IDF_COMPONENT_MANAGER="0", CMAKE_BUILD_PARALLEL_LEVEL=str(args.jobs))
    open_option = "ON" if args.auth == "open" else "OFF"
    station_option = "ON" if args.role == "sta" else "OFF"
    if not args.merge_only:
        ninja = shutil.which("ninja")
        if not ninja or not shutil.which("cmake"):
            parser.error("activate the installed ESP-IDF environment (CMake/Ninja are required)")
        run([sys.executable, idf, "-C", source, "-B", output,
             "-D", "SDKCONFIG=" + str(output / "sdkconfig"),
             "-D", "SDKCONFIG_DEFAULTS=" + str(source / "sdkconfig.defaults"),
             "-D", "WIFI_SMOKE_OPEN=" + open_option,
             "-D", "WIFI_SMOKE_STATION=" + station_option, "reconfigure"], env)
        run([ninja, "-C", output, "-j", args.jobs, "all"], env)
    if ("WIFI_SMOKE_OPEN:BOOL=" + open_option) not in (output / "CMakeCache.txt").read_text(encoding="utf-8").splitlines():
        parser.error("existing build does not match the requested authentication mode")
    if ("WIFI_SMOKE_STATION:BOOL=" + station_option) not in (output / "CMakeCache.txt").read_text(encoding="utf-8").splitlines():
        parser.error("existing build does not match the requested AP/station role")
    try:
        description = describe_build(output, source, sdk)
        merge_firmware(output, source, description, env, "esp_wifi_smoke", {
            "scope": "ESP32 ESP-IDF legacy " + args.role + ", DHCP, ICMP and HTTP; WPA2-CCMP or open control",
            "authentication": args.auth, "role": args.role, "ssid": "CodexESP32", "reused_build": args.merge_only,
            "wifi_driver_sha256": {name: sha256(sdk / "components/esp_wifi/lib/esp32" / name)
                                   for name in ("libnet80211.a", "libpp.a")},
        })
    except ValueError as error:
        parser.error(str(error))
    return 0


if __name__ == "__main__":
    sys.exit(main())
