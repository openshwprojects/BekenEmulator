# ESP32-S3 Wi-Fi / HTTPS sample

A PlatformIO Arduino project for the ESP32-S3-DevKitC-1-N8 (8 MiB flash,
no PSRAM). It joins a WPA2 network, requests `https://sha256.badssl.com/` once,
and writes the HTTP status and response body to UART0 at 115200 baud.

For the ESP32-S3 acting as an access point and serving an interactive page,
see the [AP web control demo](AP_README.md) (`esp32s3-ap` environment).

The default, public test credentials are `BekenS3Demo` / `sample-pass-123`.
For hardware, copy `include/wifi_config.example.h` to `include/wifi_config.h`
and edit it; the local header is ignored by Git. The emulator creates a virtual
AP with those defaults, so no real Wi-Fi adapter or router is required.

This is a TLS smoke test: `setInsecure()` encrypts the connection but disables
server certificate verification. For an authenticated connection in a real
application, install a trusted root with `setCACert()` and synchronize the clock.

## Build

From the repository root:

```sh
pio run -d samples/esp32s3
```

The project pins PlatformIO Espressif32 6.13.0 (Arduino ESP32 2.0.17). It uses
the [official S3 board definition](https://docs.platformio.org/en/stable/boards/espressif32/esp32-s3-devkitc-1.html)
and Arduino's `WiFi`, `WiFiClientSecure`, and `HTTPClient` libraries.
PlatformIO installs any missing SDK/toolchain packages on the first build.
If `pio` is not on PATH, use your PlatformIO virtual environment's Python:

```powershell
& "$env:USERPROFILE/.platformio/penv/Scripts/python.exe" -m platformio run -d samples/esp32s3
```

The post-build script combines PlatformIO's upload images and offsets into
`.pio/build/esp32s3/flash.bin`, padded to the board's 8 MiB flash capacity.
It includes the bootloader, partition table, OTA initialization and application.
`firmware.bin` is the application image alone.

## Run in BekenSimulator

Build the emulator with `make`, then run from the repository root:

```sh
python samples/esp32s3/run_emulator.py
```

The runner enables the virtual WPA2 AP and `--net-out`. The host resolves DNS
and relays TCP bytes to the real HTTPS endpoint. The guest runs its stock Wi-Fi,
lwIP, mbedTLS and HTTP code; the proxy does not terminate TLS or fabricate replies.
It executes the external silicon ROM natively (no ROM HLE by default), limits
execution to one billion instructions / 900 host seconds, and saves
the console to `samples/esp32s3/.pio/emulator.log`. It returns success only
when the guest reports all four milestones:

```text
ESP32S3_SAMPLE_START
ESP32S3_WIFI_CONNECTED ip=...
ESP32S3_HTTPS_STATUS 200
ESP32S3_HTTPS_OK bytes=...
```

An emulator exit code of zero or a boot banner alone does not pass this check.
The emulator normally remains in the application's idle loop after the GET;
the runner stops immediately after a success or failure marker. This termination
can give the child process a nonzero exit code on Windows; the runner's own exit
code and `Validation: PASS` report the acceptance result. Wi-Fi, TLS and HTTP
also have guest-side timeouts.

Place an external [Espressif S3 silicon ROM ELF](https://github.com/espressif/esp-rom-elfs)
at `build/esp-rom-elfs/esp32s3_rev0_rom.elf`, set `ESP32S3_ROM`, or provide
`--rom`. The runner requires this ROM for native execution. For example:

```sh
python samples/esp32s3/run_emulator.py --rom build/esp-rom-elfs/esp32s3_rev0_rom.elf
python samples/esp32s3/run_emulator.py --rom build/esp-rom-elfs/esp32s3_rev0_rom.elf --rom-hle
```

Use `--app` to skip the second-stage bootloader. `--seconds`, `--instructions`,
`--flash`, `--emulator` and `--log` override the corresponding runner settings.
If you change the firmware credentials, pass matching `--ssid` / `--password`.
Use `--pcap` and `--pcap-ip` to capture the radio and IP/TLS traffic:

```sh
python samples/esp32s3/run_emulator.py --pcap build/s3-radio.pcap --pcap-ip build/s3-ip.pcap
```

Equivalent direct command (PowerShell):

```powershell
$env:EMU_MAX_INSNS = '1000000000'
.\bekensim.exe samples/esp32s3/.pio/build/esp32s3/flash.bin --chip ESP32-S3 --with-boot --rom build/esp-rom-elfs/esp32s3_rev0_rom.elf --wifi-peer ap --wifi-ssid BekenS3Demo --wifi-pass sample-pass-123 --net-out
Remove-Item Env:EMU_MAX_INSNS
```

## Emulation scope

ESP32-S3 support is present but incomplete. Memory/flash mapping, dual-core
startup, interrupts, UART, legacy Wi-Fi DMA and crypto models exist. Several
peripherals still use simplified register behavior; S3 vector instructions,
HT/aggregated Wi-Fi and full Bluetooth/USB behavior are not implemented.
The end-to-end run below establishes this SDK application's boot, WPA2, DHCP
and HTTPS path. It does not establish compatibility with every S3 firmware.

## Verified results (2026-11-29)

Built with PlatformIO Core 6.1.19, Espressif32 6.13.0, Arduino ESP32 2.0.17
(ESP-IDF 4.4.7), and Xtensa GCC 8.4.0+2021r2-patch5. Build succeeded:
861,001 bytes reported program use and 45,252 bytes static RAM. The merged
8,388,608-byte flash dump was checked byte-for-byte against every upload image;
all remaining bytes are `0xff`. Deleting only `flash.bin` and rebuilding also
successfully regenerated it.

The native run completed successfully with the external silicon ROM, the full
bootloader, and no `--rom-hle`:

```text
ESP32S3_SAMPLE_START
ESP32S3_WIFI_CONNECTED ip=192.168.1.100
ESP32S3_HTTPS_GET https://sha256.badssl.com/
ESP32S3_HTTPS_STATUS 200
ESP32S3_HTTPS_OK bytes=498
```

The runner returned 0 after 47.1 host seconds. The virtual radio completed the
WPA2 four-way handshake. The capture records TLS 1.2 with
`ECDHE-RSA-AES128-GCM-SHA256`, both encrypted Finished flights and encrypted
application data in both directions. The 498-byte HTML body was printed by
the guest after decryption. Independent WPA2 verification authenticated and
decrypted all 31 protected radio frames; their network payloads exactly matched
all 31 frames in the IP capture. TLS selected the P-256 curve for ECDHE.

Reproduce the accepted run:

```sh
python samples/esp32s3/run_emulator.py --seconds 900 --instructions 1000000000 --log build/esp32s3-validation/run-native-badssl.log --pcap build/esp32s3-validation/native-badssl.pcap --pcap-ip build/esp32s3-validation/native-badssl-ip.pcap
```

`example.com` was also tested. It closes incomplete handshakes after about 15
host seconds, before this interpreter finishes that server's ECDSA/X25519 key
exchange. The sample uses the certificate-valid SHA-256 endpoint at BadSSL,
which stayed open throughout a 45-second handshake-delay probe. Changing the
URL in the configuration header requires rebuilding the firmware. Short server
deadlines can still fail on slow or busy hosts; guest time and host time differ.

The fixes include the S3 temperature-sensor register address, Wi-Fi transmit
completion status/acknowledgment registers, TSF alarms, and an RSA Montgomery
reduction edge case. MMU/SRAM access, clock conversion, RSA reset and host status
polling were optimized without replacing guest instructions or TLS operations.

The final targeted regression run passed 11,982 checks across 13 suites, covering
S3 peripherals, MMU/SRAM aliases, TSF, CPU execution, clock/reset behavior,
backend pause/stop, Wi-Fi and binary TCP-proxy transparency/backpressure.

Local build/run logs, captures and the flash verification report are under
`build/esp32s3-validation/` (ignored build artifacts). The external ROM is not
included in this sample.
