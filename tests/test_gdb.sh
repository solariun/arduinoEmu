#!/bin/sh
# arduinoEmu - a real gdb against "edb --gdb" (spec §10.9): arm-none-eabi-gdb drives the Zero, the Due and the Blue Pill through
# the GDB remote protocol. Skipped (not failed) when no arm-none-eabi-gdb is found: on PATH, or the one arduino-cli
# installs with the arduino:samd / arduino:sam cores.
GDB=$(command -v arm-none-eabi-gdb 2>/dev/null)
[ -z "$GDB" ] && GDB=$(ls "$HOME"/Library/Arduino15/packages/arduino/tools/arm-none-eabi-gcc/*/bin/arm-none-eabi-gdb \
                         "$HOME"/.arduino15/packages/arduino/tools/arm-none-eabi-gcc/*/bin/arm-none-eabi-gdb 2>/dev/null | tail -1)
if [ -z "$GDB" ]; then echo "SKIP  gdb: no arm-none-eabi-gdb"; exit 0; fi
fail=0
LOG=$(mktemp -t edbgdb.XXXXXX)
run() {   # board elf expected-line gdb-commands...
    board=$1; elf=$2; want=$3; shift 3
    ./edb -q --gdb 127.0.0.1:0 --speed 0 --board "$board" "$elf" 2>"$LOG.srv" >/dev/null &
    pid=$!
    port=""
    for i in 1 2 3 4 5 6 7 8 9 10; do
        port=$(sed -n 's/.*waiting for gdb on 127.0.0.1:\([0-9]*\).*/\1/p' "$LOG.srv")
        [ -n "$port" ] && break
        sleep 0.2
    done
    "$GDB" -q -batch -nx -ex "target remote 127.0.0.1:$port" "$@" "$elf" >"$LOG" 2>&1
    kill $pid 2>/dev/null; wait $pid 2>/dev/null
    if grep -q "$want" "$LOG"; then echo "PASS  gdb $board: $want"; else echo "FAIL  gdb $board: $want"; cat "$LOG"; fail=1; fi
}
run zero examples/zero/zero.elf "a0 = {raw = 512, volts = 1.65161288, high = true}" -ex "break zero.ino:48" -ex continue -ex "info locals"
run zero examples/zero/zero.elf "#1  0x00002f5a in main ()" -ex "break zero.ino:48" -ex continue -ex bt
run zero examples/zero/zero.elf "New value = 200" -ex "break zero.ino:48" -ex continue -ex "watch last" -ex continue
run due examples/due/due.elf "#1  0x000801dc in loop ()" -ex load -ex "break analogRead" -ex continue -ex bt
run due examples/due/due.elf "Arduino Due (ATSAM3X8E)" -ex "monitor info board"
run bluepill examples/bluepill/bluepill.elf "a0 = {raw = 511, volts = 1.64838707, high = false}" -ex "break bluepill.ino:49" -ex continue -ex "info locals"
run bluepill examples/bluepill/bluepill.elf "in main ()" -ex "break bluepill.ino:49" -ex continue -ex bt
run bluepill examples/bluepill/bluepill.elf "Blue Pill (STM32F103C8)" -ex "monitor info board"
rm -f "$LOG" "$LOG.srv"
exit $fail
