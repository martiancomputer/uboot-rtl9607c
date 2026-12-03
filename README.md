# RTL9607Cv2 experimental U-Boot

U-Boot 2027.01-rc3 support for the tested RTL9607Cv2 board with 256 MiB RAM,
Bismarck 3.7, LUNA GMAC and ESMT SPI-NAND. Upstream documentation is in README
and doc/. Existing board names are preserved.

## Build and RAM installation

Install a big-endian MIPS cross compiler, GNU build tools, device-tree compiler,
Python 3, matching OpenSSL development headers/libraries, and pyserial.

    export CROSS_COMPILE=<toolchain-prefix>
    export OUTPUT_DIR=<absolute-build-directory>
    make O="$OUTPUT_DIR" rtl9607cv2_nand_defconfig
    make O="$OUTPUT_DIR" -j4
    sh tools/bismarck-ramboot/build.sh "$OUTPUT_DIR/receiver"

Follow [the UART receiver guide](tools/bismarck-ramboot/README.md) from the
Bismarck CLI. Run its probe, receiver installation, transfer and CRC checks,
then the explicit handoff. Keep the ELF and binary from the same build.
Verify imported environment, stockboot policy, UART, Ethernet, TFTP, stock
kernel and custom kernel boots before permanent installation.

## NAND permissions

The NAND configuration enables saveenv and scoped writes. Controller checks
reject programming and erase overlapping physical [0,0x40000), the Bismarck
reservation. Remaining NAND is writable. Reads cover the entire chip.
The dedicated 1 MiB environment occupies [0x100000,0x200000).
The expanded write scope requires fresh hardware validation.

## Permanent installation

First back up complete NAND data and raw OOB, partition layout, bad-block map
and decoded environment. Verify independent Bismarck UART recovery.
Run python3 tools/bismarck-ramboot/package.py --help and package the tested
binary with its matching ELF. Inspect the generated manifest.

The tested bootloader copy extents start at 0x40000 and 0x80000, each 256 KiB.
Bismarck occupies the preceding 256 KiB. Installation requires a validated
board-specific NAND writer with the same BCH6/OOB and bad-block semantics.
Raw-OOB images must not be supplied to data-only MTD or UBI write commands.
This repository has no universal automatic flashing command.

Update copy two first, read back and compare every byte, then update and
verify copy one. Preserve Bismarck, environment and firmware/data partitions.
The two copies provide no proven automatic rollback guarantee after power loss.
Cold-boot through Bismarck and repeat the boot checks. Test saveenv with a
disposable variable, cold-boot to verify it, then remove it and save again.
Keep factory clocks as the default.

## Current limitations

Earlier environment support passed physical hardware tests. The expanded
scoped-write candidate needs a new RAM-boot and boundary-validation pass.
The software reset hook remains incomplete. Use a supported Linux reboot
or controlled power cycle. Compilation alone does not establish installation
readiness.
