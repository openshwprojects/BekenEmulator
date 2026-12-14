<!-- SPDX-License-Identifier: GPL-3.0-only -->

# BK7252 GDMA v1 — behavioural specification

Clean-room specification for the emulator model in `src/beken/audio.cpp`.
The register map and repeat/loop/width behaviour combine the MIT-licensed
bk7252-cam hardware documentation (`docs/hardware/dma.md`) with hardware facts
read out of the unlicensed vendor SDK; no SDK or GPL-2.0 source code is copied
into the emulator.

## Register map

Base `0x00809000`. Six channels, each 8 words (`0x20` bytes), channels
`n = 0..5` at `base + 0x20*n`:

| Offset | Name | Notes |
|---|---|---|
| `0x00` | `config` | `[0]` enable; `[1]` finish int enable; `[2]` half-finish int enable; `[3]` repeat mode; `[5:4]` source width (`0=8b,1=16b,2=32b`); `[7:6]` destination width; `[8]` source addr increment; `[9]` destination addr increment; `[10]` source loop; `[11]` destination loop; `[13:12]` channel priority; `[31:16]` transfer length minus 1 |
| `0x04` | `dst_start_addr` | |
| `0x08` | `src_start_addr` | |
| `0x0C` | `dst_loop_end_addr` | exclusive |
| `0x10` | `dst_loop_start_addr` | |
| `0x14` | `src_loop_end_addr` | exclusive |
| `0x18` | `src_loop_start_addr` | |
| `0x1C` | `mux_reqs` | `[3:0]` source request mux (`2` = AUDIO_TX_REQ, i.e. ADC FIFO); `[7:4]` destination request mux (`2` = AUDIO_RX_REQ, i.e. DAC FIFO); `[8]` `dtcm_wr_wait_word`; 4-bit interval fields in bits 15:12/19:16 on the BK7221U variant |

Global registers (`base + offset`):

| Offset | Name | Notes |
|---|---|---|
| `0xC0 + 4*n` | `INT_CNTS[n]` | `[16:0]` remaining bytes in current cycle; `[27:24]` finish count (0..15); `[31:28]` half-finish count (0..15) |
| `0xDC` | `prio_mode` | `[0]` fixed priority (model stores it; arbitration is not modelled) |
| `0xE0` | `int_status` | `[5:0]` finish flags; `[13:8]` half-finish flags; write 1 to clear |
| `0x100 + 4*n` | `src_pause_addr[n]` | read/write storage |
| `0x120 + 4*n` | `dst_pause_addr[n]` | read/write storage |
| `0x140 + 4*n` | `src_rd_addr[n]` | live source pointer (next byte to read) |
| `0x160 + 4*n` | `dst_wr_addr[n]` | live destination pointer (next byte to write) |

`IRQ_GENERDMA = 15`. The block requests ICU bit 15 while any `int_status`
finish/half-finish bit is set.

## Transfer semantics

- A transfer moves `config[31:16] + 1` bytes per cycle; the field encodes the
  length minus one. `INT_CNTS.remaining` counts bytes remaining in the cycle.
- Source reads fetch 32 bits from the source address and keep the low
  `2^src_width` bytes in an internal little-endian accumulator. Destination
  writes drain `min(remaining, 2^dst_width)` bytes from the accumulator and
  merge only those byte lanes into the destination word; the other lanes are
  preserved. Widths are independent.
- Source and destination addresses step by +4 per read/write when the
  corresponding increment bit is set, regardless of the data width.
- Loop side: after stepping past the exclusive `loop_end_addr`, the address
  returns to `loop_start_addr`. A zero loop start or end disables wrapping on
  that side.
- Starting: any 0→1 transition of `enable` starts a fresh cycle from
  `src_start_addr` / `dst_start_addr` and reloads the remaining length.
- Finish: a non-repeat channel clears `enable` and stops; repeat mode reloads
  the remaining length and continues from the current addresses without
  reloading start addresses. `fin_cnt`/`hfin_cnt` increment (saturating at 15)
  on each event; `int_status` bits are raised only when the corresponding
  interrupt-enable bit is set in `config`.
- Half-finish is raised once per cycle when bytes moved reach half of the
  cycle length.
- Clearing `enable` mid-transfer abandons the transfer and keeps the remaining
  count and pointers for telemetry.
- Peripheral pacing: a channel whose source mux is AUDIO_TX_REQ (or whose
  source address is the ADC FIFO port `0x00802B44`) stalls when the ADC FIFO is
  empty; a channel whose destination mux is AUDIO_RX_REQ (or whose destination
  is the DAC FIFO port `0x00802B48`) stalls when the DAC FIFO is full. All
  other channels complete from/to memory immediately.
- A source or destination address outside mapped memory reads as zero / drops
  the write rather than faulting.

## Observed firmware use (RT-4D HF6853, .24 image)

- Audio ADC capture: channel 2, `mux=0x02`, `config=0x03BF0AAB`
  (repeat, 32-bit both sides, source fixed at `0x00802B44`, destination
  incrementing, destination loop window `0x00900E84..0x00901D84`, 960-byte
  cycles).
- Audio DAC playback: channel 1, `mux=0x20`, `config=0x0B3F05AF`
  (repeat, 32-bit both sides, source incrementing with loop window
  `0x00900280..0x00900DC0`, destination fixed at `0x00802B48`, 2880-byte
  cycles).
- Firmware polls channel 2's `dst_wr_addr` telemetry (`0x00809168`) through its
  ring-buffer fill calculation; the model returns the live pointer.
