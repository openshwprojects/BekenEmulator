"""Build public Xtensa hardware fixtures using installed PIO packages.

No downloads or PlatformIO package mutations are performed. Outputs and compiler
provenance are written under build/esp-pio-smoke by default. Example:
  python tests/esp/build_pio_smoke.py
  esp_firmware --firmware build/esp-pio-smoke/esp8266.bin --chip ESP8266 --app \
    --app-marker "PIO ESP8266 timer+uart+gpio ready" --command status \
    --button-pin 13 --relay-pin 15
Use the equivalent ESP32 image/chip/marker for the other target. The default GPIO
fixture is freestanding, without an SDK, Wi-Fi or Bluetooth runtime.

ADC driver/measurement fixtures:
  python tests/esp/build_pio_smoke.py --fixture adc
  esp_firmware --firmware build/esp-pio-adc/esp32.bin --chip ESP32 --app \
    --app-marker "PIO ESP32 ADC PASS" --adc GPIO34:550mV --adc GPIO4:550mV
  esp_firmware --firmware build/esp-pio-adc/esp8266.bin --chip ESP8266 --app \
    --app-marker "PIO ESP8266 ADC PASS" --adc TOUT:512
ESP32 compiles the installed ESP-IDF5 low-level ADC driver. ESP8266 checks its
SDK register/readout sequence; this raw code precedes extra driver calibration
(NONOSSDK3.0.5 applies12/11). Voltage transfer/timing are deterministic ideal
models, not physical silicon calibration. No packages are downloaded or changed.

SPI FIFO master fixture (ESP32 only, real installed ESP-IDF5 HAL):
  python tests/esp/build_pio_smoke.py --fixture spi
  esp_firmware --firmware build/esp-pio-spi/esp32.bin --chip ESP32 --app \
    --app-marker "PIO ESP32 SPI2+SPI3 SDK-HAL PASS"
No external SPI slave is attached; both masters must sample high MISO and
complete/acknowledge transfers in all four modes, full and half duplex.

SPI DMA master fixture (ESP32 only, real installed HAL and lldesc.c):
  python tests/esp/build_pio_smoke.py --fixture spi_dma
  esp_firmware --firmware build/esp-pio-spi_dma/esp32.bin --chip ESP32 --app \
    --app-marker "PIO ESP32 SPI DMA SDK PASS"
Checks 4100-byte descriptor chains on both controllers, RX writeback and DMA
interrupts, including the SDK's full-duplex TX-only null-RX-link workaround.

ESP8266 HSPI fixture (real installed Arduino SPI.cpp):
  python tests/esp/build_pio_smoke.py --fixture hspi
  esp_firmware --firmware build/esp-pio-hspi/esp8266.bin --chip ESP8266 --app \
    --app-marker "PIO ESP8266 HSPI Arduino PASS"
Pin setup is explicit; the unchanged driver performs byte/16-bit/64-byte
transfers in all four modes and both bit orders with undriven MISO.

ESP8266 WPA2 SoftAP fixture (full installed Arduino/NONOSSDK runtime):
  python tests/esp/build_pio_smoke.py --fixture wpa2 --jobs 2
  esp_firmware --firmware build/esp-pio-wpa2/esp8266.bin --chip ESP8266 --app \
    --app-marker WIFI_WPA2_HTTP_SERVED --wifi-network --wifi-passphrase codex-test-123
Public test SSID/PSK: CodexESP8266 / codex-test-123. The HTTP served marker
requires a real incoming GET and a complete response written by WiFiClient.
The 2 MiB output pads the unchanged official Arduino upload with erased flash;
provenance records both hashes and the SDK/compiler inputs.

The corresponding station fixture uses the same public credentials and server:
  python tests/esp/build_pio_smoke.py --fixture wpa2_sta --jobs 2 \
    --object-cache build/esp-pio-wpa2/objects
It requires an external emulated AP, completes the real WPA2 handshake and DHCP,
and reports WIFI_WPA2_STA_READY only from the SDK's acquired-IP event. The shared
object cache validates source, compiler flags and installed headers before reuse.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor


def run(command):
    print("+", " ".join(map(str, command)), flush=True)
    subprocess.run([str(x) for x in command], check=True)


def build_wpa2(packages, pio_python, output, jobs, station=False, object_cache=None):
    """Offline equivalent of the installed framework's platformio-build.py.

    Compile the unchanged core/Wi-Fi library and link its supplied SDK. This
    branch needs no PlatformIO platform download or generated SDK substitutes.
    """
    sdk = packages / "framework-arduinoespressif8266"
    toolchain = packages / "toolchain-xtensa"
    suffix = ".exe" if os.name == "nt" else ""
    gcc = toolchain / "bin" / ("xtensa-lx106-elf-gcc" + suffix)
    cxx = toolchain / "bin" / ("xtensa-lx106-elf-g++" + suffix)
    ar = toolchain / "bin" / ("xtensa-lx106-elf-ar" + suffix)
    source = Path(__file__).resolve().with_name("wpa2_smoke.cpp")
    core = sdk / "cores/esp8266"
    wifi = sdk / "libraries/ESP8266WiFi/src"
    for required in (gcc, cxx, ar, sdk / "tools/elf2bin.py", core / "core_version.h",
                     sdk / "tools/sdk/lib/NONOSDK305/libpp.a", source):
        if not required.is_file():
            raise ValueError("missing installed WPA2 fixture dependency: " + str(required))
    output.mkdir(parents=True, exist_ok=True)
    objects = object_cache.resolve() if object_cache else output / "objects"
    objects.mkdir(parents=True, exist_ok=True)
    defines = ["-D" + value for value in (
        "__ets__", "ICACHE_FLASH", "_GNU_SOURCE", "ESP8266", "NONOSDK305=1",
        "F_CPU=80000000L", "ARDUINO=10819", "ARDUINO_ARCH_ESP8266", "ARDUINO_ESP8266_GENERIC",
        'ARDUINO_BOARD="CODEX_ESP8266"', 'ARDUINO_BOARD_ID="generic"', "FLASHMODE_DIO",
        "LWIP_OPEN_SRC", "TCP_MSS=536", "LWIP_FEATURES=1", "LWIP_IPV6=0",
        "VTABLES_IN_FLASH", "MMU_IRAM_SIZE=0x8000", "MMU_ICACHE_SIZE=0x8000")]
    includes = ["-I" + str(path) for path in (
        core, wifi, sdk / "variants/generic", sdk / "tools/sdk/include",
        sdk / "tools/sdk/lwip2/include", toolchain / "include")]
    common = ["-Os", "-mlongcalls", "-mtext-section-literals", "-falign-functions=4",
              "-U__STRICT_ANSI__", "-ffunction-sections", "-fdata-sections", "-Wall",
              "-Werror=return-type", "-free", "-fipa-pta", *defines, *includes]
    sources = sorted(path for directory in (core, wifi) for path in directory.rglob("*")
                     if path.suffix in (".cpp", ".c", ".S"))
    # Include installed headers so package changes cannot reuse stale objects.
    header_hash = hashlib.sha256()
    for directory in (core, wifi, sdk / "tools/sdk/include", sdk / "tools/sdk/lwip2/include",
                      sdk / "variants/generic"):
        for header in sorted(path for path in directory.rglob("*") if path.suffix in (".h", ".hpp")):
            header_hash.update(str(header.relative_to(sdk)).encode())
            header_hash.update(header.read_bytes())
    headers_sha256 = header_hash.hexdigest()
    def compile_source(path):
        relative = str(path.relative_to(sdk)) if path != source else path.name
        if path == source and station:
            relative = "sta_" + relative
        target = objects / (relative.replace("/", "_").replace("\\", "_") + ".o")
        flags = ["-std=gnu++17", "-fno-rtti", "-fno-exceptions"] if path.suffix == ".cpp" else (
            ["-x", "assembler-with-cpp"] if path.suffix == ".S" else
            ["-std=gnu17", "-Wno-implicit-function-declaration", "-fno-inline-functions", "-nostdlib"])
        variant = ["-DCODEX_WPA2_STA_FIXTURE"] if station and path == source else []
        command = [str(cxx if path.suffix == ".cpp" else gcc), *common, *variant, *flags, "-c", str(path), "-o", str(target)]
        signature = hashlib.sha256(path.read_bytes() + json.dumps(command).encode() + headers_sha256.encode()).hexdigest()
        stamp = target.with_suffix(".sha256")
        if not target.is_file() or not stamp.is_file() or stamp.read_text() != signature:
            print("Compiling " + relative, flush=True)
            subprocess.run(command, check=True)
            stamp.write_text(signature)
        return target
    with ThreadPoolExecutor(max_workers=jobs) as workers:
        compiled = list(workers.map(compile_source, sources))
    fixture = compile_source(source)
    archive = output / "arduino.a"
    run([ar, "rcs", archive, *compiled])
    run([gcc, "-CC", "-E", "-P", *defines,
         sdk / "tools/sdk/ld/eagle.app.v6.common.ld.h", "-o", output / "local.eagle.app.v6.common.ld"])
    elf, binary = output / "esp8266.elf", output / "esp8266.bin"
    libraries = ["hal", "phy", "pp", "net80211", "lwip2-536-feat", "wpa", "crypto", "main",
                 "wps", "bearssl", "espnow", "smartconfig", "airkiss", "wpa2", "stdc++", "m", "c", "gcc"]
    link = [gcc, "-Os", "-nostdlib", "-Wl,--no-check-sections", "-Wl,-static", "-Wl,--gc-sections",
            "-Wl,-wrap,system_restart_local", "-Wl,-wrap,spi_flash_read", "-u", "app_entry",
            *[flag for symbol in ("_printf_float", "_scanf_float", "_DebugExceptionVector",
              "_DoubleExceptionVector", "_KernelExceptionVector", "_NMIExceptionVector",
              "_UserExceptionVector") for flag in ("-u", symbol)],
            "-Wl,-Map," + str(output / "esp8266.map"), "-L" + str(output),
            "-L" + str(sdk / "tools/sdk/lib"), "-L" + str(sdk / "tools/sdk/lib/NONOSDK305"),
            "-L" + str(sdk / "tools/sdk/ld"), "-T" + str(sdk / "tools/sdk/ld/eagle.flash.2m.ld"),
            "-o", elf, "-Wl,--start-group", fixture, archive,
            *["-l" + name for name in libraries], "-Wl,--end-group"]
    run(link)
    run([pio_python, sdk / "tools/elf2bin.py", "--eboot", sdk / "bootloaders/eboot/eboot.elf",
         "--app", elf, "--flash_mode", "dio", "--flash_freq", "40", "--flash_size", "2M",
         "--path", toolchain / "bin", "--out", binary])
    # elf2bin produces an upload image. The SDK also reads system parameters
    # from the end of the physical chip, so provide a complete erased dump.
    upload = binary.read_bytes()
    if len(upload) > 2 * 1024 * 1024:
        raise ValueError("WPA2 fixture exceeds its 2 MiB flash configuration")
    binary.write_bytes(upload + b"\xff" * (2 * 1024 * 1024 - len(upload)))
    return {"esp8266": {
        "compiler": str(cxx), "compiler_version": subprocess.check_output([str(cxx), "--version"], text=True).splitlines()[0],
        "compiler_flags": common, "source_sha256": hashlib.sha256(source.read_bytes()).hexdigest(),
        "fixture_defines": ["CODEX_WPA2_STA_FIXTURE"] if station else [],
        "sdk_version": json.loads((sdk / "package.json").read_text(encoding="utf-8"))["version"],
        "sdk": "Arduino ESP8266 / NONOSDK305 / lwIP2 536-feat",
        "sdk_headers_sha256": headers_sha256,
        "sdk_sources_sha256": {str(path.relative_to(sdk)): hashlib.sha256(path.read_bytes()).hexdigest() for path in sources},
        "wifi_driver_sha256": {name: hashlib.sha256((sdk / "tools/sdk/lib/NONOSDK305" / name).read_bytes()).hexdigest()
                               for name in ("libpp.a", "libnet80211.a", "libwpa.a")},
        "image": str(binary), "image_sha256": hashlib.sha256(binary.read_bytes()).hexdigest(),
        "upload_size": len(upload), "upload_sha256": hashlib.sha256(upload).hexdigest(),
        "scope": "Full Arduino " + ("station" if station else "SoftAP") +
                 " with genuine WPA2 negotiation, DHCP, ICMP and a bounded HTTP server",
        "role": "station" if station else "access point",
        "ssid": "CodexESP8266", "authentication": "wpa2", "public_test_psk": "codex-test-123",
    }}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pio-home", type=Path, default=Path.home() / ".platformio")
    parser.add_argument("--output", type=Path)
    parser.add_argument("--chip", choices=("esp8266", "esp32", "both"), default="both")
    parser.add_argument("--fixture", choices=("gpio", "adc", "spi", "spi_dma", "hspi", "wpa2", "wpa2_sta"), default="gpio",
                        help="ADC and SPI use installed ESP-IDF5 HAL on ESP32; ADC uses SDK register sequence on ESP8266")
    parser.add_argument("--jobs", type=int, default=2, help="parallel source compiles for the full WPA2 fixture")
    parser.add_argument("--object-cache", type=Path,
                        help="optional shared Arduino object cache for WPA2 AP/station builds")
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    if args.object_cache and args.fixture not in ("wpa2", "wpa2_sta"):
        parser.error("--object-cache requires a full Arduino WPA2 fixture")
    if args.fixture in ("spi", "spi_dma"):
        if args.chip == "esp8266":
            parser.error("SPI2/SPI3 fixture requires ESP32")
        args.chip = "esp32"
    if args.fixture in ("hspi", "wpa2", "wpa2_sta"):
        if args.chip == "esp32":
            parser.error("Arduino fixture requires ESP8266")
        args.chip = "esp8266"
    packages = args.pio_home / "packages"
    suffix = ".exe" if os.name == "nt" else ""
    pio_python = args.pio_home / ("penv/Scripts/python.exe" if os.name == "nt" else "penv/bin/python")
    esptool = packages / "tool-esptoolpy/esptool.py"
    source = Path(__file__).resolve().with_name({"adc": "adc_smoke.c", "spi": "spi_smoke.c", "spi_dma": "spi_dma_smoke.c", "hspi": "hspi_smoke.cpp"}.get(args.fixture, "pio_smoke.c"))
    output = (args.output or Path("build/esp-pio-" + (args.fixture if args.fixture != "gpio" else "smoke"))).resolve()
    output.mkdir(parents=True, exist_ok=True)
    if args.fixture in ("wpa2", "wpa2_sta"):
        try:
            records = build_wpa2(packages, pio_python, output, args.jobs,
                                 args.fixture == "wpa2_sta", args.object_cache)
        except ValueError as error:
            parser.error(str(error))
        (output / "provenance.json").write_text(json.dumps(records, indent=2) + "\n", encoding="utf-8")
        return 0
    records = {}
    for chip in ("esp8266", "esp32"):
        if args.chip not in (chip, "both"):
            continue
        is32 = chip == "esp32"
        toolchain = "toolchain-xtensa-esp32" if is32 else "toolchain-xtensa"
        prefix = "xtensa-esp32-elf-" if is32 else "xtensa-lx106-elf-"
        cc = packages / toolchain / "bin" / (prefix + ("g++" if args.fixture == "hspi" else "gcc") + suffix)
        for required in (cc, pio_python, esptool):
            if not required.is_file():
                parser.error(f"missing installed dependency: {required}")
        iram = "0x40080000" if is32 else "0x40100000"
        dram = "0x3ffb0000" if is32 else "0x3ffe8000"
        stack = "0x3ffbf000" if is32 else "0x3ffff000"
        startup = output / f"{chip}-start.S"
        startup.write_text(f'''.section .text.start,"ax"
.literal_position
.global _start
_start:
    movi a1, {stack}
    movi a0, 0
    {"call8" if is32 else "call0"} fixture_main
1:  j 1b
''', encoding="ascii")
        script = output / f"{chip}.ld"
        script.write_text(f'''ENTRY(_start)
{"PROVIDE(SENS = 0x3ff48800); PROVIDE(SYSCON = 0x3ff66000);" if is32 and args.fixture == "adc" else ""}
{"PROVIDE(SPI2 = 0x3ff64000); PROVIDE(SPI3 = 0x3ff65000);" if args.fixture in ("spi", "spi_dma") else ""}
{"PROVIDE(memcpy = 0x400018b4);" if args.fixture == "hspi" else ""}
SECTIONS {{
 . = {iram};
 .text : {{ *(.literal*) *(.text.start) *(.text*) }}
 . = {dram};
 .data : {{ *(.rodata*) *(.data*) }}
 .bss (NOLOAD) : {{ *(.bss*) *(COMMON) }}
 /DISCARD/ : {{ *(.comment) *(.note*) *(.eh_frame*) }}
}}
''', encoding="ascii")
        elf = output / f"{chip}.elf"
        binary = output / f"{chip}.bin"
        flags = ["-Os", "-ffreestanding", "-fno-builtin", "-fno-stack-protector", "-nostdlib",
                 "-mlongcalls", "-mtext-section-literals"]
        if is32:
            flags.append("-DFIXTURE_ESP32")
        sdk_record = {}
        extra_sources = []
        if args.fixture == "hspi":
            sdk = packages / "framework-arduinoespressif8266"
            driver = sdk / "libraries/SPI/SPI.cpp"
            if not driver.is_file():
                parser.error("HSPI fixture requires the installed Arduino ESP8266 SPI driver")
            flags.extend(["-std=gnu++17", "-fno-exceptions", "-fno-rtti", "-ffunction-sections", "-fdata-sections",
                          "-Wl,--gc-sections", "-DARDUINO=10819", "-DARDUINO_ARCH_ESP8266", "-DF_CPU=80000000L",
                          "-DMMU_IRAM_SIZE=0x8000", "-DMMU_ICACHE_SIZE=0x8000", "-DNO_GLOBAL_SPI"])
            for include in ("cores/esp8266", "variants/generic", "libraries/SPI", "tools/sdk/include",
                            "tools/sdk/lwip2/include"):
                flags.append("-I" + str(sdk / include))
            extra_sources.append(driver)
            sdk_record = {
                "sdk_version": json.loads((sdk / "package.json").read_text(encoding="utf-8"))["version"],
                "sdk_spi_source_sha256": hashlib.sha256(driver.read_bytes()).hexdigest(),
                "sdk_driver": str(driver),
                "fixture_scope": "Unmodified Arduino SPI transfer driver; manual peripheral/mux initialization; undriven MISO",
            }
        if is32 and args.fixture in ("adc", "spi", "spi_dma"):
            sdk = packages / "framework-espidf"
            driver_header = sdk / f"components/hal/esp32/include/hal/{'adc' if args.fixture == 'adc' else 'spi'}_ll.h"
            entry = "adc_oneshot_ll_start" if args.fixture == "adc" else "spi_ll_user_start"
            if not driver_header.is_file() or entry not in driver_header.read_text(encoding="utf-8"):
                parser.error(f"{args.fixture.upper()} ESP32 fixture requires the installed ESP-IDF5 low-level driver")
            (output / "sdkconfig.h").write_text(
                "#define CONFIG_IDF_TARGET_ESP32 1\n#define CONFIG_IDF_TARGET_ARCH_XTENSA 1\n"
                "#define CONFIG_ESP_SYSTEM_SINGLE_CORE_MODE 1\n", encoding="ascii")
            flags.extend(["-DNDEBUG", "-I" + str(output)])
            for include in ("hal/include", "hal/esp32/include", "hal/platform_port/include",
                            "soc/include", "soc/esp32/include", "esp_common/include",
                            "esp_rom/include", "esp_rom/esp32/include", "esp_hw_support/include",
                            "xtensa/include", "xtensa/esp32/include"):
                flags.append("-I" + str(sdk / "components" / include))
            sdk_record = {
                "sdk_version": json.loads((sdk / "package.json").read_text(encoding="utf-8"))["version"],
                f"sdk_{args.fixture}_header_sha256": hashlib.sha256(driver_header.read_bytes()).hexdigest(),
                "sdk_driver": str(driver_header),
            }
            if args.fixture == "spi_dma":
                descriptor_driver = sdk / "components/soc/lldesc.c"
                if not descriptor_driver.is_file():
                    parser.error("SPI DMA fixture requires the installed IDF descriptor driver")
                extra_sources.append(descriptor_driver)
                sdk_record["sdk_descriptor_source"] = str(descriptor_driver)
                sdk_record["sdk_descriptor_sha256"] = hashlib.sha256(descriptor_driver.read_bytes()).hexdigest()
        run([cc, *flags, f"-Wl,-T,{script}", "-o", elf, startup, source, *extra_sources])
        run([pio_python, esptool, "--chip", chip, "elf2image", "--flash_mode", "dio",
             "--flash_freq", "40m", "--flash_size", "4MB" if is32 else "1MB", "-o", binary, elf])
        if not is32:
            # ESP8266 v1 names the loadable RAM image with its flash offset.
            # There is no separate IROM segment in this freestanding fixture.
            binary.with_name(binary.name + "0x00000.bin").replace(binary)
        records[chip] = {
            "compiler": str(cc),
            "compiler_version": subprocess.check_output([str(cc), "--version"], text=True).splitlines()[0],
            "compiler_flags": flags,
            "esptool_version": json.loads(esptool.with_name("package.json").read_text(encoding="utf-8"))["version"],
            "source_sha256": hashlib.sha256(source.read_bytes()).hexdigest(),
            "image_sha256": hashlib.sha256(binary.read_bytes()).hexdigest(),
            "image": str(binary),
            "scope": "freestanding ESP-IDF5 SPI2/SPI3 HAL and unmodified lldesc.c; chained DMA, RX writeback, DMA IRQ, null RX TX-only workaround" if args.fixture == "spi_dma" else
                     "freestanding ESP-IDF5 SPI2/SPI3 HAL; floating MISO, four modes, full/half duplex, completion IRQ" if args.fixture == "spi" else
                     ("freestanding ESP-IDF5 ADC1+ADC2 HAL; GPIO34/GPIO4=550mV,12/9bit and0/11dB attenuation" if is32 else
                      "freestanding ESP8266 SAR; TOUT=512 normalized raw, before optional guest12/11 calibration")
                     if args.fixture == "adc" else "freestanding UART RX/TX, FRC2 timer, GPIO13 button/GPIO15 relay",
            **sdk_record,
        }
    (output / "provenance.json").write_text(json.dumps(records, indent=2) + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
