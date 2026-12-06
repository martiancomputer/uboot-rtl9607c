# Bismarck RAM-only UART loader

Experimental RTL9607Cv2 loader entered through the Bismarck preloader CLI.
It writes only bounded DRAM and the UART transmit register, plus native cache
maintenance. It contains no NAND updater, environment writer, PLL setter or DDR
initialization. The preloader's existing `xmodem` command must not be used.

Reference: [jameywine/bismarck-preloader](https://github.com/jameywine/bismarck-preloader),
commit `2f127fb4915a2d02ffc3af2be860635ba8594c3d`. UART, CLI, cache operations and
`uboot_bring_up` were corroborated against the stock binary/live memory.

## Fixed memory layout

| Purpose | CPU virtual range | Physical range |
|---|---|---|
| Receiver code/data reservation | `0xa1000000`–`0xa1007fff` | `0x01000000`–`0x01007fff` |
| Receiver stack reservation | `0xa1010000`–`0xa101ffff` | `0x01010000`–`0x0101ffff` |
| U-Boot receive window | `0xa3000000`–`0xa30fffff` | `0x03000000`–`0x030fffff` |
| U-Boot cached entry | `0x83000000` | `0x03000000` |

These ranges were checked for this board/preloader against the SRAM-resident PLR,
TLB-backed SRAM page pool, live SRAM stack, later DRAM stack below 7 MiB, staging
at 7 MiB, decode scratch at DRAM base, and the 256 MiB DRAM configuration. They are
not a generic layout for every Realtek board. Do not reuse on another layout.

The tiny probe (`addiu v0,zero,0x1234; jr ra; nop`) runs uncached without a stack
or stores, then the uploader restores and verifies the original three words.
The full receiver uses a private uncached stack and preserves the CLI SP/GP/RA.

## Build and operate

Set `CROSS_COMPILE` to the installed big-endian MIPS toolchain prefix. Use an
output directory outside the source tree:

```sh
sh tools/bismarck-ramboot/build.sh "$OUTPUT_DIR"
python3 tools/bismarck-ramboot/test_host.py
```

Outputs include `receiver.elf`, `receiver.bin`, linker map, disassembly, ELF memory
map, symbols and compiler stack-usage measurements. Two builds in separate output
directories must compare identically. The build uses no libc or external runtime.

With exclusive serial ownership and the router already at the **preloader** `]`
prompt, define `PORT`, `LOG`, `OUTPUT_DIR`, `UBOOT_BIN`, `UBOOT_ELF`, and `MANIFEST`:

```sh
python3 tools/bismarck-ramboot/upload.py "$PORT" --log "$LOG" probe
python3 tools/bismarck-ramboot/upload.py "$PORT" --log "$LOG" install "$OUTPUT_DIR/receiver.bin"
python3 tools/bismarck-ramboot/test_protocol.py "$PORT" --log "$LOG"
python3 tools/bismarck-ramboot/upload.py "$PORT" --log "$LOG" transfer "$UBOOT_BIN" --elf "$UBOOT_ELF" --manifest "$MANIFEST"
```

Transfer returns to the preloader CLI; it never automatically boots. Inspect the
manifest and status before the separate, deliberate execution step:

```sh
python3 tools/bismarck-ramboot/upload.py "$PORT" --log "$LOG" handoff "$UBOOT_BIN" --elf "$UBOOT_ELF" --manifest "$MANIFEST"
```

The admission check requires matching ELF32 big-endian MIPS executable segments
linked at `0x83000000`. It accounts for U-Boot's `0xff` objcopy section-gap fill.
The current board uses appended DTB bytes; the whole raw image, including its
trailer, is covered by transfer SHA256/CRC32. This implementation does not build
or flash a Bismarck NAND image and does not relocate a differently linked binary.

## Protocol and bounds

UART is unchanged at 115200 baud. Accesses are volatile 32-bit words, register
stride four, top byte data. RX accepts `(LSR & 0x8f000000) == 0x01000000`; line
errors abort. TX waits for `0x20000000`. No divisor/FIFO/clock changes occur.

After `call <receiver> 1 <length> <crc32>`, the receiver emits `BRX1 READY`.
Each packet has four big-endian words: magic `0x42525831`, expected byte offset,
payload length (1–256), and payload CRC32, followed by that many bytes. A chunk is
copied only after CRC verification. ACK is one byte `0x06`. Stop-and-wait and
16-byte paced host bursts avoid overrunning the UART/USB bridge. No automatic
retries run after an error, because the receiver may already have returned to CLI.

The target is fixed in code; the protocol cannot supply an address. Total length
must be 1–1,048,576 bytes. Subtraction-based checks prevent offset/length overflow.
Whole-image CRC is recalculated from received DRAM before handoff is armed, and
again before execution. CRC32 detects transfer corruption; it is not a signature
or an authentication mechanism. This tool assumes trusted local console access.

The clock-aware receiver reads the existing 28-bit preloader LX timer, validates
its enable/mode/divider and LX clock, and cross-checks CP0 Count against a bounded
20 ms LX window. No timer or PLL registers are written. Real deadlines use LX:
two seconds per byte and 180 seconds overall, with wrap accumulation and a finite
stalled-counter guard. Relevant PLL/CMU/timer changes abort transfer. Unknown
layouts or failed calibration fail closed; physical validation of the new timing
backend is required before replacing a tested receiver.

Read diagnostic status without clearing transfer admission:

```sh
python3 tools/bismarck-ramboot/upload.py "$PORT" --log "$LOG" status "$OUTPUT_DIR/receiver.symbols"
```

Status version 2 reports source/rate, calibration deltas, elapsed ticks/seconds,
standard errno and the specific idle/overall/stall/clock-change cause. Handoff
now interrupts the U-Boot countdown once, case-insensitively. Returning to the
Bismarck prompt is a failure, not successful U-Boot startup. `upload-interrupt.py`
is a compatibility wrapper for this canonical implementation.

Native D-cache/I-cache callbacks are checked against this board's exact live
pointers. Caches are flushed before receiving to remove dirty cached aliases,
then in native order before the cached entry. Handoff copies the native clock
context and NAND-info pointer into a private-stack context passed in `a0`.
CP0/TLB configuration is otherwise inherited; no PLL/DDR reinitialization runs.
The stack location differs from the native later stack and is intentionally
private. The image's normal startup then establishes its own stack/CPU state.

Successful direct CLI entry and U-Boot relocation do not prove Ethernet readiness,
NAND-update safety or redundant-copy fallback. This test stops at the U-Boot
console; PHY calibration and Ethernet need separate validation.

Raw logs, dump contents and local manifests are private test artifacts. Keep them
outside tracked source. No commit or publication is performed by these tools.


## Read-only NAND performance tests

The RTL9607Cv2 NAND reader supports the board device-tree property
`spi-rx-bus-width = <4>`. Commands and addresses remain single-lane; only
full-page cache data uses the documented `6b` quad-output command. The driver
compares complete data and spare bytes against single-lane reads at four
physical page locations before accepting wider reads. A comparison failure
falls back to single-lane operation; an engine timeout quarantines the DMA
buffer and fails the probe. Clock divider, feature/OTP registers and the
factory BCH6/tag format are not changed.

Build with `CONFIG_RTL9607C_NAND_READ_TEST=y` only for engineering RAM boots.
The normal configuration leaves these diagnostic commands out:

```
nandreadtest 2 0 1 1800000 512 3 1 verify
nandfaulttest 3000
```

`nandreadtest` arguments select data width (0/1/2 means one/two/four lanes),
ready-poll delay, array/BCH overlap, physical byte offset in hexadecimal,
page count, repetitions, mode, and the literal `verify`. Allocation and
physical-read bounds are checked. Page count is limited to 8192; allocation
can fail earlier under the ordinary U-Boot heap limit. Modes are raw main
plus spare (0), BCH-checked main plus spare (1), repeated cache reads with
CPU copies (2), cache-engine-only throughput (3), and the actual multi-page MTD/BCH path (4). Modes 0 and 1 compare
all returned bytes to independent single-lane baseline reads outside the
timed section. Mode 3 verifies the final repeated cache page and excludes
new array reads, BCH and per-page CPU copies; its throughput must never be
reported as sustained unique-page NAND throughput. Mode 4 compares contiguous
main and spare output against single-lane BCH baseline reads, exercising the
normal read callback and both private DMA buffers.

`nandfaulttest` searches at most 64 physical pages for programmed sectors,
then injects one through six bit errors in each sector of the private RAM
buffer and verifies BCH correction and CPU-cache visibility against the
unmodified reference. NAND data is never programmed or erased by this test. With both buffers
available, the correction test runs while a separate NAND cache DMA is active
and validates that second buffer as well.

The GEN2 chip-select register is asynchronous. Every read transaction must
observe the selected/deasserted state in the status register before the
next command. Omitting the deassert acknowledgement caused repeated quad
cache reads to return all ones even though less demanding page-read tests
passed. Keep the acknowledgement and bounded timeout when optimizing.

Run the host regressions before a hardware test:

```
python3 tools/bismarck-ramboot/test_nand_dma.py
python3 tools/bismarck-ramboot/test_erased_sector.py
python3 tools/bismarck-ramboot/test_nand_select.py
python3 tools/bismarck-ramboot/test_nand_cache_ecc.py
python3 tools/bismarck-ramboot/test_nand_read_pipeline.py
```

All engine buffers stay private and aligned. Cached CPU views are read-only,
invalidated after DMA and after corrections. Multi-page reads may issue the
next array read only after the preceding cache transfer completes; the
independent BCH engine and CPU copy can run during that array read. A second
private 4 KiB allocation permits the next cache transfer to run concurrently
with BCH/copy work on the preceding page. If that allocation is unavailable,
the original single-buffer path remains supported. Pending
prefetches are drained on ordinary errors, and timed-out engines remain
quarantined. Programming/erasure scope is unchanged by these read changes.
