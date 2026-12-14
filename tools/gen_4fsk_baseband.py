#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Generate a synthetic 4FSK discriminator-audio stream (raw s16le mono).

Used to feed the BK7252 audio ADC in the emulator (BK_AUDIO_IN). Symbol levels
are the DMR 4FSK deviation mapping (ETSI TS 102 361-1 table 10.3): dibit
00 -> +1, 01 -> +3, 10 -> -1, 11 -> -3. Pulses are root-raised-cosine filtered
(alpha 0.2) and sampled at the requested rate. Defaults to 24 kSa/s (5 samples
per symbol at 4800 sym/s), the HF6853 firmware's ADC capture rate; pass
--rate 96000 for a 20-samples/symbol stream.
"""
import argparse, math, struct

def rrc_taps(sps, alpha, span):
    n = span * sps + 1
    c = (n - 1) / 2.0
    out = []
    for i in range(n):
        t = (i - c) / sps
        if abs(t) < 1e-9:
            v = 1.0 - alpha + 4 * alpha / math.pi
        elif abs(abs(4 * alpha * t) - 1.0) < 1e-9:
            v = (alpha / math.sqrt(2)) * ((1 + 2 / math.pi) * math.sin(math.pi / (4 * alpha))
                                          + (1 - 2 / math.pi) * math.cos(math.pi / (4 * alpha)))
        else:
            v = (math.sin(math.pi * t * (1 - alpha)) + 4 * alpha * t * math.cos(math.pi * t * (1 + alpha))) \
                / (math.pi * t * (1 - (4 * alpha * t) ** 2))
        out.append(v)
    c0 = out[len(out) // 2]
    return [v / c0 for v in out]

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--rate', type=int, default=24000)
    ap.add_argument('--symrate', type=int, default=4800)
    ap.add_argument('--pattern', default='3920', help='hex bit pattern repeated MSB first')
    ap.add_argument('--alpha', type=float, default=0.2)
    ap.add_argument('--span', type=int, default=6)
    ap.add_argument('--level', type=int, default=9000, help='amplitude for level 1; 3 -> 3*level')
    ap.add_argument('--seconds', type=float, default=0.5)
    ap.add_argument('--out', required=True)
    ap.add_argument('--levels', default='1,3,-1,-3',
                    help='dibit 00,01,10,11 levels (DMR: 1,3,-1,-3; multiplied by level/3)')
    ap.add_argument('--dmr-sync', default='', help='hex 48-bit DMR SYNC inserted every 132-dibit burst')
    ap.add_argument('--slot-gap', type=int, default=0, help='zero-level symbols after each 132-dibit burst')
    ap.add_argument('--dmr-superframe', action='store_true', help='DMR same-timeslot superframe: burst every 288 symbols, sync only on burst A of each 6-burst superframe')
    a = ap.parse_args()
    vals = [float(x) for x in a.levels.split(',')]
    sps = a.rate / float(a.symrate)
    if abs(sps - round(sps)) > 1e-6:
        raise SystemExit('rate/symrate must be integer')
    sps = int(round(sps))
    nsamp = int(a.rate * a.seconds)
    nsym = int(math.ceil(nsamp / float(sps))) + 2 * a.span + 2
    taps = rrc_taps(sps, a.alpha, a.span)
    pat_bits = []
    for ch in a.pattern:
        v = int(ch, 16)
        pat_bits += [(v >> (3 - i)) & 1 for i in range(4)]
    if a.dmr_sync:
        sb = []
        for ch in a.dmr_sync:
            v = int(ch, 16)
            sb += [(v >> (3 - i)) & 1 for i in range(4)]
        if len(sb) != 48:
            raise SystemExit('--dmr-sync must be 12 hex digits (48 bits)')
        # build dibit stream: 54 payload + 24 sync + 54 payload per 132-dibit burst
        syms_bits = []
        nbursts = int(math.ceil((nsamp / float(sps) + 2 * a.span + 2) / (132 + a.slot_gap))) + 1
        pos = 0
        for _ in range(nbursts):
            for _k in range(54 * 2):
                syms_bits.append(pat_bits[pos % len(pat_bits)]); pos += 1
            syms_bits += sb
            for _k in range(54 * 2):
                syms_bits.append(pat_bits[pos % len(pat_bits)]); pos += 1
        bits = syms_bits
    else:
        bits = pat_bits
    # pulse train at 1 sample/symbol, then interpolate with taps
    syms = []
    unit = 132 + a.slot_gap
    sbits = None
    if a.dmr_superframe and a.dmr_sync:
        sbits = []
        for ch in a.dmr_sync:
            v = int(ch, 16)
            sbits += [(v >> (3 - i)) & 1 for i in range(4)]
    for k in range(nsym):
        if sbits:
            phase = k % 1728
            slot = phase // 288
            off = phase % 288
            if off >= 132:
                syms.append(0.0)
                continue
            dB = off
            if slot == 0 and 54 <= dB < 78:
                si = (dB - 54) * 2
                b1, b0 = sbits[si], sbits[si + 1]
            else:
                bi = ((slot * 108) + dB) * 2
                b1 = bits[bi % len(bits)]
                b0 = bits[(bi + 1) % len(bits)]
            d = (b1 << 1) | b0
            syms.append(vals[d] * (a.level / 3.0))
            continue
        if a.dmr_sync and (k % unit) >= 132:
            syms.append(0.0)
            continue
        b1 = bits[(2 * k) % len(bits)]
        b0 = bits[(2 * k + 1) % len(bits)]
        d = (b1 << 1) | b0
        syms.append(vals[d] * (a.level / 3.0))
    out = [0.0] * (len(syms) * sps)
    # convolve upsampled impulses with taps
    for k, s in enumerate(syms):
        base = k * sps
        for j, t in enumerate(taps):
            idx = base + j - (len(taps) // 2)
            if 0 <= idx < len(out):
                out[idx] += s * t
    with open(a.out, 'wb') as f:
        for i in range(nsamp):
            v = int(max(-32768, min(32767, round(out[i]))))
            f.write(struct.pack('<h', v))
    print('wrote', a.out, nsamp, 'samples', len(bits), 'bit pattern', a.pattern, 'sps', sps)

if __name__ == '__main__':
    main()
