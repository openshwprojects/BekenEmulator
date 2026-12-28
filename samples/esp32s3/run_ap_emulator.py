"""Run the native S3 AP web demo, forwarding localhost to the guest HTTP server."""
import argparse
import http.client
import json
import os
from pathlib import Path
import re
import socket
import subprocess
import sys
import time


def http_request(port, path, body=None):
    connection = http.client.HTTPConnection("127.0.0.1", port, timeout=30)
    try:
        headers = {"Connection": "close"}
        if body is not None:
            headers["Content-Type"] = "application/x-www-form-urlencoded"
        connection.request("POST" if body is not None else "GET", path, body, headers)
        response = connection.getresponse()
        payload = response.read().decode("utf-8")
        if response.status != 200:
            raise RuntimeError("%s returned HTTP %d: %s" % (path, response.status, payload))
        return payload
    finally:
        connection.close()


def check_controls(port):
    page = http_request(port, "/")
    if "ESP32-S3 control panel" not in page or 'id="toggle"' not in page:
        raise RuntimeError("The response is not the AP control page")
    state = json.loads(http_request(port, "/api/state"))
    if state["clients"] < 1:
        raise RuntimeError("The guest AP has no associated station")
    on = json.loads(http_request(port, "/api/output", "value=on"))
    if on["output"] is not True:
        raise RuntimeError("Output-on command was not applied")
    reset = json.loads(http_request(port, "/api/counter", "action=reset"))
    if reset["counter"] != 0:
        raise RuntimeError("Counter reset was not applied")
    for expected in (1, 2):
        state = json.loads(http_request(port, "/api/counter", "action=increment"))
        if state["counter"] != expected:
            raise RuntimeError("Counter increment was not applied")
    off = json.loads(http_request(port, "/api/output", "value=off"))
    final = json.loads(http_request(port, "/api/state"))
    if off["output"] is not False or final["output"] is not False or final["counter"] != 2:
        raise RuntimeError("Final device state did not persist across requests")
    print("AP control check: PASS (page, WPA2 station, output on/off, counter 0 -> 1 -> 2)", flush=True)
    return True


def main():
    project = Path(__file__).resolve().parent
    repo = project.parent.parent
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--emulator", type=Path,
                        default=repo / ("bekensim.exe" if os.name == "nt" else "bekensim"))
    parser.add_argument("--flash", type=Path, default=project / ".pio/build/esp32s3-ap/flash.bin")
    parser.add_argument("--rom", type=Path,
                        default=Path(os.environ.get("ESP32S3_ROM", str(repo / "build/esp-rom-elfs/esp32s3_rev0_rom.elf"))))
    parser.add_argument("--ssid", default="BekenS3AP")
    parser.add_argument("--password", default="sample-pass-123", help="Public demo AP password")
    parser.add_argument("--channel", type=int, default=1)
    parser.add_argument("--port", type=int, default=8080, help="Host loopback port forwarded to guest port 80")
    parser.add_argument("--seconds", type=int, default=900, help="Host limit; 0 runs until Ctrl+C")
    parser.add_argument("--instructions", type=int, default=0, help="Instruction limit; 0 is unlimited")
    parser.add_argument("--log", type=Path, default=project / ".pio/ap-emulator.log")
    parser.add_argument("--pcap", type=Path)
    parser.add_argument("--pcap-ip", type=Path)
    parser.add_argument("--check", action="store_true", help="Exercise the HTTP controls and stop after validation")
    args = parser.parse_args()
    if not 1 <= args.port <= 65535 or not 1 <= args.channel <= 14:
        parser.error("Invalid port or Wi-Fi channel")
    if args.seconds < 0 or args.instructions < 0:
        parser.error("Execution limits cannot be negative")
    for path in (args.emulator, args.flash, args.rom):
        if not path.is_file():
            parser.error("Missing file: " + str(path))
    try:
        with socket.socket() as listener:
            listener.bind(("127.0.0.1", args.port))
    except OSError as error:
        parser.error("Host port %d is unavailable: %s" % (args.port, error))

    command = [str(args.emulator.resolve()), str(args.flash.resolve()),
               "--chip", "ESP32-S3", "--with-boot", "--rom", str(args.rom.resolve()),
               "--wifi-peer", "sta", "--wifi-ssid", args.ssid,
               "--wifi-pass", args.password, "--wifi-channel", str(args.channel),
               "--net-forward", "%d:80" % args.port]
    for option, path in (("--pcap", args.pcap), ("--pcap-ip", args.pcap_ip)):
        if path:
            path.parent.mkdir(parents=True, exist_ok=True)
            command.extend((option, str(path.resolve())))
    args.log.parent.mkdir(parents=True, exist_ok=True)
    environment = dict(os.environ, EMU_MAX_INSNS=str(args.instructions))
    started = time.monotonic()
    ready = checked = interrupted = False
    failed = False
    terminated_by_runner = False
    seen = 0
    print("Starting native S3 AP firmware; console log: " + str(args.log), flush=True)
    with args.log.open("wb") as log:
        child = subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT, env=environment)
        try:
            while child.poll() is None:
                transcript = args.log.read_text(encoding="utf-8", errors="replace")
                if len(transcript) > seen:
                    print(transcript[seen:], end="", flush=True)
                    seen = len(transcript)
                if "ESP32S3_AP_FAILED" in transcript:
                    failed = True
                    break
                if not ready and re.search(r"^ESP32S3_AP_HTTP_READY port=80\r?$", transcript, re.M) and "DHCP: we got " in transcript:
                    ready = True
                    print("Open http://127.0.0.1:%d/ to control the guest. Ctrl+C stops the emulator." % args.port, flush=True)
                    if args.check:
                        checked = check_controls(args.port)
                        break
                if args.seconds and time.monotonic() - started >= args.seconds:
                    print("Host runtime limit reached.", flush=True)
                    break
                time.sleep(0.2)
        except KeyboardInterrupt:
            interrupted = True
        except (OSError, ValueError, KeyError, RuntimeError, http.client.HTTPException) as error:
            print("AP control check: FAIL: " + str(error), flush=True)
            failed = True
        finally:
            if child.poll() is None:
                terminated_by_runner = True
                child.terminate()
            try:
                child.wait(timeout=5)
            except subprocess.TimeoutExpired:
                child.kill()
                child.wait()
            transcript = args.log.read_text(encoding="utf-8", errors="replace")
            if len(transcript) > seen:
                print(transcript[seen:], end="", flush=True)
            if "ESP32S3_AP_FAILED" in transcript:
                failed = True
            if child.returncode and not terminated_by_runner and not interrupted:
                print("Emulator exited unexpectedly with code %d." % child.returncode, flush=True)
                failed = True
    print("AP ready: %s; controls checked: %s; elapsed: %.1fs; log: %s" %
          (ready, checked, time.monotonic() - started, args.log), flush=True)
    if args.check:
        return 0 if checked and not failed else 1
    return 0 if (ready or interrupted) and not failed else 1


if __name__ == "__main__":
    sys.exit(main())
