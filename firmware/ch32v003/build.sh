#!/bin/sh
# Builds the USB bootloader and the bridge firmware for one board.
#   sh build.sh [testboard|pcb]        -> build/<board>/bootloader.{bin,hex}, build/<board>/dellpd_bridge.{bin,hex}
# Toolchain: PlatformIO's WCH RISC-V GCC (riscv-wch-elf, 12.2), no make/WSL needed.
# Override with TOOLCHAIN=/path/to/bin/riscv-wch-elf if it lives elsewhere.
set -e
BOARD=${1:-testboard}
case "$BOARD" in
  testboard) BDEF=-DBOARD_TESTBOARD ;;
  pcb)       BDEF=-DBOARD_PCB ;;
  *) echo "usage: sh build.sh [testboard|pcb]"; exit 1 ;;
esac

cd "$(dirname "$0")"
ROOT=$(pwd)
TC=${TOOLCHAIN:-"$USERPROFILE/.platformio/packages/toolchain-riscv/bin/riscv-wch-elf"}
[ -x "$TC-gcc" ] || [ -x "$TC-gcc.exe" ] || { echo "toolchain not found: $TC-gcc (install PlatformIO platform 'ch32v' or set TOOLCHAIN)"; exit 1; }
FUN=$ROOT/third_party/ch32v003fun
OUT=$ROOT/build/$BOARD
mkdir -p "$OUT"

CFLAGS="-g -Os -flto -ffunction-sections -fdata-sections -fmessage-length=0 -msmall-data-limit=8 \
  -march=rv32ec -mabi=ilp32e -DCH32V003=1 -static-libgcc -nostdlib -Wall $BDEF \
  -I$ROOT -I$FUN -I$ROOT/third_party/rv003usb -I$ROOT/third_party/tinyusb"

finish() {  # name
  "$TC-objcopy" -O binary "$OUT/$1.elf" "$OUT/$1.bin"
  "$TC-objcopy" -O ihex "$OUT/$1.elf" "$OUT/$1.hex"
  echo "$BOARD/$1.bin: $(wc -c < "$OUT/$1.bin") bytes"
}

echo "== bootloader ($BOARD)"
# The bootloader brings its own startup and has to fit into the 1920-byte boot area (the linker script checks it).
( cd bootloader && "$TC-gcc" $CFLAGS -I. -DUSE_TINY_BOOT \
    -T ch32v003fun-usb-bootloader.ld -Wl,--gc-sections -Wl,--print-memory-usage \
    -o "$OUT/bootloader.elf" bootloader.c ../third_party/rv003usb/rv003usb.S -lgcc )
finish bootloader

echo "== bridge ($BOARD)"
# .ramfunc: functions that run from RAM (copied like .data at start-up), see ow_wait_fall() in the bridge
"$TC-gcc" -E -P -x c -DTARGET_MCU_LD=0 "$FUN/ch32v003fun.ld" | sed 's/\*(\.data \.data\.\*)/*(.data .data.* .ramfunc)/' > "$OUT/ch32v003.ld"
grep -q '\.ramfunc' "$OUT/ch32v003.ld" || { echo "linker script patch failed"; exit 1; }
( cd bridge && "$TC-gcc" $CFLAGS -I. \
    -T "$OUT/ch32v003.ld" -Wl,--gc-sections -Wl,--print-memory-usage \
    -o "$OUT/dellpd_bridge.elf" "$FUN/ch32v003fun.c" dellpd_bridge.c \
    ../third_party/rv003usb/rv003usb.S ../third_party/rv003usb/rv003usb.c -lgcc )
finish dellpd_bridge
