# ESP32-S3 AP web control demo

This second PlatformIO environment runs the ESP32-S3 as a WPA2 access point
and HTTP server. It uses the stock Arduino `WiFi` and `WebServer` libraries.

- SSID: `BekenS3AP`
- Public demo password: `sample-pass-123`
- AP address: `192.168.4.1`
- Page controls: turn GPIO 4 on/off, increment a counter, and reset the counter.

GPIO 4 is a general-purpose output, not the board's onboard RGB LED. The counter
and output state live in the firmware and reset on reboot. The page has no external
assets or internet dependency. Anyone connected to the demo AP can use its controls.

## Build

From the repository root:

```sh
pio run -d samples/esp32s3 -e esp32s3-ap
```

If PlatformIO is not on PATH, on Windows:

```powershell
& "$env:USERPROFILE/.platformio/penv/Scripts/python.exe" -m platformio run -d samples/esp32s3 -e esp32s3-ap
```

This produces `.pio/build/esp32s3-ap/flash.bin` with the bootloader, partitions
and application. The original `esp32s3` environment remains the HTTPS client demo.
Copy `include/ap_config.example.h` to ignored `include/ap_config.h` to customize
the credentials, channel or output pin, then rebuild.

## Emulate and open the page

Build BekenSimulator with `make`. Use the external S3 silicon ROM described in
the [main sample README](README.md), then run:

```sh
python samples/esp32s3/run_ap_emulator.py
```

The runner executes the ROM and firmware natively, attaches a virtual WPA2
station and forwards `127.0.0.1:8080` to the guest's port 80. After the station
receives a DHCP lease from the ESP32-S3, open:

[ESP32-S3 control panel](http://127.0.0.1:8080/)

The HTTP responses and control actions are handled by the emulated firmware.
The host bridge only transports network traffic. No host web server or
`--net-out` is used. The virtual AP is not broadcast by the host's physical
Wi-Fi adapter.

The default run stops after 900 host seconds. Use `--seconds 0` to keep serving
until Ctrl+C. Use `--port 8081` if port 8080 is busy. The runner also accepts
`--rom`, `--emulator`, `--flash`, `--ssid`, `--password`, `--channel`, `--log`,
`--instructions`, `--pcap` and `--pcap-ip`. Match the peer credentials/channel
to the firmware if you customize them.

For a bounded HTTP acceptance check that exercises the controls and then stops:

```sh
python samples/esp32s3/run_ap_emulator.py --check --pcap build/s3-ap-radio.pcap --pcap-ip build/s3-ap-ip.pcap
```

This checks the actual page and associated station, switches the output on and
off, resets the counter, increments it twice, and reads the final state back
over a new HTTP connection. Only a completed check returns exit code 0.

## Run on hardware

Upload the `esp32s3-ap` environment to an ESP32-S3-DevKitC-1-N8, join `BekenS3AP`
from a phone or laptop, and open `http://192.168.4.1/`. The board serves the same
page and API. GPIO 4 can drive an appropriately connected external LED or be
observed with a meter.

## HTTP API

| Method | Path | Body | Result |
| --- | --- | --- | --- |
| GET | `/` | | Control page |
| GET | `/api/state` | | Output, counter, pin, station count, uptime |
| POST | `/api/output` | `value=on` or `value=off` | Updated state |
| POST | `/api/counter` | `action=increment` or `action=reset` | Updated state |

POST bodies use `application/x-www-form-urlencoded`. Invalid commands return
HTTP 400 and unknown paths return HTTP 404. State responses disable caching.

## Native emulation verification

The stock PlatformIO firmware was built and run with the external S3 silicon
ROM executing natively, without ROM HLE or SDK call interception. The capture
confirmed AP beacons, all four WPA2 handshake messages, DHCP assigning the
station `192.168.4.2`, ARP and a successful ping.

Through the loopback forwarding proxy, the firmware served the HTML page,
reported one connected station, applied output on/off and counter reset plus
two increments, and retained the resulting state across new HTTP connections.
UART markers confirmed each operation. This validates the page's HTTP controls;
browser button clicks could not be verified because the in-app browser failed
to attach during this run.

A separate fresh run with `--check --port 8081` completed all checks and returned
exit code 0 in 51.4 host seconds. An invalid output command returned HTTP 400
without changing the previously verified output/counter state.

Logs and radio/IP captures from this validation are in the ignored
`build/esp32s3-validation/` directory (`run-native-ap-browser.log` and
`native-ap-browser*.pcap`, plus `run-native-ap-check.log` and
`native-ap-check*.pcap`). These results cover this AP sample, not every
ESP32-S3 peripheral or SDK configuration.
