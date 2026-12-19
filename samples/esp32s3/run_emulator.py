"""Run the real firmware with a virtual WPA2 AP and bounded execution."""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import time


def main():
    project = Path(__file__).resolve().parent
    repo = project.parent.parent
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--emulator", type=Path,
                        default=repo / ("bekensim.exe" if os.name == "nt" else "bekensim"))
    parser.add_argument("--flash", type=Path, default=project / ".pio/build/esp32s3/flash.bin")
    parser.add_argument("--rom", type=Path,
                        default=Path(os.environ.get("ESP32S3_ROM", str(repo / "build/esp-rom-elfs/esp32s3_rev0_rom.elf"))),
                        help="ESP32-S3 silicon ROM ELF (default: ESP32S3_ROM or build/esp-rom-elfs/esp32s3_rev0_rom.elf)")
    parser.add_argument("--rom-hle", action="store_true")
    parser.add_argument("--app", action="store_true", help="Skip the second-stage bootloader")
    parser.add_argument("--ssid", default="BekenS3Demo")
    parser.add_argument("--password", default="sample-pass-123", help="Public sample PSK by default")
    parser.add_argument("--seconds", type=int, default=900, help="Host wall-clock limit")
    parser.add_argument("--instructions", type=int, default=1_000_000_000)
    parser.add_argument("--log", type=Path, default=project / ".pio/emulator.log")
    parser.add_argument("--pcap", type=Path, help="Optional capture of emulated 802.11 frames")
    parser.add_argument("--pcap-ip", type=Path, help="Optional capture of guest IP packets")
    args = parser.parse_args()
    if args.seconds <= 0 or args.instructions <= 0:
        parser.error("Execution limits must be positive")
    if args.rom_hle and not args.rom:
        parser.error("--rom-hle requires --rom")
    for path in (args.emulator, args.flash, args.rom):
        if path is not None and not path.is_file():
            parser.error("Missing file: " + str(path))
    command = [str(args.emulator.resolve()), str(args.flash.resolve()),
               "--chip", "ESP32-S3", "--wifi-peer", "ap",
               "--wifi-ssid", args.ssid, "--wifi-pass", args.password, "--net-out"]
    if not args.app:
        command.append("--with-boot")
    if args.rom:
        command.extend(["--rom", str(args.rom.resolve())])
    if args.rom_hle:
        command.append("--rom-hle")
    for option, path in (("--pcap", args.pcap), ("--pcap-ip", args.pcap_ip)):
        if path:
            path.parent.mkdir(parents=True, exist_ok=True)
            command.extend([option, str(path.resolve())])
    child_env = dict(os.environ, EMU_MAX_INSNS=str(args.instructions))
    args.log.parent.mkdir(parents=True, exist_ok=True)
    milestones = {
        "ESP32S3_SAMPLE_START": r"^ESP32S3_SAMPLE_START\r?$",
        "ESP32S3_WIFI_CONNECTED": r"^ESP32S3_WIFI_CONNECTED ip=\d+\.\d+\.\d+\.\d+\r?$",
        "ESP32S3_HTTPS_STATUS": r"^ESP32S3_HTTPS_STATUS 200\r?$",
        "ESP32S3_HTTPS_OK": r"^ESP32S3_HTTPS_OK bytes=[1-9]\d*\r?$",
    }
    def complete(transcript):
        return all(re.search(pattern, transcript, re.MULTILINE)
                   for pattern in milestones.values())
    timed_out = False
    stopped_at_result = False
    started = time.monotonic()
    with args.log.open("wb") as log:
        process = subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT,
                                   env=child_env)
        try:
            while process.poll() is None:
                transcript = args.log.read_text(encoding="utf-8", errors="replace")
                failed = any(marker in transcript for marker in
                             ("ESP32S3_WIFI_FAILED", "ESP32S3_HTTPS_FAILED"))
                if complete(transcript) or failed:
                    stopped_at_result = True
                    process.terminate()
                    break
                if time.monotonic() - started >= args.seconds:
                    timed_out = True
                    process.terminate()
                    break
                time.sleep(0.2)
            try:
                code = process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                code = process.wait()
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()
    transcript = args.log.read_text(encoding="utf-8", errors="replace")
    print(transcript)
    success = complete(transcript)
    print("Validation: " + ("PASS" if success else "FAIL"))
    print("Firmware milestones: " + ", ".join(
        marker + "=" + ("yes" if re.search(pattern, transcript, re.MULTILINE) else "no")
        for marker, pattern in milestones.items()))
    print("Emulator exit: %s; host timeout: %s; stopped at firmware result: %s; elapsed: %.1fs; log: %s" %
          (code, timed_out, stopped_at_result, time.monotonic() - started, args.log))
    # An instruction limit or exit code zero is not evidence of working HTTPS.
    return 0 if success else 1


if __name__ == "__main__":
    sys.exit(main())
