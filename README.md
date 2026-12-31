# BekenEmulator

Guide: https://www.elektroda.com/news/news4185451.html

A standalone C++ (`gnu++98`) Beken SoC (BK7231T, BK7231N, BK7231M, BK7231U, BK7238, BK7252, BK7252N) hardware and CPU emulator with its own ARM (A32) and Thumb/Thumb-2 interpreter core, peripheral models, RivieraWaves BLE and Wi-Fi MAC emulation, and user-mode IP/cloud stack. Zero external library dependencies (only the C++ standard library and Win32 / POSIX APIs).

## Architecture

Chip hardware and CPU interpreters are organized separately:

- `src/beken/`: Beken SoCs, peripherals, flash cipher and backend.
- `src/esp8266/`, `src/esp32/` and `src/esp32s3/`: chip-specific registers and peripherals.
- `src/esp/`: shared Espressif machine, backend, image loader and device helpers.
- `src/arch/arm/` and `src/arch/xtensa/`: CPU instruction interpreters.
- `src/`: shared frontend interfaces, utilities, protocols and network services.

Tests follow the same grouping under `tests/beken/`, `tests/esp8266/`,
`tests/esp32/`, `tests/esp32s3/`, `tests/esp/` and `tests/arch/xtensa/`. Shared test runners and
backend tests remain in `tests/`. Module paths below omit `.cpp` / `.h` suffixes.

| Layer | Files | Description |
|---|---|---|
| Foundation | `src/common`, `src/platform`, `src/json`, `src/crypto_prims` | Byte/string utilities, threads/sockets/subprocesses, JSON parser/formatter, AES/GCM/SHA/HMAC/PBKDF2 |
| Image / Cipher | `src/beken/beken_crypto`, `src/beken/chips` | CRC16 stripes, Beken flash stream cipher, RBL partition layout, SoC definitions |
| Backend boundary | `src/emulator_backend`, `src/emulator_options`, `src/beken/beken_backend`, `src/esp/esp_backend` | Shared construction, execution, UART, GPIO inputs and diagnostics; chip-family option validation |
| Espressif images | `src/esp/esp_image`, `src/rom_image`, `src/esp/esp_rom` | ESP8266 v1/v2 and classic ESP32 image/partition parsing, checksums, optional silicon ROM ELF |
| Xtensa CPU | `src/arch/xtensa/xtensa_cpu` | Shared LX106/LX6 interpreter with density instructions, windowed calls, exceptions and explicit unsupported-instruction faults |
| Espressif hardware | `src/esp/esp_machine`, `src/esp8266/esp8266_mmio`, `src/esp32/esp32_mmio`, `src/esp/esp_spi`, `src/esp/esp_uart`, `src/esp32/esp32_interrupts` | Shared memory/ROM, UART and NOR flash, separate chip registers, interrupt matrix and hardware timers |
| Legacy ESP timers | `src/esp/esp_frc_timers`, `src/esp8266/esp8266_timers` | Shared FRC counter math with separate chip address maps, interrupt routing and acknowledgment rules |
| ESP8266 watchdog | `src/esp8266/esp8266_watchdog` | Clocked interrupt/reset stages, feed operations and reset delivery during CPU waits |
| ESP8266 MAC | `src/esp8266/esp8266_wdev`, `src/esp8266/esp8266_mac_timers` | Interrupt latches, key RAM, receive configuration and TSF alarm delivery during CPU waits |
| ESP8266 legacy Wi-Fi DMA | `src/esp8266/esp8266_wifi_dma`, `src/esp/esp_wifi` | Guest descriptor chains, timed CCK/OFDM transmission and reception, CRC/FCS, address matching, completion interrupts and explicit peer ACK outcomes |
| ESP8266 radio state | `src/esp8266/esp8266_radio` | Channel decoding, RF/baseband readiness and tuning/gating changes observed from modeled registers |
| ESP32 analog / receiver controls | `src/esp32/esp32_analog`, `src/esp32/esp32_phy` | BBPLL transactions, indexed PHY trim RAM, and separate AGC/CCA configuration and reset state |
| Radio arithmetic | `src/esp/esp_rf_math` | Shared PLL divider decoding and configurable oscillator tuning curves, independent of chip registers |
| ESP32 RTC pads | `src/esp32/esp32_rtc_io` | Pad mux, shared pulls, RTC GPIO and latched hold state across digital reset |
| ESP32 PWM | `src/esp32/esp32_ledc` | Eight timers, sixteen LEDC channels, buffered updates, fades, GPIO matrix outputs and interrupts |
| ESP32 I2C | `src/esp32/esp32_i2c` | Two master FIFO controllers, command lists, timed transfers, external slave callbacks, ACK/NACK, clock stretching and interrupts |
| ESP32 peripheral SPI | `src/esp32/esp32_spi`, `src/esp32/esp32_spi_dma` | SPI2/SPI3 FIFO and DMA masters, command/address/data phases, external slave callbacks, clock/reset control and completion interrupts |
| ESP8266 peripheral SPI | `src/esp8266/esp8266_hspi` | HSPI FIFO master using the shared transfer engine, Arduino-compatible registers, timed completion and interrupts, separate from flash SPI0 |
| ESP ADC | `src/esp/esp_adc` | ESP32 ADC1/ADC2 RTC one-shot conversion and ESP8266 TOUT, injected raw or voltage inputs, timed completion and controller ownership |
| ESP GPIO ROM services | `src/esp/esp_rom_gpio` | GPIO input/output, pad mux, matrix routing and interrupt configuration through the modeled bus |
| ESP32 legacy Wi-Fi DMA | `src/esp32/esp32_wifi_dma` | Validated RX/TX descriptor chains, FCS, legacy PHY metadata, timed TX queues and peer-dependent ACK completion |
| ESP32 AES | `src/esp32/esp_aes`, `src/crypto_prims` | AES-128/192/256 encrypt/decrypt, independent key/input/output byte orders, clock gating and reset |
| ESP32 cache faults | `src/esp32/esp32_cache` | Per-core cache fault status, MMU diagnostics and interrupt routing |
| ESP device state | `src/esp/esp_state` | Reserved private state ranges shared by map-backed device models |
| ESP32 multiprocessing | `src/esp/esp_multicore`, `src/esp32/esp_eri` | Independent LX6 contexts and ROM views, shared SRAM/clock, per-core interrupts and boot remapping, APP reset/release/stall and debug registers |
| ESP reset lifecycle | `src/esp/esp_reset` | Deferred CPU, digital-system and RTC reset domains; retained RAM, external devices and UART transcript |
| External ESP32 RAM | `src/esp32/esp_psram`, `src/esp32/esp32_psram_mmu` | Configurable SPI PSRAM device, QPI commands and per-core memory mapping |
| ARM CPU Core | `src/arch/arm/arm_cpu`, `src/arch/arm/arm_exec`, `src/arch/arm/arm_thumb`, `src/arch/arm/arm_thumb2` | Full ARM (A32) + Thumb/Thumb-2 interpreter, banked registers, exceptions |
| Peripherals | `src/beken/gpio`, `src/beken/periph`, `src/tuyamcu`, `src/beken/blecore`, `src/wpa2` | GPIO/PWM/SARADC decode, TuyaMCU UART1 codec+MCU, RivieraWaves BLE 5.x core, WPA2 |
| SoC & MMIO | `src/beken/emulator*` | ICU/timers (BK7231 & BK7252), UART1/UART2, flash & SPI controllers, SARADC, PWM, WDT, deep sleep, camera/EJPEG, GDMA |
| Wi-Fi & Network | `src/beken/wifimac`, `src/wifipeer`, `src/netstack`, `src/beken/tuya_config` | RivieraWaves nxmac MAC, virtual 802.11 AP/STA (open + WPA2-PSK), user-mode IP stack (ARP, DHCP, DNS, NTP, ICMP, TCP, HTTP, MQTT, TLS-PSK-GCM, `--net-forward`, PCAP capture), Tuya flash config decoder |
| Front Ends | `src/cli` (`bekensim`), `tools/sim_ui` (Win32 GUI), `tools/make_obk_config` | CLI runner, interactive Win32 GUI, OpenBeken config image tool |
| Test Suite | `tests/unittests`, `tests/self_test`, `tests/testcase_data` | Module unit tests and full firmware regression suite |

## Build

Requires a C++ compiler (`g++` on Linux or MSYS2 MinGW-w64 `g++` on Windows):

```sh
make            # bekensim(.exe), the CLI emulator
make tests      # unittests(.exe) and self_test(.exe)
make tools      # make_obk_config(.exe) and sim_ui.exe (Windows)
make all        # build all targets
make check      # build and run module unit tests
```

## Run

```sh
./bekensim firmwares/OpenBK7231T_QIO_1.18.300_mathDemo.bin --only-uart -key TUYA
```

Timers 0–2 run from the 26 MHz bank on BK7231, BK7231U, BK7231N and BK7238.
The fixed SDK tick stays active. Set `EMU_V1_TIMERS=0` to disable the new
scheduling and PWM handling. The split PWM block approximates period
interrupts at slow-tick resolution (2 ms). An enabled timer with a zero
reload reads the emulated clock without scheduling periodic interrupts.
BK7252 and BK7252N keep their existing timer behaviour.

## Tests

```sh
./unittests                     # run all module unit test suites
./sim_ui.exe --selftest         # run the Win32 simulator UI self-tests (Windows)
./self_test -j 6                # run all firmware test cases and generate report/index.html
./self_test -k "MathDemo"       # run a filtered subset of firmware test cases
```

CI runs the shared, ESP8266 and ESP32 hardware suites. Private firmware dumps
are tested separately with the hash-pinned fixture runner below.

## Espressif backends (in development)

The CLI and desktop chip selector share the same backend registry. In the CLI:

```sh
./bekensim firmware.bin --chip ESP8266 --with-boot
./bekensim firmware.bin --chip ESP32 --with-boot
./bekensim firmware.bin --chip ESP32 --with-boot --rom /path/to/esp32_rev0_rom.elf
./bekensim Sonoff-NSPanel.bin --chip ESP32 --with-boot --psram-mb 8 --adc GPIO38:1557mV --rom /path/to/esp32_rev300_rom.elf
```

`--with-boot` executes the dump's bootloader. Without it, the loader places the
application segments and starts its entry point. `--rom` optionally maps real
mask-ROM instructions from an Espressif ROM ELF or an ESP8266 64 KiB raw ROM
binary. The flash dump does not contain
that silicon ROM. `EMU_MAX_INSNS` limits a diagnostic run, and `--trace-pc` reports
execution of specified addresses. ESP8266 uses Xtensa LX106; `ESP32` means the
original Xtensa LX6 chip. `--chip ESP32-S3` (or `ESP32S3`) selects the experimental
Xtensa LX7 backend. S2 and RISC-V family images are rejected by chip ID.
`--xtal-mhz` selects the board crystal: 24/26/40 MHz for ESP8266 (default 26),
or 26/40 MHz for ESP32 (default 40). This drives clock calibration and timing.
`--psram-mb` adds 2, 4 or 8 MiB of external SPI PSRAM to an ESP32 or ESP32-S3
board; it is absent by default. The NSPanel test fixture requires external PSRAM.
Its SPI ID, configuration and memory accesses are handled by the peripheral model.
On the S3 the same memory answers both the quad command set and the octal (OPI DTR)
one of AP Memory parts on SPI1 CS1: 16-bit commands, mode registers MR0..MR8
(vendor 0x0D, density from the size) and sync reads/writes, which is what ESP-IDF's
octal PSRAM driver uses to detect, test and tune it.

For recognized classic ESP32 ROM layouts, the loader derives the APP CPU's
private ROM pointers from the supplied PRO ELF. Both CPUs then execute their
own ROM view with separate startup stacks. ROM ELF images are available from
[Espressif's ROM repository](https://github.com/espressif/esp-rom-elfs).
SRAM aliases, boot remapping and RTC memory ownership follow the
[ESP32 memory map](https://documentation.espressif.com/esp32_technical_reference_manual_en.pdf).

The desktop UI also supports ESP UART output/input, GPIO inputs, pause, stop,
and instruction/PC status. Its Config tab accepts the optional silicon ROM image
and board crystal frequency and PSRAM capacity.
UART0 appears in the primary console, with UART1/UART2 output in the second pane.

The stock firmware acceptance tests are still being brought up. A validated
image or a bootloader banner does **not** establish that its application boots.
Unsupported hardware and instructions produce explicit failures. Both chips
have legacy Wi-Fi DMA models connected to the virtual radio peer. OpenBeken
ESP32 and ESP8266 pass transmit/receive checks that require the guest to consume
an injected frame, recycle its DMA buffer and continue executing. Both pinned
OpenBeken images also pass association, DHCP, ARP, ping and complete HTTP tests
in native, accelerated and built-in ROM modes. Real ESP-IDF 5.3.6 and Arduino
ESP8266 3.1.2 SDK fixtures also complete WPA2 authentication, DHCP, ARP, ping
and encrypted HTTP in native and accelerated ROM modes; the ESP32 fixture
also passes with the built-in ROM services. CCMP and TKIP have
published-vector and DMA tests, including authentication failures and replay
rejection. ESP32 Bluetooth connection handling and several peripheral
controls remain incomplete. ESP8266 has no Bluetooth radio.
ESP snapshots are not implemented yet.

ESP32-S3 emulation is incomplete: memory mapping, dual-core startup, interrupts,
UART, legacy Wi-Fi DMA and crypto models are present, but several peripherals
remain simplified and S3 vector instructions are not implemented. The
[ESP32-S3 PlatformIO sample](samples/esp32s3/README.md) boots with the external
silicon ROM executing natively, joins a virtual WPA2 AP, obtains DHCP and completes
a real HTTPS GET through the transparent TCP proxy. Its stock guest TLS client
received HTTP 200 and the full response body. The sample documents the verified
configuration and host-time limitations; this does not establish full SDK support.
The companion [AP web control demo](samples/esp32s3/AP_README.md) runs a WPA2
access point and serves a page through `--net-forward`; its guest HTTP handlers
control a GPIO output and a counter.

ESP-IDF 5.3 / Arduino-ESP32 3.x applications with octal PSRAM, the USB Serial/JTAG
console, I2C, TWAI and NimBLE run on the S3 backend too:

- **Console.** The USB Serial/JTAG port behaves as attached to a host (a start-of-frame
  interrupt every millisecond), so `ARDUINO_USB_CDC_ON_BOOT` output and the IDF
  secondary console are delivered. The console shows UART0 until the USB port first
  prints, then the USB stream, which carries the same log.
- **I2C.** The S3 command list (RSTART, WRITE, READ, STOP, END with the S3 op codes)
  runs on TRANS_START. Without an attached bus nothing acknowledges, so an address
  probe ends in NACK as on an empty board.
- **TWAI.** SJA1000-style registers with one quiet node on the bus that acknowledges
  every frame (transmit interrupt, no error counting) and sends nothing; a
  self-reception request loops the frame back.
- **`--uart-tcp PORT:TCP`** connects UART 0/1/2 or the USB Serial/JTAG port (`usb`)
  to a listener on 127.0.0.1. What the client sends arrives one character time apart
  at the UART's configured baud rate and frame format; what the UART transmits goes
  to the client. Two emulators can be joined this way, e.g. an RS-485 master and slave.
- **`--wifi-ap SSID:PASSPHRASE`** adds an access point beside `--wifi-peer`, with its
  own network (192.168.2.0/24 for the first). A device can then run its own AP for a
  `--wifi-peer sta` client and join this one as a station at the same time.
- **`--elf FILE`** loads the firmware's symbols. If the image contains the ESP-IDF
  Bluetooth controller API (`esp_bt_controller_*`, `esp_vhci_host_*`), an HCI LE
  controller model replaces the controller library: the host stack (NimBLE or
  Bluedroid) and the VHCI glue run natively and exchange real HCI packets with the
  model. Controller-to-host packets are delivered by calling the host's
  `notify_host_recv` from the start of the FreeRTOS tick hook on core 0, one per
  tick, from a 1 KiB buffer at 0x5FF00000 that only the emulator has.
- **`--ble-central TCP`** (with `--elf`) is the far end of that link: a virtual
  central on 127.0.0.1, one client, newline-separated JSON. It reports the device's
  advertising (`{"ev":"adv",...}` with advertising and scan-response data), accepts
  `{"op":"connect"}`, `{"op":"disconnect"}` and `{"op":"l2cap","cid":4,"data":"HEX"}`,
  and reports `connected`, `l2cap` and `disconnected`. The client implements ATT,
  L2CAP signalling and SMP itself. There is no radio timing and no LE encryption.
- **`--insn-cycles N`** charges N guest clock cycles per executed instruction (1 to
  256, default 1), like QEMU's icount. Firmware whose main loop never sleeps spins
  at full speed; a larger N reaches its timed events after fewer emulated
  instructions, while computation takes N times longer in guest time.
- **`--realtime`** keeps guest time from running ahead of host time, so peers on
  `--uart-tcp`, `--ble-central` or the network see the firmware's timeouts at their
  real length.

- **eFuse, flash encryption and Secure Boot.** The S3 eFuse controller is modelled
  (BLOCK0..10, program and read commands, RD_DIS / WR_DIS, key purposes), together with
  the XTS-AES manual encryption engine (`AES_XTS_*`) and transparent decryption of cache
  reads while `SPI_BOOT_CRYPT_CNT` enables flash encryption. XTS-AES-128/256 follows
  `espsecure.py encrypt_flash_data --aes_xts`; key blocks hold key files byte-reversed, as
  `espefuse.py burn_key` writes them. A signed ESP-IDF image with Secure Boot V2 and
  flash encryption runs its real first-boot provisioning: the bootloader burns the key
  digest and the XTS key, encrypts the flash in place and resets, and the mask ROM then
  verifies the bootloader's RSA-PSS signature through the SHA and RSA accelerators.
  Reed-Solomon check values are accepted without checking.
- **`--efuse FILE`** keeps the chip's eFuses across runs (loaded when FILE exists, saved
  at exit, including after Ctrl+C or, on Windows, Ctrl+Break), and **`--flash-save FILE`**
  writes the flash at exit, so a second run is a power cycle of the same chip.
- **`--rom-boot`** (with `--rom`) powers the S3 on at the mask ROM's reset vector instead
  of loading the bootloader directly. The ROM reads the bootloader from flash itself, so an
  encrypted flash saved by `--flash-save` boots with the eFuses from `--efuse`: the ROM
  decrypts the bootloader and checks its signature, as on a provisioned chip.
- **SPI flash commands** take their address the way the flash chip latches it: the
  address phase (`USR_ADDR_BITLEN`) followed by the data phase when the address phase is
  shorter. ESP-IDF's S3 driver erases sectors that way (16 address bits plus one data byte).
- **`--pc-profile N`** samples the program counter every N instructions and prints the
  hottest functions at exit (by name with `--elf`; mask ROM functions from the `--rom`
  ELF). A sample counts for a function only within the size its ELF symbol gives; one
  outside every function shows as its 64-byte block, e.g. `0x40374080`.

Peripheral bookkeeping (timers, watchdogs, UART timeouts, TSF, Wi-Fi DMA) is evaluated
when its next deadline is due or a peripheral register is accessed, instead of before
every instruction; console output and execution are unchanged by this.

`--adc GPIO34:550mV` supplies an ESP32 analog input. `ADC1_CH0` through
`ADC1_CH7` and `ADC2_CH0` through `ADC2_CH9` select explicit channels; plain
channel numbers select ADC1. `--adc TOUT:512` supplies an ESP8266 10-bit raw
input. ESP32 raw inputs use 12-bit values, reduced according to the guest's
resolution. Voltage inputs use a deterministic nominal attenuation curve;
they do not reproduce chip-specific calibration. ADC DMA, ULP and internal
test-source conversions remain unsupported.

```sh
./unittests backends esp_image esp_image_dump xtensa esp_machine esp32_mmio esp_timing esp_spi esp_interrupts esp_exceptions esp_uart esp_eri esp32_rng esp_multicore esp_memory esp_resets esp_psram esp_gpio rom_image
ESP_FLASH_DUMPS=/path/to/FlashDumps make check-esp-dumps
./esp_firmware /path/to/FlashDumps --app --filter "Tuya BW-SHP6" --trace
./esp_firmware /path/to/FlashDumps --app --filter "OpenBeken" --wifi-rx
./esp_firmware /path/to/FlashDumps --app --filter "OpenBeken" --wifi-probe-reply
./esp_firmware /path/to/FlashDumps --app --filter "OpenBeken ESP32" --wifi-network
```

`--wifi-probe-reply` adds a stricter softAP check to the receive test: after
injecting an isolated probe request, the guest must transmit a valid probe
response to the test station with the selected AP's source, BSSID and SSID
within one simulated second. Unrelated beacons and responses do not count.
The existing `--wifi-rx` check continues to require DMA reception, recycling
and subsequent execution without requiring this additional management reply.
OpenBeken ESP32 passes the stricter reply check with the rev300 silicon ROM
and `--rom-hle`; OpenBeken ESP8266 passes with the built-in ROM services.

ESP32 transmission captures the submitted descriptor chain, serializes the
eight queues, and delivers completion after legacy PHY airtime and, for
unicast, the ACK window. A peer must acknowledge the frame for success;
an absent peer produces ACK timeout. The guest retains retry and rate-control
decisions. Masked interrupts do not stop radio progress or peer delivery,
and MAC reset cancels pending transmissions. This functional timing model
does not reproduce EDCA contention, collisions or physical RF waveforms.
The CLI and network acceptance runner share a bounded receive queue that
serializes peer frames, respects transmit turnaround, and retries a busy
receiver for at most 100 ms. The queue advances while the CPU sleeps and
discards pending frames on reset; disabled receivers and channel mismatches
drop frames.

`--wifi-network` attaches the CLI's offline virtual station and IP stack. It
requires an associated station, a DHCP address from the guest, an ICMP reply,
and a complete successful HTTP response or redirect to `GET /`, followed by at least
100,000 guest instructions and one simulated second with the link still up.
The DHCP fallback address does not qualify. HTTP framing must be complete,
including the declared body length, final chunk, or connection close.
Guest resets fail this test. Run it separately from the isolated receive and
probe tests. It does not enable host network forwarding or internet access.
The pinned OpenBeken ESP32 image passes this test with the built-in ROM services,
and with the rev300 silicon ROM in both native and `--rom-hle` modes.

For encrypted networking, `--wifi-passphrase` configures the virtual station's
WPA2-PSK credentials. The station negotiates CCMP pairwise traffic and accepts
CCMP or TKIP group keys from the guest AP. Key installation, the four-way
handshake, protected data and retransmissions run through the guest firmware
and radio DMA. Frames received before their key is installed are dropped so
normal protocol retransmission can recover. Unsupported ciphers or TKIP
fragmentation produce an explicit diagnostic. TKIP Michael-failure reporting
and countermeasures are not yet implemented.

The SDK fixtures use the public test password `codex-test-123` and require the
`WIFI_WPA2_HTTP_SERVED` application marker plus the complete network exchange:

```sh
python tests/esp/build_wifi_smoke.py --auth wpa2
python tests/esp/build_pio_smoke.py --fixture wpa2 --jobs 2
./esp_firmware --firmware build/esp-wifi-smoke/esp_wifi_smoke_flash.bin --chip ESP32 --boot-marker "Loaded app from partition" --app-marker WIFI_WPA2_HTTP_SERVED --wifi-network --wifi-passphrase codex-test-123
./esp_firmware --firmware build/esp-pio-wpa2/esp8266.bin --chip ESP8266 --app --app-marker WIFI_WPA2_HTTP_SERVED --wifi-network --wifi-passphrase codex-test-123
```

Set `ESP32_ROM` or `ESP8266_ROM` for native execution; add `--rom-hle` for
acceleration. Both modes pass these encrypted-network fixtures. The builders
record SDK/compiler versions and image hashes alongside their output.
The ESP32 fixture also passes without an external ROM. Its non-reentrant libc
wrappers delegate through the SDK's installed reentrancy and syscall callbacks;
the emulator does not open host files for guest libc calls.

On PowerShell, set `$env:ESP_FLASH_DUMPS = 'W:/GIT/FlashDumps'` before running the
test executable. The fixture manifest in `tests/esp/esp_fixtures.h` pins thirteen
Tuya, Sonoff, Emporia and OpenBeken images by SHA-256. The dedicated
`esp_firmware` tests require actual UART boot/application milestones followed by
at least 100,000 guest instructions and one simulated second without another
reset. Query-based fixtures must answer a fresh command after their first
recognizable banner or reply. The Tuya plugs must also initialize their button
and relay GPIOs and change the relay after a simulated 200 ms button press.
The button is released to the guest-configured pull-up; startup output changes
do not satisfy this interaction check. Execution must continue for one simulated
second after release. A reset discards previously observed milestones
and outstanding queries. Missing or changed fixtures fail. Set `ESP32_ROM` or
`ESP8266_ROM` to supply a silicon ROM image to these tests. Firmware bytes remain external.
The BW-SHP6 fixture waits six simulated seconds before settling and pressing
its button. The stock application ignores short presses until its 300 ms startup
timer has fired eleven times. `--button-delay-ms` overrides this fixture-specific
readiness delay for diagnostics. The runner defaults to 800 million steps and
600 seconds per sample; `--steps`
and `--timeout` adjust those limits. `--progress` prints periodic counters;
`--trace` additionally records the latest instructions on each CPU for failures.

The NSPanel acceptance fixture supplies `GPIO38:1557mV`. This approximates a 10 kOhm
thermistor at 25 C with its 11.2 kOhm divider on a 3.3 V supply, following the
[board's sensor configuration](https://github.com/olicooper/esphome-nspanel-lovelace-native/blob/dev/advanced-example.yaml).
Its pinned fixture also supplies 8 MiB PSRAM. Use `--adc` to override the sensor
input for another test condition. The factory query and continued
execution pass with the supplied ESP32 rev300 ROM and `--rom-hle`.

With a supplied ROM, the runner's optional `--rom-hle` accelerates selected
memory, string, delay, GPIO and ESP8266 SHA-1/HMAC/PBKDF2 services while keeping native ROM initialization,
allocators and radio code. The default executes the supplied ROM instructions.

`tests/esp/benchmark_firmware.py` compares saved runner binaries with alternating
paired runs, input hashes, host CPU time and wall time. It requires successful
application acceptance, no resets and identical guest counters before reporting
a speed comparison. Logs and the JSON report go under `build/esp-benchmark`:

```sh
python tests/esp/benchmark_firmware.py --baseline /path/to/old/esp_firmware --candidate ./esp_firmware --firmware /path/to/OpenESP32.bin --chip ESP32 --app-marker "Main_Init_After_Delay done" --runs 3
```

This script uses the built-in ROM services unless `--rom /path/to/rom` is given;
add `--rom-hle` to compare accelerated execution with that ROM.

For reproducible UART, timer and button/relay tests without a private dump,
`tests/esp/build_pio_smoke.py` compiles freestanding images using installed
PlatformIO Xtensa toolchains and esptool. It writes compiler versions and hashes
alongside the images. ESP32 uses its native windowed ABI; ESP8266 uses call0.
These small images exercise guest instructions and hardware, without an SDK or radio:

```sh
python tests/esp/build_pio_smoke.py
./esp_firmware --firmware build/esp-pio-smoke/esp8266.bin --chip ESP8266 --app --app-marker "PIO ESP8266 timer+uart+gpio ready" --command status --button-pin 13 --relay-pin 15
./esp_firmware --firmware build/esp-pio-smoke/esp32.bin --chip ESP32 --app --app-marker "PIO ESP32 timer+uart+gpio ready" --command status --button-pin 13 --relay-pin 15
```

The ADC fixture compiles the installed ESP-IDF 5 low-level ADC driver for ESP32
and exercises the SDK register/readout sequence on ESP8266:

```sh
python tests/esp/build_pio_smoke.py --fixture adc
./esp_firmware --firmware build/esp-pio-adc/esp32.bin --chip ESP32 --app --app-marker "PIO ESP32 ADC PASS" --adc GPIO34:550mV --adc GPIO4:550mV
./esp_firmware --firmware build/esp-pio-adc/esp8266.bin --chip ESP8266 --app --app-marker "PIO ESP8266 ADC PASS" --adc TOUT:512
```

The SPI fixture compiles the installed ESP-IDF 5 SPI HAL and exercises both
SPI2 and SPI3, modes 0 through 3, full/half-duplex transfers and completion
acknowledgement. Undriven MISO reads high:

```sh
python tests/esp/build_pio_smoke.py --fixture spi
./esp_firmware --firmware build/esp-pio-spi/esp32.bin --chip ESP32 --app --app-marker "PIO ESP32 SPI2+SPI3 SDK-HAL PASS"
```

The SPI DMA fixture compiles the installed ESP-IDF 5 SPI low-level driver and
unchanged `soc/lldesc.c`. It checks 4100-byte descriptor chains on both
controllers, RX length/ownership writeback, DMA interrupt acknowledgement,
both bit orders and the SDK's null RX link for full-duplex TX-only transfers:

```sh
python tests/esp/build_pio_smoke.py --fixture spi_dma
./esp_firmware --firmware build/esp-pio-spi_dma/esp32.bin --chip ESP32 --app --app-marker "PIO ESP32 SPI DMA SDK PASS"
```

The ESP8266 HSPI fixture compiles the installed Arduino SPI implementation and
exercises all four modes, both bit orders, duplex transfers and the high FIFO
buffer:

```sh
python tests/esp/build_pio_smoke.py --fixture hspi
./esp_firmware --firmware build/esp-pio-hspi/esp8266.bin --chip ESP8266 --app --app-marker "PIO ESP8266 HSPI Arduino PASS"
```

The simulator's `EspMachine::set_spi_bus(controller, bus)` interface attaches
an external device through `Esp32Spi::Bus`. Use controller 1 for ESP8266 HSPI,
or 2/3 for ESP32 SPI2/SPI3. The caller owns the bus object.
Transfers expose command, address, dummy and data phases with chip-select and
completion timing. ESP32 DMA uses the two shared channels selected by DPORT,
three-word descriptors in DMA-capable SRAM, and separate DMA interrupts.
Descriptor ownership, bounds, alignment and chain length are validated before
the transfer; simultaneous use of one channel by both masters is rejected.
Clock gating pauses transfers and reset cancels them. RX lengths must contain
whole bytes; half-duplex DMA cannot combine both MOSI and MISO data phases.
Buffer/descriptor writeback and DMA completion interrupts occur at transaction
completion. Individual AHB beats, intermediate descriptor progress and
`OUT_EOF_MODE` prefetch-versus-pop timing are not simulated.
ESP8266 HSPI DMA, continuous DMA, slave mode, dual/quad data and three-wire
transfers remain unsupported; individual SCLK/MOSI edges are not GPIO events.

`tests/esp/build_bt_smoke.py --idf-path /path/to/esp-idf --jobs 4` builds a
separate ESP32 controller fixture with an installed ESP-IDF environment. Run
its merged `build/esp-bt-smoke/esp_bt_smoke_flash.bin` with `ESP32_ROM` set,
`--boot-marker "Loaded app from partition"` and `--app-marker BT_HCI_VERSION_OK`.
This fixture requires real HCI Reset and Read Local Version completion events
through the SDK's VHCI interface. `--mode ble|classic|btdm` selects the controller
configuration; use a separate `--output` directory for each configuration.
For the modem-sleep regression, build with `--mode btdm --modem-sleep` and
`--output build/esp-bt-smoke-sleep`. The guest idles before each HCI command so
both commands exercise the controller's sleep and early-wake sequence. Native
ROM and accelerated ROM runs pass these checks and subsequent execution.
`--advertising` additionally sends genuine LE advertising parameter, data and
enable commands; use `--app-marker BT_ADV_COMMAND_ACCEPTED` for that fixture.
Add `--ble-advertising` to require independently observed packets as well:
the runner verifies the public address and payload, channels 37/38/39,
CRC and whitening, LE 1M airtime, repeated 100–110 ms advertising events,
and continued execution without a controller reset. The SDK fixture passes
in native and accelerated ROM modes, with 30 verified packets across ten
events in each run. The command marker alone only checks controller responses.
Build with `--scanning --mode btdm` and run with `--ble-scanning` and
`--app-marker BT_SCAN_REPORT_OK` to exercise passive BLE reception. An independent
test advertiser rotates channels 37/38/39 and supplies physical LE 1M packets.
The SDK must return at least twelve matching HCI advertising reports, recycling
its eight receive descriptors; the runner also requires reception on all three
channels and continued scan windows without a reset. Native and accelerated
ROM runs each pass with 43 received packets and fourteen completed windows.
For active scanning, build with `--active-scanning --mode btdm` and run with
`--ble-active-scanning --app-marker BT_ACTIVE_SCAN_REPORT_OK`. The external
advertiser answers genuine SCAN_REQ packets with matching SCAN_RSP packets.
The runner verifies addresses, CRC, channel, 150 us inter-frame spacing and
at least twelve SDK scan-response reports. Native and accelerated ROM runs
each pass with 42 request/response exchanges across all three channels,
thirteen completed scan windows and continued execution without a reset.
`provenance.json` records the SDK, compiler, controller library, configuration
and image hashes.

The classic Bluetooth timing model implements request-driven sleep, elapsed
low-power cycles, timed/early wake, clock correction, reset cancellation and
the RWBT interrupt. Its 23-bit kernel and 27-bit scheduler comparators use
10 ms and 625 us ticks, including wraparound and interrupt acknowledgment.
The supported low-power clock is the main crystal with an
integer divider. Wake latency is one low-power clock period and correction
completion takes one simulated microsecond; analog wake latency is not
modeled. Nonconnectable legacy BLE advertising reads the guest's exchange-RAM
event and transmit descriptors and raises the normal event-end interrupt;
the SDK produces the next event itself. Packet airtime is exact for LE 1M.
The 150 us gap between advertising channels is a deterministic functional
model assumption, not a measurement of ESP32 radio switching latency.
Public-address, unfiltered passive and active scanning accept legacy
advertisements with validated CRC and whitening. They model scan windows,
channel rotation, timed receive DMA, descriptor ownership, receive thresholds,
and event-end interrupts; the guest controller generates HCI reports itself.
Active scanning transmits SCAN_REQ and accepts correctly addressed SCAN_RSP
packets at the specified inter-frame spacing. Its bounded backoff follows
the Bluetooth Core example with a deterministic pseudorandom sequence;
this does not model the chip's RF noise or hardware random-number timing.
Scan-channel retuning is atomic in this functional model. Privacy/whitelist
filtering, connectable advertising, BLE connections and classic Bluetooth
packet transport remain unsupported.

The loader preserves the supplied flash byte-for-byte. In particular, it does
not silently convert OpenBeken configuration or manufacture an NVS partition.

The radio calibration peripherals use deterministic functional models. ESP8266
idle I/Q samples vary by at most three ADC units, and PLL calibration takes
20 simulated microseconds with a tuning result derived from the programmed
divider and board crystal. These values let the guest perform its calibration
algorithm reproducibly; they are not measurements of physical RF performance
or a source of cryptographic entropy.
