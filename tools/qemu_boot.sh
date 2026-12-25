#!/usr/bin/env bash
# Boots a UART-console build of firmware/sentinel in QEMU and checks that the scanner's memory fits. QEMU has no
# radio: the boot stops in the radio's calibration, after the lines checked here. It says nothing about reception.
#   tools/qemu_boot.sh <build dir>      needs qemu-system-xtensa (Espressif's) in PATH, or QEMU=<path>
set -euo pipefail
build=$1
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
python3 - "$build" "$work/flash.bin" <<'PY'
import sys
build, out = sys.argv[1:]
flash = bytearray(b"\xff" * (4 << 20))
for offset, name in ((0, "bootloader/bootloader.bin"), (0x8000, "partition_table/partition-table.bin"),
                     (0x30000, "sentinel.bin")):
    data = open(f"{build}/{name}", "rb").read()
    flash[offset:offset + len(data)] = data
open(out, "wb").write(flash)
PY
timeout 30 "${QEMU:-qemu-system-xtensa}" -nographic -M esp32s3 -m 8M \
  -drive "file=$work/flash.bin,if=mtd,format=raw" \
  -global driver=esp32s3.gpio,property=strap_mode,value=0x08 \
  -global driver=ssi_psram,property=is_octal,value=true \
  -serial "file:$work/console.txt" -monitor none </dev/null || true # stopped by the timeout
grep -aE 'heap_init: At|^cell-sentinel|^ram:' "$work/console.txt" || true
for step in "decoder arena" "scan buffers" "SIB1 decoder"; do
  grep -aqF "ram: $step (0):" "$work/console.txt" || { echo "qemu_boot: '$step' did not fit or was not reached"; exit 1; }
done
echo "qemu_boot: the scanner's memory fits"
