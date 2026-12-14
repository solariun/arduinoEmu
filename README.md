<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="logos/arduinoemu-logo-on-dark.svg">
    <img alt="arduinoEmu" src="logos/arduinoemu-logo-on-light.svg" width="440">
  </picture>
</p>

A **microcontroller emulator and debugger for the terminal**: Arduino Nano (ATmega328P), Arduino Mega 2560
(ATmega2560), ATtiny2313 / 2313A, **Arduino Zero (ATSAMD21G18A, ARM Cortex-M0+)**, **Arduino Due
(ATSAM3X8E, ARM Cortex-M3)** and the **Blue Pill (STM32F103C8, ARM Cortex-M3)**. It runs the firmware you build with the Arduino tools (`.hex`, `.elf` or `.bin`) and shows the
board, the source line being executed, the **variables in scope** (locals, arguments, statics, globals), the
registers, memory, peripherals and a serial console. At the bottom is an **oscilloscope / logic analyzer** with
triggers, cursors, measurements, and an FFT and waterfall of any channel, digital pins included.

Strict C++11, no third-party libraries. The interface is built with [Graphicx](https://github.com/solariun/Graphicx)
widgets (a git submodule). The emulated boards are a **library** you can use from your own program (see
[Use the boards from your program](#use-the-boards-from-your-program)). The same debugger core also runs with no
screen as **`edb`**: gdb's commands on the command line, **VS Code** debugging for every board, and a **gdb
remote server** (see [Debug with edb, VS Code or gdb](#debug-with-edb-vs-code-or-gdb)).

![arduinoEmu running the demo sketch](docs/img/arduinoemu.png)

## Build

```bash
git clone --recursive https://github.com/solariun/arduinoEmu.git
cd arduinoemu
make            # fetches / updates the submodules first, then builds ./arduinoemu and ./edb
make lib        # only the library: build/lib/libarduinoemu.a (needs no Graphicx)
make edb        # only the headless debugger (needs no Graphicx)
make vscode     # the VS Code extension for edb, into ~/.vscode/extensions
make test       # the self-tests (ARM core, malformed files, edb and its servers, a real gdb if found,
                # emulator, scope maths, the UI offscreen, the library)
```

- Every `make` first runs `git submodule update --init --recursive`. Use `make UPDATE=0` to leave the submodules alone,
  for example offline or while you work inside `external/Graphicx`.
- `GRAPHICX=path` builds against another Graphicx checkout.
- Sanitizers: `make clean && CXXFLAGS="-O1 -g -fsanitize=address,undefined" make test`. Clean first, because a build
  that mixes instrumented and plain objects gives false reports.

macOS and Linux. Use a terminal of at least 110×34; 180×50 or larger looks best.

## Run

```bash
./arduinoemu examples/demo/demo.elf              # Nano: the demo sketch
./arduinoemu examples/mega/mega.elf              # Mega 2560: picked from the .elf by itself
./arduinoemu examples/attiny2313/tiny.elf        # ATtiny2313: also picked from the .elf
./arduinoemu examples/zero/zero.elf              # Arduino Zero (ARM): picked from the .elf
./arduinoemu examples/due/due.bin                # Arduino Due: a .bin takes its board from due.elf beside it
./arduinoemu examples/bluepill/bluepill.elf      # Blue Pill (STM32F103C8): picked from the .elf (load at 0x08000000)
./arduinoemu --mcu mega firmware.hex             # a .hex with no .elf beside it: say which board
./arduinoemu --freq 20M firm.elf                 # a clock other than 16 MHz (the firmware's F_CPU)
./arduinoemu -b loop sketch.ino.elf              # stop when loop() is reached
./arduinoemu -b main.ino:42 -b 0x1a4 firm.elf    # breakpoints by file:line or byte address
./arduinoemu -w fade -w presses:u32 demo.elf     # watch variables from the start
./arduinoemu --serial firm.hex                   # no UI: real time, serial ↔ stdin/stdout, Ctrl-C stops
./arduinoemu -c --speed 0 -H 5 firm.hex          # the same as fast as possible, stop after 5 simulated s
./arduinoemu -H 2 -i "ping" firm.hex             # headless: 2 s simulated, serial → stdout (good for CI)
```

`./arduinoemu -h` lists every option.

## Boards

| Board | Chip | Select it with | Emulated |
|---|---|---|---|
| Arduino Nano (default) | ATmega328P | `--mcu nano` | 32 KB flash, 2 KB SRAM, 1 KB EEPROM; ports B C D; Timer0/1/2; USART0; ADC0..7; INT0/1, PCINT0..2; watchdog; SPI/TWI stubs |
| Arduino Mega 2560 | ATmega2560 | `--mcu mega`, an avr6 `.elf` | 256 KB flash (3-byte return addresses, `EIJMP`/`EICALL`, `ELPM` with `RAMPZ`), 8 KB SRAM, 4 KB EEPROM; ports A..L (D0..D53, A0..A15); Timer0..5; USART0; ADC0..15; INT0..7, PCINT0..2 |
| ATtiny2313 / 2313A | ATtiny2313 | `--mcu attiny2313`, an avr25 `.elf` | 2 KB flash, 128 B SRAM, 128 B EEPROM; ports A B D; Timer0/1; USART; INT0/1, PCINT (port B); watchdog |
| Arduino Zero | ATSAMD21G18A, Cortex-M0+, 48 MHz | `--mcu zero` (`samd21`), an ARM `.elf` | 256 KB flash (sketch after the 8 KB bootloader), 32 KB SRAM; every ARMv6-M instruction; NVIC, SysTick; PORT A/B; `Serial` = SERCOM5, `Serial1` = SERCOM0 on D0/D1; TCC0..2 and TC3..5 PWM (732 Hz); 12-bit ADC read as 10-bit, 0..3.3 V; DAC; EIC interrupts |
| Arduino Due | ATSAM3X8E, Cortex-M3, 84 MHz | `--mcu due` (`sam3x8e`), an ARM `.elf` loaded at 0x80000 | 512 KB flash, 96 KB SRAM; ARMv7-M Thumb-2 (divide, bitfields, IT, LDREX/STREX); NVIC with BASEPRI/FAULTMASK, SysTick; PIO A..D; `Serial` = UART on D0/D1, `Serial1..3` = USART0/1/3; PWM controller (1 kHz) and TC PWM; 12-bit ADC, 0..3.3 V; DACC; PIO interrupts |
| Blue Pill | STM32F103C8, Cortex-M3, 72 MHz | `--mcu bluepill` (`stm32f103c8`), an ARM `.elf` loaded at 0x08000000 | 64 KB flash, 20 KB SRAM; the Due's ARMv7-M core plus bit-band and the DWT cycle counter; RCC (bus clocks from its prescalers), GPIO A..C (`CRL`/`CRH` modes), AFIO remaps, EXTI; `Serial` = USART1 on PA9/PA10, USART2/3; TIM1..4 PWM (1 kHz from the core) and interrupts; ADC1/2, 12-bit, 0..3.3 V; firmware from the official STM32duino core |

The **Board** menu switches the board while the program runs. It builds a new machine and reloads the firmware on it.
When the firmware was built for another board, a notice says which one.

![Arduino Mega 2560](docs/img/mega.png)

Not emulated on the Mega: USART1..3, the C channels of Timers 1, 3, 4 and 5 (D44 does not show PWM), and real SPI/TWI
devices. The ATtiny2313A runs on the ATtiny2313 model; its extra pin-change vectors (ports A and D) are not emulated.

### Arduino Zero, Arduino Due and Blue Pill

![Arduino Zero stopped at a breakpoint](docs/img/zero.png)

![Arduino Due stopped at the same line](docs/img/due.png)

![Blue Pill stopped at the same line: the two 20-pin rows as printed on the board, PA8 PWM, the PC13 LED](docs/img/bluepill.png)

The same debugger as on the AVR boards: board picture, source line, breakpoints, Locals / Watches / Globals, memory
map, scope with FFT, disassembly (Thumb / Thumb-2) and the Cortex-M registers (r0..r15, xPSR, the active stack,
BASEPRI / FAULTMASK on the Due, PRIMASK in the flags line). Analog values are 0..3.3 V.

Not emulated on the ARM boards: `SerialUSB` (the native USB port; use `Serial`), SPI / I2C devices (the registers
take traffic, reads give 0xFF), DMA, RTC / RTT alarms, CAN, flash writes from the firmware, and cycle-exact timing
(each instruction costs its documented base cycles, with no flash wait states; millis, PWM and baud rates come from
the peripheral counters, so they are exact for the simulated clock). An instruction the core does not have stops the
run with `HardFault: undefined instruction at 0x…` instead of entering the firmware's HardFault loop. On the Due and
the Blue Pill, a pin that nothing drives keeps its last level, as a real floating pin does for a while.

**Blue Pill notes.** Pins are shown by their port names (PA0..PA15, PB0..PB15, PC13..PC15); the Arduino pin numbers
are the STM32duino variant's (`PA8` is 12, `PC13` is 17, `A0` = PA0 is 20; spec §11.1). Build with the core's debug
symbols menu, `--fqbn STMicroelectronics:stm32:GenF1:pnum=BLUEPILL_F103C8,dbg=enable_sym`: STM32duino adds `-g` only
from it, and without it there are no source lines or variables. STM32duino's `analogRead` reads 511 at half scale
(the Arduino cores read 512): that is the core's 12-to-10-bit mapping, not the emulator. Not emulated beyond the list
above: USB (no `SerialUSB`), the backup domain beyond keeping writes, IWDG / WWDG resets.

### ATtiny2313 pinout

ATtiny2313 support and `--freq` were contributed by **Alissa Fujimoto** (branch `feat/attiny2313`).

The board becomes the 20-pin DIP. The PINS panel and the scope name the pins D0..D17:

```
                  ┌───────┬─┬───────┐
 PA2 (RESET) D17 ─┤ 1     └─┘    20 ├─ VCC
 PD0 (RXD)   D0  ─┤ 2            19 ├─ D14 PB7 (SCK)
 PD1 (TXD)   D1  ─┤ 3            18 ├─ D13 PB6 (MISO)
 PA1 (XTAL2) D16 ─┤ 4            17 ├─ D12 PB5 (MOSI)
 PA0 (XTAL1) D15 ─┤ 5   ATtiny   16 ├─ D11 PB4 (OC1B)
 PD2 (INT0)  D2  ─┤ 6    2313    15 ├─ D10 PB3 (OC1A)
 PD3 (INT1)  D3  ─┤ 7            14 ├─ D9  PB2 (OC0A)
 PD4 (T0)    D4  ─┤ 8            13 ├─ D8  PB1 (AIN1)
 PD5 (OC0B)  D5  ─┤ 9            12 ├─ D7  PB0 (AIN0)
 GND             ─┤ 10           11 ├─ D6  PD6 (ICP)
                  └─────────────────┘
```

Emulated: GPIO and pull-ups on every pin, the USART on PD0/PD1, INT0/INT1 on PD2/PD3, PWM on OC0A, OC0B, OC1A and
OC1B, and pin-change interrupts on PB0..PB7. RESET, XTAL, T0, ICP, AIN and USI are not emulated, so those pins are
plain GPIO. PA2 is the reset pin unless the RSTDISBL fuse is set; arduinoEmu treats it as GPIO.

![ATtiny2313 running examples/attiny2313](docs/img/attiny2313.png)

### The clock

The clock is 16 MHz unless `--freq` says otherwise (`--freq 20M`, `8M`, `16000000`). Pass the firmware's `F_CPU`:
a 20 MHz build run at 16 MHz has its delays, timers and baud rate 20 % slow (9600 baud shows as 7692).

## The screen

- **Left:** CPU state (PC, SP, SREG, cycles, time, rate), the 32 registers and X/Y/Z, and the disassembly from the PC.
- **Centre:**
  - the board picture, with live pin levels, PWM duty and ADC voltages;
  - the **SOURCE** panel with the line of your code being run;
  - **VARIABLES**, with three tabs: Locals, Watches and Globals;
  - the **SERIAL** console with an input line.
- **Right:** the pins table, memory (an SRAM map, ROM and EEPROM use) and the peripherals (timers, UART, ADC,
  watchdog, interrupts).
- **Bottom:** the scope.

### Variables: Locals, Watches, Globals

![The Locals view stopped in loop() on the Mega](docs/img/locals.png)

**Locals** works like the variables view of a desktop debugger. It reads the `.elf`'s DWARF information and shows
what is in scope at the PC:

- **One group per function.** It starts with the innermost function. Functions the compiler inlined have their own
  group, marked with the line they were inlined at. Lexical blocks are merged into their function.
- **Arguments, then locals.** Each shows its value, type and where it lives (`@r24` for a register, `@21F6` for a stack
  or SRAM address). A variable that is not live at the PC shows why, for example `<optimized out>` or `<not live here>`.
- **The statics of those functions, then the sketch's globals.** The Arduino core's globals are in a separate group,
  closed by default.
- **Structs, classes, unions and arrays expand** (→ or a click on ▸) to their members and elements. Pointers show the
  address and the value they point to (a `char*` shows its string). Enums show their names; bit fields work.
- **Changed values** are highlighted for a second.
- **Enter** on a global or static adds it to the watches.

It understands DWARF 2 to 5, including the mix avr-gcc emits with `-flto`: location lists, frame bases, register
pairs and pieces. Locals need an `.elf` built with `-g`, which is what the Arduino tools build.

**Watches** are variables you choose (`w`, or `-w` on the command line): `name[:type]` or `0xADDR[:type|bytes]`, with
types u8 i8 u16 i16 u32 i32 float hex str. A short name such as `fade` finds `loop()::fade`. Every write to a watched
variable is logged, so a numeric watch can be a scope channel with its FFT, statistics and triggers (Enter toggles
that). `e` edits the value in RAM, `y` changes the type, Delete removes it.

**Globals** lists every SRAM symbol in the `.elf` with its value; Enter watches one.

### The scope

![The scope expanded, with the FFT and waterfall of a PWM pin](docs/img/scope.png)

The lanes are the active pins (outputs, PWM, UART, pins that changed), the ADC inputs being converted, and the watched
variables you put on the scope. `g` shows every channel. Select a channel with ↑↓ or a click; the panel on the right
then shows:

- **Measurements:** level, frequency, period, duty, crest (high time) with its spread, low time, edges and the last
  edge. A PWM pin also shows its timer, mode, prescaler and OCR/TOP, and the frequency those settings should give. An
  analog channel or variable shows min/max/mean/RMS/peak-to-peak; TX/RX show the baud rate and byte counts.
- **FFT** of the visible window, digital channels included: Hann window, dB, with the peak frequency.
- **Waterfall:** the FFT over time.

Controls (the buttons above the lanes do the same):

| Key | |
|---|---|
| `x` | expand the scope to the whole screen and back |
| `[` `]` | time/div, 1 µs to 2 s |
| `t` | trigger edge: off, rising, falling, both. It acts on the selected channel; for an analog channel or variable it is a level crossing |
| `m` | trigger mode: auto, normal, single |
| `o` | arm a single capture |
| `p` | trigger position: 10, 50 or 90 % |
| `h` | stop / run the display |
| `u` | cursors A and B (← → move A, Shift+← → move B); the panel shows Δt and 1/Δt |
| `z` | FFT and waterfall on/off |
| PgUp PgDn | pan back through history; Home returns to live |
| wheel | time/div |

## Keys

`?` or F1 shows them all, and every action is also in the menus.

| Key | Action |
|---|---|
| Space | run / pause |
| `s` / `n` | tap: one instruction. Hold: run slowly (0.0001× by default, `--hold-speed`) until released; a breakpoint still stops it |
| `r` | restart (hard reset; flash and EEPROM kept) |
| `b` | toggle a breakpoint: `function`, `file:line`, `line` or `0xADDR`; empty clears all |
| `+` / `-` | simulation speed, from 0.001× to 10× or max |
| `l` / F5 | reload the firmware from disk; `f` opens another |
| `v` / `a` | source panel on/off / also show Arduino's own code |
| `i` / `c` | type to the serial port / clear the console |
| `w` `e` `y` Delete | watch, edit, retype, remove a variable |
| ↑ ↓ ← → Enter | PINS: select a pin, drive it LOW/HIGH or change an ADC voltage, cycle float/HIGH/LOW |
| `G` | GDB server on / off (Run menu): gdb connects with `target remote :3333` |
| `q` | quit |

The serial port is also a pseudo-terminal; its path, such as `/dev/ttys004`, is in the SERIAL title, so
`screen /dev/ttys004 115200` works.

## Memory

The MEMORY panel shows a block map of the SRAM, coloured by `.data`, `.bss`, heap, stack, the stack's peak, or free.
Under it are totals, stack and heap sizes, ROM use against the space a sketch may use (the bootloader is reserved),
and EEPROM use. The regions come from the `.elf`; with only a `.hex`, the map shows the bytes written so far.

On the ATmega328P, `--ram 8K` and `--flash 64K` (or `128K`) give it more memory for tests.

## Getting firmware

arduinoEmu does not need a compiler: build with the Arduino tools.

- **Arduino IDE:** choose the board, then *Sketch → Export Compiled Binary*; load the `.elf` or `.hex` from `build/`.
- **arduino-cli:** `arduino-cli compile --fqbn arduino:avr:nano --output-dir out sketch/` (or
  `arduino:avr:mega:cpu=atmega2560`, `arduino:samd:arduino_zero_native`, `arduino:sam:arduino_due_x`,
  `STMicroelectronics:stm32:GenF1:pnum=BLUEPILL_F103C8,dbg=enable_sym`), then `./arduinoemu out/sketch.ino.elf`.
  The Zero and Due cores are `arduino-cli core install arduino:samd arduino:sam` (about 215 MB with their ARM
  compiler); the Blue Pill's is STM32duino, `STMicroelectronics:stm32` from
  `https://github.com/stm32duino/BoardManagerFiles/raw/main/package_stmicroelectronics_index.json` (about 363 MB
  to download with its compiler; atomicx2's `config.sh` installs all of them).

Load the `.elf` when you can: it gives the source view, the Locals, the memory map and the variable names. A `.hex`
with its `.elf` beside it works too.

| Example | |
|---|---|
| `examples/demo` | Nano sketch: blink, PWM fade on every PWM pin, ADC, an INT0 button counter, an EEPROM boot counter, serial echo |
| `examples/mega` | Mega sketch: Timer3..5 PWM, ADC8+, INT4 on D2 and INT0 on D21, a running light on port A, tables past 64 KB read with `ELPM`, struct locals |
| `examples/attiny2313` | ATtiny2313 program in C: UART greeting and ticks, port patterns |
| `examples/blink` | blink plus serial output |
| `examples/zero`, `examples/due`, `examples/bluepill` | the same sketch for the Zero, the Due and the Blue Pill: serial println and echo, millis, analogRead, PWM on D9 (Blue Pill PA8), blink, a D2 (PB12) interrupt counter, a struct local |
| `examples/api` | a C++ program that runs several boards with the library (below) |
| `examples/asmtest` | a self-test in AVR assembly (prebuilt `.hex`) |

`make examples` rebuilds the sketches with arduino-cli. On Apple Silicon, `tools/build-avr-toolchain.sh` builds a
native avr-gcc (binutils 2.43, gcc 14.2, avr-libc 2.2.1) into `~/.local/avr`, which `make examples` then uses.

## Use the boards from your program

Every board is a `arduinoemu::Machine`. Your program asks for one, loads firmware into it, runs it for as long as it
likes, and reads or drives what a test bench would: serial bytes, pin levels and their history, analog inputs, memory.
There are no global variables, so any number of boards can run side by side (two boards wired by their serial ports,
say).

```mermaid
flowchart LR
  P["your program"] -->|"create_machine(BOARD_ZERO)"| M["Machine"]
  M -->|"load(.elf/.hex/.bin)"| M
  P -->|"run_until(cycles)"| M
  P -->|"rxq.push_back(byte), ext[pin] = 0/1, adcv[ch]"| M
  M -->|"txout, level(pin), pcount / measure(), peek(addr)"| P
```

```cpp
#include "arduinoemu/machine.h"

int main() {
    std::unique_ptr<arduinoemu::Machine> m = arduinoemu::create_machine(arduinoemu::BOARD_DUE);
    std::string err;
    int size;
    if (!m->load("examples/due/due.elf", err, size)) return 1;
    m->reset(true);
    m->rxq.push_back('x');                         // a byte arrives on Serial
    m->run_until((uint64_t)(0.5 * m->f_cpu));      // half a simulated second
    printf("%s", m->txout.c_str());                // what the sketch printed
    printf("D13 is %d, toggled %llu times\n", m->level(13), (unsigned long long)m->pcount[13]);
}
```

Build it with `make lib`, then `c++ -std=c++11 -Iinclude my.cpp build/lib/libarduinoemu.a`.
`examples/api/two_boards.cpp` runs a Nano, a Zero and a Due in one process (`make bin/api_example`).
`include/arduinoemu/machine.h` lists the whole interface; `include/arduinoemu/arm_cpu.h` is the Cortex-M core alone, for
a chip of your own (implement `arm::Bus`).

## Debug with edb, VS Code or gdb

`edb` is arduinoEmu's debugger without the screen. The TUI and edb use the same debugger core (the library's
`Session`), so a fix there reaches both. There are four ways to use it:

```mermaid
flowchart LR
  subgraph lib["libarduinoemu"]
    S["Session<br/>breakpoints, step, backtrace,<br/>variables, watchpoints, board I/O"]
  end
  S --> T["arduinoemu<br/>the TUI"]
  S --> C["edb<br/>gdb's commands, in a terminal"]
  S --> D["edb --dap"]
  S --> G["GDB server<br/>edb --gdb 3333<br/>arduinoemu --gdb 3333 (or key G)"]
  D --> V["VS Code<br/>(extension 'edb', no gdb needed)"]
  G --> GDB["arm-none-eabi-gdb / avr-gdb / lldb<br/>VS Code C/C++ (cppdbg), CodeLLDB, CLion, Eclipse"]
```

| I want to... | Use | Section |
|---|---|---|
| debug in a terminal, or in a script / CI | `./edb fw.elf` | [1. The command line](#1-the-command-line) |
| connect gdb or an IDE that speaks gdb | `./edb --gdb 3333 fw.elf` or the TUI's `G` | [2. The GDB server](#2-the-gdb-server) |
| debug in VS Code, any board, no gdb installed | the `edb` extension | [3a. VS Code with edb](#3a-vs-code-with-the-edb-extension-recommended) |
| debug in VS Code with my own gdb | C/C++ extension + `edb --gdb` | [3b. VS Code with gdb](#3b-vs-code-with-gdb-cppdbg) |
| debug with lldb (Zero, Due, Blue Pill) | `lldb` + `edb --gdb`, or CodeLLDB in VS Code | [2. The GDB server](#2-the-gdb-server), [3c. VS Code with lldb](#3c-vs-code-with-lldb-codelldb) |

### 0. Quick start

```bash
make                                        # builds ./arduinoemu and ./edb
./edb examples/zero/zero.elf                # a terminal debugger: type "help"
make vscode                                 # once: installs the VS Code extension, then restart VS Code
code examples                               # Run and Debug (Cmd/Ctrl+Shift+D) → "edb: Zero (zero)" → F5
```

**Build your own sketch with debug information.** edb needs the `.elf` to show source lines and variables. A
`.hex` or `.bin` alone also runs, but only with addresses and registers. `--optimize-for-debug` (`-Og`) keeps
variables readable; without it, many are `<optimized out>`.

```bash
arduino-cli compile --fqbn arduino:avr:nano                 --optimize-for-debug --output-dir build my_sketch
arduino-cli compile --fqbn arduino:avr:mega                 --optimize-for-debug --output-dir build my_sketch
arduino-cli compile --fqbn arduino:samd:arduino_zero_native --optimize-for-debug --output-dir build my_sketch
arduino-cli compile --fqbn arduino:sam:arduino_due_x        --optimize-for-debug --output-dir build my_sketch
arduino-cli compile --fqbn STMicroelectronics:stm32:GenF1:pnum=BLUEPILL_F103C8,dbg=enable_sym --optimize-for-debug --output-dir build my_sketch
avr-gcc -mmcu=attiny2313 -g -Og -o build/main.elf main.c    # ATtiny2313: plain avr-gcc (Arduino's is fine)
# → build/my_sketch.ino.elf
```

| Board | `--board` | Picked from the `.elf` by itself |
|---|---|---|
| Arduino Nano (ATmega328P) | `nano` | yes (the default for a `.hex` with no `.elf`) |
| Arduino Mega 2560 | `mega` | yes |
| ATtiny2313 / 2313A | `attiny2313` | yes |
| Arduino Zero (SAMD21, Cortex-M0+) | `zero` | yes |
| Arduino Due (SAM3X8E, Cortex-M3) | `due` | yes |
| Blue Pill (STM32F103C8, Cortex-M3) | `bluepill` | yes (`dbg=enable_sym` in the FQBN, or STM32duino leaves out `-g`) |

### 1. The command line

edb uses gdb's commands and abbreviations (`b`, `c`, `n`, `s`, `p`, `bt`, ...), so gdb users need nothing new.
`help` lists them; `help CMD` explains one. Enter on an empty line repeats the last command; Ctrl-C pauses a
running board.

```text
$ ./edb examples/zero/zero.elf
Reading symbols from examples/zero/zero.elf, 256 symbols, 2944 lines
(edb) break zero.ino:48
Breakpoint 1 at 0x000021C0: file zero.ino, line 48.
(edb) run
Starting program: examples/zero/zero.elf
ready
t=100 a0=
Breakpoint 1, loop () at zero.ino:48
48	    Serial.print(a0.raw);
(edb) p a0
$1 = {raw=512, volts=1.65161, high=true}
(edb) bt
#0  loop () at zero.ino:48
#1  0x00002f5a in main () at main.cpp:53
(edb) adc 0 1023
A0 = 1023 (3.300 V)
(edb) next
49	    Serial.print(" v=");
(edb) info locals
a0 = {raw=512, volts=1.65161, high=true}
now = 100
```

The firmware's serial output (`ready`, `t=100 a0=` above) is printed as it runs.

| Group | Commands |
|---|---|
| run | `run`, `start`, `continue [N]`, `step` / `next` / `stepi` / `nexti [N]`, `finish`, `until LOC`, `advance LOC`, `kill`, Ctrl-C |
| breakpoints | `break LOC [if COND]`, `tbreak`, `delete`, `disable`, `enable`, `condition N COND`, `ignore N COUNT`, `watch VAR`, `info breakpoints` |
| stack | `backtrace`, `frame N`, `up`, `down`, `info frame` |
| data | `print[/x] EXPR`, `print X = V`, `set var X = V`, `display`, `ptype`, `whatis`, `info locals` / `args` / `registers`, `x/NFU ADDR`, `list`, `disassemble` |
| the board | `pin D2 0`, `pin D2 1`, `pin D2 float`, `adc A0 512`, `serial "text\n"`, `info pins` / `peripherals` / `memory` / `serial` / `board`, `board due` |

`LOC` is `function`, `file:line`, `line` or `*0xADDR`, as in gdb.

| Option | What it does |
|---|---|
| `--board B` (`--mcu B`) | the board, when the file doesn't say (a `.hex`, a `.bin`) |
| `-ex CMD` (repeatable), `-x FILE` | run commands at start, in order |
| `-batch` | run the `-ex` / `-x` commands, then exit (scripts, CI) |
| `--max-time S` | give up on a `run` / `continue` after S seconds of real time (a breakpoint that is never reached) |
| `--speed X` | × real time while running (`0` = as fast as possible) |
| `-q` | no banner |
| `--dap` | speak the Debug Adapter Protocol on stdin/stdout (VS Code starts edb this way) |
| `--gdb [HOST:]PORT` | be a GDB server ([section 2](#2-the-gdb-server)) |
| `-h` | every option |

**In a script or CI** (the exit code is 0 when the commands ran):

```bash
./edb -batch -q --max-time 5 -ex "break loop" -ex run -ex bt -ex "p a0" examples/zero/zero.elf
```

### 2. The GDB server

edb and the TUI both speak the **GDB remote serial protocol** over TCP, the same protocol as OpenOCD and J-Link.
So any gdb, and any IDE built on gdb, can connect to the emulated board as if it were a real board on a probe.

```mermaid
sequenceDiagram
  participant G as gdb (or an IDE)
  participant E as edb --gdb / arduinoemu --gdb
  participant B as emulated board
  G->>E: target remote host:3333
  E-->>G: stopped (the board waits at reset)
  G->>E: break loop, continue
  E->>B: run
  B-->>E: breakpoint hit
  E-->>G: stopped at loop()
  G->>E: print a0, next, monitor adc 0 900
```

**Start the server** (one of these):

| From | Command | Notes |
|---|---|---|
| edb (no screen) | `./edb --gdb 3333 fw.elf` | prints `waiting for gdb on 127.0.0.1:3333` |
| the TUI, at start | `./arduinoemu --gdb 3333 fw.elf` | the board starts paused, waiting for gdb |
| the TUI, while it runs | `G`, or Run > GDB server... | type the address (default `127.0.0.1:3333`); `G` again stops it; the menu shows ✓ while it is on |

In the TUI the screen follows what gdb does: the source line, the variables and the pins update when gdb stops
the board.

**Connect gdb** (same machine):

```bash
arm-none-eabi-gdb examples/zero/zero.elf -ex "target remote :3333"     # Zero, Due, Blue Pill
avr-gdb           examples/demo/demo.elf -ex "target remote :3333"     # Nano, Mega, ATtiny2313
```

| gdb | Where to get it |
|---|---|
| `arm-none-eabi-gdb` | comes with the Arduino SAMD / SAM cores: `~/Library/Arduino15/packages/arduino/tools/arm-none-eabi-gcc/*/bin/` (Linux: `~/.arduino15/...`), and with STM32duino: `.../packages/STMicroelectronics/tools/xpack-arm-none-eabi-gcc/*/bin/` (gdb 15); either works for every ARM board |
| `avr-gdb` | not part of Arduino: Homebrew `brew tap osx-cross/avr && brew install avr-gdb`, Debian/Ubuntu `apt install gdb-avr` |

Then use gdb's own commands: `break`, `continue`, `next`, `step`, `finish`, `bt`, `print`, `watch`,
`info registers`, `x`, `load` (writes the sections into the emulated flash), `kill`, `detach`. **`monitor`**
runs any edb command on the board: `monitor pin D2 0`, `monitor adc 0 900`, `monitor info memory`,
`monitor info pins`.

**Or connect lldb** (Zero, Due and Blue Pill; lldb has no AVR support). It speaks the same protocol through `gdb-remote`:

```bash
lldb examples/zero/zero.elf -o "gdb-remote 3333"
```

```text
(lldb) b zero.ino:48
(lldb) c
* thread #1, stop reason = breakpoint 1.1
    frame #0: 0x000021c0 zero.elf`::loop() at zero.ino:48
(lldb) bt
(lldb) frame variable
(lldb) process plugin packet monitor info board          # lldb's way to send an edb command ("monitor")
```

lldb comes with Xcode's command line tools on macOS (`xcode-select --install`) and with LLVM elsewhere. It reads
plain variables, but some of gcc's DWARF (a struct held in registers, say) shows "Unhandled opcode"; gdb and edb
read those. If lldb shows no source, the `.elf` keeps the path it was built at:
`settings set target.source-map /old/path /new/path`.

**Check that it works:**

```text
(gdb) target remote :3333
Remote debugging using :3333
Reset_Handler () at .../cortex_handlers.c:141
(gdb) monitor info board
Arduino Zero (ATSAMD21G18A), 48 MHz, flash 262144 B, SRAM 32768 B, 27 pins
```

If `monitor info board` names your board, gdb is talking to edb.

**From another machine.** The server listens on **127.0.0.1 only** (this machine) by default. To accept gdb
from the network, give the address to listen on:

```bash
./edb --gdb 0.0.0.0:3333 fw.elf                      # all interfaces; or one address: --gdb 192.168.1.50:3333
arm-none-eabi-gdb fw.elf -ex "target remote 192.168.1.50:3333"     # on the other machine
```

In the TUI, type `0.0.0.0:3333` in the `G` dialog. An SSH tunnel keeps the server on 127.0.0.1 and needs no
open port: `ssh -L 3333:127.0.0.1:3333 user@emu-host`, then `target remote :3333` on your side.

**Security.** The GDB protocol has no password. Whoever connects controls the emulated board: memory, registers,
flash and run state. They cannot reach the host: `monitor` refuses the edb commands that read files on the host
(`file`, `source`, `directory`) or that change the board (`board`). A connection that doesn't start like gdb (a
web page posting to the port, say) is closed. On any address other than 127.x, edb prints a warning and the TUI
says "open to the network, no authentication". So open the port only on a network you trust; otherwise use the
SSH tunnel.

One gdb at a time: a second connection is closed while the first is connected. When gdb detaches, the board
runs on, and the server waits for the next connection.

### 3a. VS Code with the edb extension (recommended)

Every board, nothing else to install: VS Code starts `edb --dap` itself.

**Install** (once, and again if you move the repository):

```bash
make vscode          # writes ~/.vscode/extensions/arduinoemu.edb-1.0.0 with the path of ./edb in it
                     # then restart VS Code; VSCODE_EXT=dir installs elsewhere
```

`code --list-extensions` then shows `arduinoemu.edb`.

**Try the examples:** `code examples`, then Run and Debug (Cmd/Ctrl+Shift+D). Pick a configuration from
`examples/.vscode/launch.json` and press F5:

| Configuration | Board | Firmware | Stops at |
|---|---|---|---|
| edb: Nano (demo) | nano | `demo/demo.elf` | `setup` |
| edb: Mega 2560 (mega) | mega | `mega/mega.elf` | `setup` |
| edb: ATtiny2313 (attiny2313) | attiny2313 | `attiny2313/tiny.elf` | `main` |
| edb: Zero (zero) | zero | `zero/zero.elf` | `setup` |
| edb: Due (due) | due | `due/due.elf` | `setup` |
| edb: Blue Pill (bluepill) | bluepill | `bluepill/bluepill.elf` | `setup` |
| edb: Blink, stop at reset, 1/10 speed | from the .elf | `blink/blink.elf` | the reset vector |

**Your own sketch:** in your sketch folder, create `.vscode/launch.json` (Run and Debug > "create a launch.json
file" > edb, or Add Configuration... > "edb: Arduino Zero" and the other snippets):

```jsonc
{
  "version": "0.2.0",
  "configurations": [
    {
      "type": "edb",
      "request": "launch",
      "name": "edb: my sketch (Nano)",
      "program": "${workspaceFolder}/build/my_sketch.ino.elf",
      "board": "nano",
      "runToEntryPoint": "setup"
    },
    { "type": "edb", "request": "launch", "name": "edb: my sketch (Mega)",       "program": "${workspaceFolder}/build/my_sketch.ino.elf", "board": "mega",       "runToEntryPoint": "setup" },
    { "type": "edb", "request": "launch", "name": "edb: my program (ATtiny2313)", "program": "${workspaceFolder}/build/main.elf",          "board": "attiny2313", "runToEntryPoint": "main" },
    { "type": "edb", "request": "launch", "name": "edb: my sketch (Zero)",       "program": "${workspaceFolder}/build/my_sketch.ino.elf", "board": "zero",       "runToEntryPoint": "setup" },
    { "type": "edb", "request": "launch", "name": "edb: my sketch (Due)",        "program": "${workspaceFolder}/build/my_sketch.ino.elf", "board": "due",        "runToEntryPoint": "setup" }
  ]
}
```

| Setting | Meaning | Default |
|---|---|---|
| `program` | the firmware: `.elf` (source and variables), `.hex` or `.bin` | (required) |
| `board` | `nano`, `mega`, `attiny2313`, `zero`, `due` | from the `.elf` |
| `runToEntryPoint` | run to this function and stop (`setup`, `loop`, `main`) | none |
| `stopOnEntry` | stop at the reset vector | `false` |
| `speed` | × real time; `0` = as fast as possible | `1` |
| `sourceDirs` | more folders to look for sources in (the Arduino core, libraries) | none |

**What you get in VS Code:**

| VS Code | edb |
|---|---|
| breakpoints in the `.ino` / `.c` / `.cpp` (conditions, hit counts), function breakpoints, instruction breakpoints in the Disassembly view | `break` |
| Continue, Step Over / Into / Out, Pause, Restart, Stop (with "instruction" granularity in the Disassembly view) | `continue`, `next`, `step`, `finish`, Ctrl-C |
| Variables: one group per function in the stack, statics, globals, the core's globals, **Registers**, **Pins**. Double-click a variable or a register to change it; drive pins from the Debug Console (`pin D2 0`) | `info locals`, `set var` |
| Watch, hover, Call Stack, the memory viewer | `print`, `bt`, `x` |
| data breakpoints: right-click a variable > Break on Value Change | `watch` |
| **Debug Console**: an expression (`a0.raw * 2`) or an edb command (`pin D2 0`, `adc 0 900`, `info memory`); prefix `-exec ` or `` ` `` to force a command | the command line |
| the firmware's serial output, in the Debug Console | |

### 3b. VS Code with gdb (cppdbg)

This is for people who want their own gdb, or a gdb-based IDE setup. It needs the Microsoft C/C++ extension
(`ms-vscode.cpptools`) and the board's gdb (see the table in [section 2](#2-the-gdb-server)). cppdbg starts
`edb --gdb 3333` itself (`debugServerPath`), waits for its "waiting for gdb on" line, connects gdb to it, and stops
edb when the debug session ends. No task is needed.

```mermaid
flowchart LR
  F5["F5"] --> C["cppdbg starts<br/>edb --gdb 3333 --board B fw.elf"]
  C -->|"stderr: 'waiting for gdb on'"| G["cppdbg starts gdb"]
  G -->|"target remote localhost:3333"| C
  X["Stop"] -->|"cppdbg ends edb"| C
```

`examples/.vscode/` has these ready for every board: "gdb: Zero", "gdb: Due", "gdb: Blue Pill" (arm-none-eabi-gdb) and
"gdb: Nano", "gdb: Mega 2560", "gdb: ATtiny2313" (avr-gdb). For your own sketch, `.vscode/launch.json` (change
`--board` and the file per board):

```jsonc
{
  "version": "0.2.0",
  "configurations": [
    {
      "name": "gdb: my sketch (Zero)",
      "type": "cppdbg",
      "request": "launch",
      "program": "${workspaceFolder}/build/my_sketch.ino.elf",
      "cwd": "${workspaceFolder}",
      "MIMode": "gdb",
      "miDebuggerPath": "arm-none-eabi-gdb",
      "miDebuggerServerAddress": "localhost:3333",
      "debugServerPath": "/path/to/arduinoEmu/edb",
      "debugServerArgs": "--gdb 3333 --board zero \"${workspaceFolder}/build/my_sketch.ino.elf\"",
      "serverStarted": "waiting for gdb on",
      "filterStderr": true,
      "stopAtConnect": true,
      "setupCommands": [{ "text": "directory ${workspaceFolder}" }]
    }
  ]
}
```

| Board | `--board` | `miDebuggerPath` |
|---|---|---|
| Nano | `nano` | `avr-gdb` |
| Mega 2560 | `mega` | `avr-gdb` |
| ATtiny2313 | `attiny2313` | `avr-gdb` |
| Zero | `zero` | `arm-none-eabi-gdb` (a full path if it is not in `PATH`) |
| Due | `due` | `arm-none-eabi-gdb` |
| Blue Pill | `bluepill` | `arm-none-eabi-gdb` |

gdb looks for sources at the path stored in the `.elf` when it was built. `directory` adds the folder to search
when the sketch has moved since; edb's own adapter (3a) matches by file name and needs none of this.

To build the sketch first, add `"preLaunchTask"` with a task that compiles and ends (`arduino-cli compile ...`).
Do not start the server from a background task: VS Code then shows "Errors exist after running preLaunchTask"
whenever any file in the workspace has an error marker (for example an IntelliSense "cannot open source file
Arduino.h"), because a background task has no exit code to judge by.

To debug in the TUI and VS Code at once: remove the four `debugServer*` / `serverStarted` / `filterStderr` lines,
start `./arduinoemu --gdb 3333 fw.elf` (or press `G` in the TUI), then press F5. To debug a board on another
machine: the same, with `miDebuggerServerAddress` set to `host:3333` (see [From another machine](#2-the-gdb-server)).

### 3c. VS Code with lldb (CodeLLDB)

This is for lldb users, on the **Zero, Due and Blue Pill** only (lldb has no AVR support). It needs the CodeLLDB extension
(`vadimcn.vscode-lldb`), which ships its own lldb. CodeLLDB cannot start a server, so a task starts `edb --gdb`
first; then lldb connects with `gdb-remote`. `examples/.vscode/` has "lldb: Zero", "lldb: Due" and "lldb: Blue Pill". For your own
sketch, `.vscode/tasks.json`:

```jsonc
{
  "version": "2.0.0",
  "tasks": [
    {
      "label": "edb --gdb: zero",
      "type": "process",
      "command": "/path/to/arduinoEmu/edb",
      "args": ["--gdb", "3333", "--board", "zero", "${workspaceFolder}/build/my_sketch.ino.elf"],
      "isBackground": true,
      "problemMatcher": {
        "pattern": { "regexp": "^edb: (cannot .*)$", "message": 1 },
        "background": { "activeBegins": true, "beginsPattern": "^", "endsPattern": "waiting for gdb on" }
      }
    }
  ]
}
```

and in `.vscode/launch.json`:

```jsonc
{
  "name": "lldb: my sketch (Zero)",
  "type": "lldb",
  "request": "custom",
  "targetCreateCommands": ["target create ${workspaceFolder}/build/my_sketch.ino.elf"],
  "processCreateCommands": ["gdb-remote localhost:3333"],
  "preLaunchTask": "edb --gdb: zero"
}
```

Add `"sourceMap": { "/path/it/was/built/at": "${workspaceFolder}" }` if the sketch has moved since it was built
(the examples need one; their `.elf` files were built in another folder).

Because the server comes from a background task, VS Code shows "Errors exist after running preLaunchTask" when
any file in the workspace has an error marker; "Debug Anyway" carries on. The server keeps running between debug
sessions (lldb can connect again); Terminal > Terminate Task stops it.

| Debugger in VS Code | Extension | Nano | Mega | ATtiny2313 | Zero | Due | Blue Pill |
|---|---|---|---|---|---|---|---|
| edb (3a) | this repository's `edb` (`make vscode`) | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ |
| gdb (3b) | Microsoft C/C++ (`ms-vscode.cpptools`) | avr-gdb | avr-gdb | avr-gdb | arm-none-eabi-gdb | arm-none-eabi-gdb | arm-none-eabi-gdb |
| lldb (3c) | CodeLLDB (`vadimcn.vscode-lldb`) | – | – | – | ✓ | ✓ | ✓ |

Other editors with a DAP client (Neovim's nvim-dap, Emacs dap-mode, ...) can start `edb --dap` the way VS Code
does, with the same launch settings (not tested yet).

### Troubleshooting

| Symptom | Cause and fix |
|---|---|
| VS Code: "Configured debug type 'edb' is not supported" | the extension isn't loaded: `make vscode`, then restart VS Code |
| VS Code: the debug session ends at once | the path of `edb` in the extension is stale (the repository moved): `make vscode` again |
| a breakpoint stays grey (unverified) | the `.elf` has no line for it: build with debug info (`.elf`, `--optimize-for-debug`) or set it on another line |
| variables show `<optimized out>` | build with `--optimize-for-debug` |
| Blue Pill: "0 lines", no variables | STM32duino adds `-g` only from its menu: add `,dbg=enable_sym` to the FQBN |
| gdb: `Connection refused` | no server on that port: start `edb --gdb 3333 ...`, or press `G` in the TUI |
| gdb from another machine can't connect | the server is on 127.0.0.1: use `--gdb 0.0.0.0:3333` or an SSH tunnel; check the firewall |
| gdb connects, then the connection closes | another gdb is already connected (one at a time) |
| `monitor file ...` is refused | by design: a gdb client can't read host files; use gdb's `file` / `load` |
| the cppdbg task waits forever | the task's `command` path is wrong, so edb never printed `waiting for gdb on`: fix the path |
| lldb: "Unhandled opcode ... in DWARFExpression" | lldb doesn't read that gcc DWARF: use edb or gdb for that variable |
| lldb shows assembly, no source | the `.elf` keeps the path it was built at: add a `sourceMap` (VS Code) or `settings set target.source-map` |
| `edb` runs a different program (Linux) | edb-debugger is also called `edb`: run `./edb` or the full path |

## Code layout

| File | |
|---|---|
| `arduinoemu.cpp` | `main`: options, picking the board, the run modes |
| `edb.cpp` | `main` of edb: the command line, `--dap`, `--gdb` |
| `include/arduinoemu/`, `src/lib/` | **the library**: `machine.h` (the API), `avr.h` (Nano, Mega, ATtiny2313), `arm_cpu.h` (Cortex-M0+/M3), `arm_machine.h`, `samd21.cpp` (Zero), `sam3x.cpp` (Due), `stm32f1.cpp` (Blue Pill), `debug_info.h` (ELF symbols, lines), `dwarf.h` (variables, call frames), `session.h` (the debugger core), `commands.h` (gdb's commands), `dap_server.h` (VS Code), `gdb_server.h` (gdb remote), `json.h` |
| `vscode/edb/`, `examples/.vscode/` | the VS Code extension (`make vscode`) and launch / task examples for every board |
| `src/scope.h` | sampling, FFT, triggers, measurements |
| `src/watch.h` | watched variables |
| `src/debugger.h` | the Graphicx interface and the real-time, headless and serial loops |
| `tests/test_arduinoemu.cpp`, `tests/test_thumb.cpp`, `tests/test_hostile.cpp`, `tests/test_edb.cpp`, `tests/test_gdb.sh` | the self-tests (the Thumb cases come from `tools/gen_thumb_tests.py`, the malformed files in `tests/hostile/` from `tools/gen_hostile.py`) |
| `tools/logo.cpp` | generates `logos/` (`make logos`) |

[spec.md](spec.md) describes the design and keeps the change log.

## Credits

- ATtiny2313 / 2313A support and `--freq`: **Alissa Fujimoto** (`feat/attiny2313`).

## License

MIT
