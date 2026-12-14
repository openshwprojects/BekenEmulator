<!-- SPDX-License-Identifier: GPL-3.0-only -->

# Provenance and third-party attribution

The BK7252 audio and GDMA models in this directory are clean-room
reimplementations written for BekenEmulator. Their behavioural notes were
derived from hardware facts (register addresses, bit fields, FIFO and
interrupt semantics) and from the following sources:

- BK7252 General DMA hardware documentation from the MIT-licensed
  [Apache02/bk7252-cam](https://github.com/Apache02/bk7252-cam) project
  (`docs/hardware/dma.md`). Its licence notice is reproduced below.
- Publicly readable BK7252 register descriptions and observed firmware
  register accesses. The vendor SDK carries no open-source licence; no vendor
  SDK source code, headers, or binary blobs are copied into this repository.
- GPL-2.0 protocol sources were consulted only for protocol/hardware facts;
  no GPL-2.0 source code is included or linked here.

## Apache02/bk7252-cam MIT licence

```
MIT License

Copyright (c) 2024-2026 Aleksey Priymachuk

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```
