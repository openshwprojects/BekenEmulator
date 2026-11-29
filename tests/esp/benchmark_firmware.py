"""Compare two ESP firmware runners on an identical, successful workload.

Uses only Python's standard library. Private firmware and run logs stay outside
the source tree (the default output directory is ignored under build/).
Example:
  python tests/esp/benchmark_firmware.py --baseline build/old.exe \
    --candidate build/new.exe --firmware /path/to/OpenESP32.bin --chip ESP32 \
    --app-marker "Main_Init_After_Delay done" --runs 3
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import statistics
import subprocess
import time


def digest(path):
    result = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            result.update(chunk)
    return result.hexdigest()


class ChildCpuTime:
    """Retain a Windows process handle, or count sequential POSIX child CPU."""
    def __init__(self):
        self.handle = None
        if os.name == "nt":
            import ctypes
            from ctypes import wintypes
            self.ctypes, self.types = ctypes, wintypes
            self.kernel = ctypes.WinDLL("kernel32", use_last_error=True)
            self.kernel.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
            self.kernel.OpenProcess.restype = wintypes.HANDLE
            self.kernel.GetProcessTimes.argtypes = [wintypes.HANDLE] + [ctypes.POINTER(wintypes.FILETIME)] * 4
            self.kernel.GetProcessTimes.restype = wintypes.BOOL
            self.kernel.CloseHandle.argtypes = [wintypes.HANDLE]
            self.kernel.CloseHandle.restype = wintypes.BOOL
        else:
            import resource
            self.resource = resource
            self.before = self.posix_seconds()

    def posix_seconds(self):
        usage = self.resource.getrusage(self.resource.RUSAGE_CHILDREN)
        return usage.ru_utime + usage.ru_stime

    def attach(self, process):
        if os.name == "nt":
            self.handle = self.kernel.OpenProcess(0x1000, False, process.pid)
            if not self.handle:
                raise self.ctypes.WinError(self.ctypes.get_last_error())

    def seconds(self):
        if os.name != "nt":
            return self.posix_seconds() - self.before
        times = [self.types.FILETIME() for _ in range(4)]
        if not self.kernel.GetProcessTimes(self.handle, *(self.ctypes.byref(value) for value in times)):
            raise self.ctypes.WinError(self.ctypes.get_last_error())
        return sum((value.dwHighDateTime << 32) | value.dwLowDateTime for value in times[2:]) / 10000000.0

    def close(self):
        if self.handle:
            self.kernel.CloseHandle(self.handle)
            self.handle = None


STATE_KEYS = ("instructions", "ROM", "resets", "core", "PC", "us", "uart")


def completed_state(log):
    lines = log.read_text(encoding="utf-8", errors="replace").splitlines()
    successes = [line for line in lines if line.startswith("[PASS] ")]
    if len(successes) != 1:
        raise RuntimeError("Expected exactly one successful firmware result in " + str(log))
    fields = dict(re.findall(r"\b(instructions|ROM|resets|core|PC|us|uart)=([0-9a-fA-F]+)", successes[0]))
    if set(fields) != set(STATE_KEYS):
        raise RuntimeError("Incomplete firmware counters in " + str(log))
    return {key: int(fields[key], 16 if key == "PC" else 10) for key in STATE_KEYS}


def sample(args, name, index, environment):
    runner = getattr(args, name)
    command = [str(runner), "--firmware", str(args.firmware), "--chip", args.chip,
               "--app", "--app-marker", args.app_marker, "--steps", str(args.steps),
               "--timeout", str(args.timeout)]
    if args.rom_hle:
        command.append("--rom-hle")
    log = args.output / (name + "-" + str(index) + ".log")
    timer = ChildCpuTime()
    started = time.perf_counter()
    process = None
    try:
        with log.open("wb") as stream:
            process = subprocess.Popen(command, stdout=stream, stderr=subprocess.STDOUT,
                                       env=environment,
                                       creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0)
            timer.attach(process)
            process.wait(timeout=args.timeout + 60)
            cpu_seconds = timer.seconds()
        wall_seconds = time.perf_counter() - started
    finally:
        if process is not None and process.poll() is None:
            process.kill()
            process.wait()
        timer.close()
    if process.returncode:
        raise RuntimeError("Firmware runner failed; see " + str(log))
    state = completed_state(log)
    if state["resets"]:
        raise RuntimeError("Firmware reset during benchmark; see " + str(log))
    return {"runner": name, "run": index, "command": command, "log": str(log),
            "cpu_seconds": cpu_seconds, "wall_seconds": wall_seconds, "state": state}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline", type=Path, required=True)
    parser.add_argument("--candidate", type=Path, required=True)
    parser.add_argument("--firmware", type=Path, required=True)
    parser.add_argument("--chip", choices=("ESP32", "ESP8266"), required=True)
    parser.add_argument("--app-marker", required=True)
    parser.add_argument("--rom", type=Path)
    parser.add_argument("--rom-hle", action="store_true")
    parser.add_argument("--runs", type=int, default=3)
    parser.add_argument("--steps", type=int, default=800000000)
    parser.add_argument("--timeout", type=int, default=600)
    parser.add_argument("--output", type=Path, default=Path("build/esp-benchmark"))
    args = parser.parse_args()
    if args.runs < 1 or args.steps < 1 or args.timeout <= 0:
        parser.error("runs, steps and timeout must be positive")
    if args.rom_hle and not args.rom:
        parser.error("--rom-hle requires --rom")
    for name in ("baseline", "candidate", "firmware", "rom"):
        value = getattr(args, name)
        if value is not None:
            try:
                value = value.resolve(strict=True)
            except OSError as error:
                parser.error("--" + name + ": " + str(error))
            if not value.is_file():
                parser.error("--" + name + " must name a file")
            setattr(args, name, value)
    args.output = args.output.resolve()
    args.output.mkdir(parents=True, exist_ok=True)
    environment = os.environ.copy()
    for key in ("ESP32_ROM", "ESP8266_ROM"):
        environment.pop(key, None)
    if args.rom:
        environment[args.chip + "_ROM"] = str(args.rom)
    result = {"chip": args.chip, "app_marker": args.app_marker,
              "inputs": {name: {"path": str(getattr(args, name)), "sha256": digest(getattr(args, name))}
                         for name in ("baseline", "candidate", "firmware", "rom") if getattr(args, name)},
              "samples": []}
    report = args.output / "results.json"
    try:
        for index in range(1, args.runs + 1):
            # Alternate order to reduce a consistent warm-up or load bias.
            order = ("baseline", "candidate") if index % 2 else ("candidate", "baseline")
            for name in order:
                value = sample(args, name, index, environment)
                result["samples"].append(value)
                if value["state"] != result["samples"][0]["state"]:
                    raise RuntimeError("Guest counters differ; speed comparison is not an identical workload")
                print("{} {}: CPU {:.6f}s, wall {:.6f}s".format(name, index, value["cpu_seconds"], value["wall_seconds"]), flush=True)
        medians = {name: statistics.median(value["cpu_seconds"] for value in result["samples"] if value["runner"] == name)
                   for name in ("baseline", "candidate")}
        result["median_cpu_seconds"] = medians
        if medians["baseline"] <= 0:
            raise RuntimeError("Workload is too short for a CPU-time comparison")
        result["cpu_reduction_percent"] = (1 - medians["candidate"] / medians["baseline"]) * 100
        print("Identical guest counters; candidate CPU reduction: {:.2f}%".format(result["cpu_reduction_percent"]))
    except (OSError, RuntimeError, subprocess.TimeoutExpired) as error:
        result["error"] = str(error)
        print("Benchmark failed: " + str(error))
        return 1
    finally:
        report.write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
