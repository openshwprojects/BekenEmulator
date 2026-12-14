<!-- SPDX-License-Identifier: GPL-3.0-only -->

# BK7252 audio codec block — behavioural specification

Clean-room specification for the emulator model in `src/beken/audio.cpp`.
It records hardware facts (register addresses, bit fields, FIFO and interrupt
behaviour) gathered from publicly readable register descriptions and from
observed firmware accesses. No source code from the vendor SDK (which carries no
open-source licence) or from GPL-2.0 projects is copied into the emulator; only
these facts are used.

## Register block

Base `0x00802B00`, 32-bit words, offsets in bytes:

| Offset | Name | Behaviour |
|---|---|---|
| `0x00` | `AUDIO_CONFIG` | `[1:0]` ADC sample rate (0=8k, 1=16k, 2=44.1k, 3=48k); `[2]` DAC_ENABLE; `[3]` ADC_ENABLE; `[4]` DTMF_ENABLE; `[5]` LINEIN_ENABLE; `[7:6]` DAC sample rate (same encoding) |
| `0x04..0x0C` | DTMF config 0..2 | storage |
| `0x10..0x18` | ADC/DAC filter config and coefficients | storage |
| `0x1C..0x24` | DAC filter config and coefficients | storage |
| `0x28` | `AUD_FIFO_CONFIG` | `[4:0]` DAC right read threshold; `[9:5]` DAC left read threshold; `[14:10]` DTMF write threshold; `[19:15]` ADC write threshold; `[20]` DAC_R_INT_EN; `[21]` DAC_L_INT_EN; `[22]` DTMF_INT_EN; `[23]` ADC_INT_EN; `[24]` LOOP_TON2DAC; `[25]` LOOP_ADC2DAC |
| `0x2C..0x34` | AGC config 0..2 | storage |
| `0x38` | `AUD_AD_FIFO_STATUS` | read: FIFO levels and interrupt flags; write: W1C status bits |
| `0x3C` | `AUD_AGC_STATUS` | storage/zero |
| `0x40` | `AUD_DTMF_FIFO_PORT` | storage (DTMF not modelled) |
| `0x44` | `AUD_ADC_FIFO_PORT` | read pops one 32-bit L/R sample word (`L` bits 15:0, `R` bits 31:16); empty reads 0 |
| `0x48` | `AUD_DAC_FIFO_PORT` | write pushes one 32-bit L/R sample word; ignored when full |
| `0x60` | `AUD_EXTEND_CFG` | `[0]` DAC_FRACMOD_MANUAL; `[1]` ADC_FRACMOD_MANUAL |
| `0x64` | `AUD_DAC_FRACMOD` | fractional divider for DAC rate |
| `0x68` | `AUD_ADC_FRACMOD` | fractional divider for ADC rate |
| `0x6C..0xBC` | HPF2/filter coefficient registers | storage |

Note: the earlier guess that `0x00802B44/0x00802B48` were "codec control words"
was wrong. They are the ADC and DAC FIFO data ports; the control registers are
at `0x00802B00/0x00802B28/0x00802B38`.

## Sample rates

When the manual fractional-mode bit is clear for a side, the rate is the
`AUDIO_CONFIG` selection (`8000/16000/44100/48000`). When set, the divider word
`fracmod` yields `rate = 12000 * 0x043B5554 / fracmod` for the ADC and
`rate = 48000 * 0x043B5554 / fracmod` for the DAC, clamped to 1000..96000 Hz.
The DAC divider has a 4x base. Observed firmware programming: ADC 24 kSa/s
(capture, `ADC_FRACMOD=0x021DAAAA` = CONST_DIV_48K>>1); DAC 8 kSa/s by field
selection in RX and 24 kSa/s in digital calibration TX
(`DAC_FRACMOD=0x0876AAA8` = CONST_DIV_48K<<1). `0x043B5554` is the SDK's
`CONST_DIV_48K`; for the ADC `0x021DAAAA` gives 24 kHz, `0x06590000` gives
8 kHz and `0x01964000` gives 32 kHz. Field selections `0..3` map to
8/16/44.1/48 kHz when manual fractional mode is off.

## FIFOs, thresholds and interrupts

Each FIFO holds 32 32-bit words.

Status bits (`0x2B38`, read):

| Bit | Meaning |
|---|---|
| 0/1 | DAC right/left near full (level >= 24) |
| 2 | ADC near full |
| 4/5 | DAC right/left near empty (level <= 8) |
| 6 | ADC near empty |
| 8/9 | DAC right/left full (level == 32) |
| 10 | ADC full |
| 12/13 | DAC right/left empty |
| 14 | ADC empty |
| 15 | DTMF empty |
| 16 | DAC_R_INT_FLAG |
| 17 | DAC_L_INT_FLAG |
| 18 | ADC_INT_FLAG |
| 19 | DTMF_INT_FLAG |

Flag conditions:
- DAC refill flag: corresponding interrupt enable set and read threshold
  (`[4:0]` for R, `[9:5]` for L) non-zero and DAC level <= threshold.
  A zero threshold disables the flag (the SDK comments that a zero DAC
  threshold must not be used).
- ADC flag: `ADC_INT_EN` set, write threshold `[19:15]` non-zero and ADC level
  >= threshold.
- Writing `0x2B38` clears flags; the model derives flags from current level and
  enable state, so a W1C write has no lasting effect once the ISR has drained or
  filled the FIFO.

Interrupt line: audio uses ICU bit 10 (`IRQ_AUDIO = 10`). The block requests
it while any enabled interrupt flag is active.

## Sampling model

The emulator's device clock is instruction-count based:
`TIMER_INSNS_PER_SEC = 5,000,000` (one slow tick is 10,000 instructions = 2 ms).
Each pacing call advances per-side fractional accumulators by
`elapsed_insns * sample_rate`; every `TIMER_INSNS_PER_SEC` accumulated units
emits one sample. ADC emits into the ADC FIFO (silence when no injected source
is configured); DAC drains one word per DAC sample when the DAC FIFO is not
empty. After each sample, GDMA channels with audio request lines are serviced
so the FIFO level stays in step with the sample clock.

The ADC FIFO receives injected samples (`set_audio_input`, raw signed 16-bit
little-endian mono, or `BK_AUDIO_IN=<file>`); DAC output is accumulated for
tests and diagnostics (`audio_capture()`).

Test expectations: 1000 instructions at 48 kSa/s produce 9 samples
(remainder carried); 3000 instructions produce 28.
