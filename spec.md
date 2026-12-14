# arduinoEmu — Specification (SDD)

**What it is.** arduinoEmu is a microcontroller emulator and debugger for the terminal. It runs unmodified Arduino
firmware (`.elf`, `.hex`, `.bin`) for five boards: the Arduino Nano (ATmega328P), the Arduino Mega 2560
(ATmega2560), the ATtiny2313 / 2313A, the **Arduino Zero (ATSAMD21G18A, Cortex-M0+)** and the
**Arduino Due (ATSAM3X8E, Cortex-M3)**. It shows the board, the source line being run, the variables in scope, the
CPU, memory, peripherals, a serial console and an oscilloscope / logic analyzer with FFT and waterfall. The machines
are a **library** (`include/arduinoemu/`, `build/lib/libarduinoemu.a`): any C++11 program can create boards, load
firmware, run them, drive pins and read serial output; the debugger is one user of that library (§8).

**Status (2026-12-12).** Graphicx at 6a2fba9 (its latest main). Five boards on one `Machine` API, no globals.
The debugger core is the library's `Session`, used by the TUI and by `edb` (command line, VS Code through DAP,
gdb through the remote protocol; §10).
**Verified:** `make test` runs 33 core checks (Thumb / Thumb-2, `tests/test_thumb.cpp`), 11 malformed-input
checks (`tests/test_hostile.cpp`), 134 edb checks (`tests/test_edb.cpp`), 5 checks with a real arm-none-eabi-gdb
(`tests/test_gdb.sh`), 143 emulator and UI checks (§7) and the API example, with 0 failures, on a clean `-Werror` build and under AddressSanitizer and
UndefinedBehaviorSanitizer. The AVR headless output (serial, pins, PWM, memory, breakpoints) is byte-identical to
the previous version on ten runs of the examples. The Zero and Due examples were compiled
with arduino-cli (arduino:samd 1.8.14, arduino:sam 1.6.12) and run at 3 to 5 times real time headless. **Not
verified:** a Linux build of this version; any comparison with real Zero or Due hardware (the models follow the
datasheets and the Arduino cores' use of them).

This file is normative: a change of behaviour, options, file layout or tests is written here first.

**Repository:** github.com/solariun/arduinoEmu. **Author:** Gustavo Campos. **Contributors:** Alissa Fujimoto
(ATtiny2313 support, `--freq`). **License:** MIT.

### Changelog

| Date | Change |
|---|---|
| 2026-12-14 | **§11 built: the Blue Pill (STM32F103C8)** (Gustavo: "Approve both"): `src/lib/stm32f1.cpp`, `BOARD_BLUEPILL`, TUI picture, edb/gdb/VS Code, `examples/bluepill/`, tests. Three shared ARM core fixes found on the way, for the Zero and Due too (§11.4): bit-band (S8), TBB/TBH with `Rn = PC` at 2 mod 4, the stale clock inside a run (S10). `-g` from STM32duino's menu (S9). |
| 2026-12-14 | **§11 proposed: the Blue Pill (STM32F103C8)** (Gustavo: "add also compatibility to stm32", scope B, board "bluepill"): a sixth board on the shared Cortex-M3 core with a new STM32F1 chip model (RCC, GPIO, AFIO/EXTI, USART1..3, TIM1..4, ADC), DWT in the core, a TUI picture; decisions S1–S7. Not built: waits for Gustavo's approval of the design and of the STM32duino core download. |
| 2026-12-12 | **VS Code gdb configurations: cppdbg starts and stops edb** (found by testing "gdb: Zero" in VS Code: a false "Errors exist after running preLaunchTask" dialog, and the server left running after Stop). Cause, read in VS Code's debug task runner: a background preLaunchTask ends with no exit code, so VS Code starts the session only if the workspace has no error marker at all; any IntelliSense error (`Arduino.h` not found) blocks it. `examples/.vscode` "gdb: ..." configurations now use `debugServerPath` = edb, `debugServerArgs` = `--gdb 3333 --board B file`, `serverStarted` = "waiting for gdb on" (stderr, `filterStderr`): no task, and edb ends with the session (E21). The "lldb: ..." configurations keep the server task (CodeLLDB has no server launcher); the tasks for Nano, Mega, ATtiny2313 (gdb only) are removed, and the background matcher key `activesBegins` is corrected to `activeBegins`. README 3b / 3c rewritten. |
| 2026-12-12 | **CI fixed** (Ubuntu job red since `8437daf`): GCC's `-Werror=misleading-indentation` flagged `if (...) x; continue;` on one line in the CFA `expression` rule (`dwarf.h`); clang does not warn. Split to one statement per line, no behaviour change. CI run 48988442442: Ubuntu and macOS green. |
| 2026-12-12 | **A pointer to a struct expands to its members** (found by Gustavo's test in VS Code's window, atomicx2 on the Zero: `this` showed `0x20007DE4` with nothing to open, where gdb front ends show the object). `Session::expandable` / `children` accept a non-null pointer or reference to a struct or union; its children are the members of the object it points to, read from memory, and can be changed (E20). Shared by the DAP adapter (VS Code's Variables pane, Watch) and the TUI's Locals. Test: `bin/test_edb` 134 (3 new; 2 fail before); through DAP on atomicx2's four builds, `this` → `_counter = 1000`. |
| 2026-12-12 | **Members of `this`** (found while adding atomicx2's debug configurations: inside `MyThreadItem::run()`, `_counter` gave "No symbol"). In a member function a name not found among the locals is looked up as `this->name`, before statics and globals, as in C++ (E19), so `print`, hover, Watch and `set var` work on members; `this` is shown among the arguments (gdb does). Test: `tests/member/` (a C++ class on the Nano), `bin/test_edb` 131 (6 new; 3 fail before). |
| 2026-12-12 | **lldb** (Gustavo: "add lldb to launch.json"). `examples/.vscode/launch.json` gains "lldb: Zero" and "lldb: Due" (CodeLLDB, `request: custom`: `target create`, then `gdb-remote localhost:3333` to the `edb --gdb` task; a `sourceMap` for the path the example `.elf` files were built at). README: lldb in §2 and a new §3c, with a debugger × board table and troubleshooting rows. Checked by running each configuration's own commands through the real lldb (lldb-2100) against `edb --gdb`: breakpoint at `loop`, backtrace `loop ← main`, the source line shown, `monitor` through `process plugin packet monitor`. lldb has no AVR support, so the AVR boards have no lldb entry. Not checked: CodeLLDB inside VS Code's window. |
| 2026-12-12 | **A breakpoint on an inlined function** (found by replaying VS Code's requests for every `examples/.vscode` configuration: "edb: Nano" and "edb: Mega" did not stop at `runToEntryPoint: setup`, because avr-gcc inlines `setup` into `main` and leaves no symbol). `DebugInfo::resolve` now falls back to the function's inlined copies in `.debug_info` and stops where the first one starts, as gdb does (E18). Applies to `break`, the TUI's `b`, DAP function breakpoints and `runToEntryPoint`. Test: `bin/test_edb` 125 (3 new; 2 fail before). |
| 2026-12-12 | **README: a step-by-step guide to edb** (Gustavo: "clear directions on how to use the edb features, as server how to connect and assess, how to configure vscode to use it for all types"): quick start, building a sketch with debug info for every board, the command line and its options, the GDB server (start from edb or the TUI, connect, check with `monitor info board`, from another machine or through an SSH tunnel, security), VS Code with the edb extension and with cppdbg + gdb for all five boards, troubleshooting. `examples/.vscode/launch.json`: the gdb configurations now run `directory <example>`, because the example `.elf` files keep the path they were built at and gdb found no source. |
| 2026-12-12 | **edb: a gdb-like debugger, VS Code and gdb on the shared core** (§10, approved by Gustavo: "CLI + DAP + gdb RSP", name `edb`; and "if we are going to also add the remotre gdb like server please enable also at the UI"). The debugging logic left the TUI for the library as `Session` (breakpoints by spec, step / next / finish / stepi / nexti / until, stop reasons, a full CFI backtrace, variables by scope, expressions, watchpoints, memory, registers by number, board I/O); the TUI now draws a `Session`. New in the library: `Commands` (gdb's command language), `DapServer` (VS Code), `GdbServer` (gdb remote protocol), `json`. New programs and files: `edb` (CLI, `--dap`, `--gdb`), `arduinoemu --gdb` and Run > GDB server (G), `vscode/edb/package.json.in` + `make vscode`, `examples/.vscode/` (launch and tasks for all five boards). Fixed on the way: pointer targets were unreadable on ARM (`mem_lo/hi`); avr-gcc ISR frames unwound to garbage (E11); a board switch left the watch hook on a freed machine (E16). An independent code review and security review (§10.11): 9 + 13 findings, all fixed, the worst a gdb client reading host files through `monitor file`. `detail::strf` no longer cuts texts at 1023 bytes. Tests: `bin/test_edb` (134), `tests/test_gdb.sh` (5, a real arm-none-eabi-gdb), `tests/isr_frame/` (an ISR with locals), all earlier checks unchanged, ASan/UBSan clean. |
| 2026-12-11 | **Board menu: the Zero and the Due, the board in use marked.** The menu listed only the Nano, the Mega and the ATtiny2313. It is now built from one table with a compile-time check against `NUM_BOARDS`, shows a ✓ on the board in use and opens with it highlighted (B7, §3). The Zero is named "Arduino Zero" only; the `--mcu genuino_zero` alias is removed (Gustavo: "use only Zero instead of genuino"). Test: the Board menu opened in the debugger lists all five boards with the ✓ on the Zero after switching to it, opened on that row; `genuino_zero` is refused. |
| 2026-12-11 | **nanoemu is renamed arduinoEmu** (Gustavo: "now lets rename nanoemu, it arduinoEmu"; he chose the whole name, §9). Repository github.com/solariun/arduinoEmu (GitHub redirects the old URL), binary `./arduinoemu`, namespace `arduinoemu`, headers `include/arduinoemu/`, library `build/lib/libarduinoemu.a`, tests `tests/test_arduinoemu.cpp`, `ARDUINOEMU_SHOTS`, logos `logos/arduinoemu-*` (the wordmark has new r, d, i and E strokes). The prebuilt AVR example firmware keeps its banners (`nanoemu demo - boot`). The rows below keep the name the project had then. |
| 2026-12-11 | **Library API, Arduino Zero and Arduino Due; Graphicx 08be9af → 6a2fba9.** §8 (approved by Gustavo the same day) is built. The emulator moved out of `src/emu.h` into `libnanoemu` (`include/nanoemu/`, `src/lib/`): abstract `Machine`, `create_machine(Board, Options)`, no globals, so two boards can run in one process (`examples/api/two_boards.cpp`). AVR: `class Avr`, the same model and the same 104 checks. ARM: a Cortex-M core (`arm::Cpu`, ARMv6-M and ARMv7-M Thumb-2, NVIC, SysTick, exceptions) on two chip models, SAMD21 and SAM3X8E, event-driven (the core runs to the next peripheral event). Debugger: Board menu entries, Zero picture (the Due uses the Mega layout), Cortex-M registers, 0..3.3 V analog scaling, byte-addressed breakpoints and code. DWARF: `.debug_frame` CFA (ARM frame bases), typed stack operations (`DW_OP_convert`, `const_type`, `reinterpret`, float arithmetic, comparisons), struct pieces with no location shown as `<optimized out>`. Loader: an ELF segment is loaded from its first section (not the ELF header gcc puts before the Zero's 0x2000), a `.hex`/`.bin` takes its board from the `.elf` next to it, a Zero `.bin` goes after the 8 KB bootloader. Tests: `tests/test_thumb.cpp` (33, generated by `tools/gen_thumb_tests.py`), 35 new checks in `tests/test_nanoemu.cpp`, `tests/test_hostile.cpp` (11). **Security review** of every parser of untrusted input (§8.6): 13 findings fixed, the worst a guest firmware writing host memory through a forged exception return. |
| 2026-12-08 | **CI fix.** `make CXXFLAGS=...` replaced the whole variable, so the Graphicx include path was lost and CI failed on `graphicx/actions.h`. The required flags (`-std=c++11`, `-MMD -MP`, the Graphicx includes) now live in `NANO_FLAGS`, which is always added; `CXXFLAGS` only carries optimisation and warnings. The CI checks out submodules, no longer installs ncurses, and also runs `make test` and the Mega and ATtiny2313 examples. |
| 2026-12-08 | **Graphicx interface, scope, variable viewer, Mega 2560, ATtiny2313, logos.** The ncurses UI was replaced by Graphicx widgets (D2). **Scope:** a LogicView with labelled lanes. It has a toggle to expand to the whole screen (`x`), triggers (edge/level, auto/normal/single, position), cursors A/B, history panning and per-channel measurements. **FFT and waterfall** of the selected channel, digital pins included (§4). **Variables:** a Locals tab with function/inline scopes, arguments, locals, statics, user and core globals, expandable structs/arrays, change highlighting and DWARF 2–5 location lists (`src/dwarf.h`, §5). It sits alongside Watches and Globals. **Arduino Mega 2560:** 22-bit PC, EIND/RAMPZ, ELPM/EIJMP/EICALL, ports A..L, Timers 3–5, ADC0..15, INT0..7, PCINT0..2, and its board picture. **Board menu** and `--mcu` to choose the chip; auto-detection from the `.elf` `e_flags`. **ATtiny2313 / 2313A support and `--freq`, contributed by Alissa Fujimoto** (branch `feat/attiny2313`; merged by hand into the McuConfig tables, together with the 20-DIP picture and duty on any toggling pin). **Logos** in `logos/` from `tools/logo.cpp` (`make logos`). **README** rewritten with screenshots. **Makefile:** `git submodule update --init --recursive` before every build; `UPDATE=0` skips it. Tests: `tests/test_nanoemu.cpp`, 104 checks. |

## 1. Goals and constraints

- **D1.** Strict C++11 (`-std=c++11 -Wall -Wextra -pedantic`), no third-party libraries. Graphicx is the user's own
  library, used as a submodule.
- **D2.** Every screen element is a Graphicx widget. A missing feature is added to Graphicx itself, with tests and
  REFERENCE.md, never patched locally.
- **D3.** Firmware is run unmodified; anything the emulator does not model is a documented limit (README "Boards").
- **D4.** Headless (`-H`), serial-only (`--serial`) and UI modes share one emulator core; the self-test drives the UI
  offscreen through Graphicx's TestScreen.
- **D5.** Clean under AddressSanitizer and UndefinedBehaviorSanitizer (a clean build; the flags come from
  `CXXFLAGS`).

## 2. Layout

| File | Role |
|---|---|
| `arduinoemu.cpp` | `main`: options, board choice (`--mcu`, the `.elf`, the `.elf` next to a `.hex`/`.bin`, default Nano), `--freq`, run modes |
| `include/arduinoemu/machine.h`, `src/lib/machine.cpp` | **the API**: `Board`, `BoardInfo`/`BOARDS`, `Options`, `Machine`, `create_machine`, `find_board`, `elf_board`, `read_firmware`, pin logs, `Pulses`, `SerialInfo`, `PinRow` |
| `include/arduinoemu/boards.h`, `src/lib/boards.cpp` | pin and vector names per board, the factories behind `create_machine` |
| `include/arduinoemu/avr.h`, `src/lib/avr.cpp` | `class Avr`: `McuConfig` per AVR chip, CPU, I/O, timers, USART, ADC, EEPROM, interrupts, panels, disassembler |
| `include/arduinoemu/arm_cpu.h`, `src/lib/arm_cpu.cpp`, `src/lib/arm_disasm.cpp` | `arm::Cpu` (Cortex-M0+/M3 core, NVIC, SysTick, SCB) over an `arm::Bus`; `disasm_thumb` |
| `include/arduinoemu/arm_machine.h`, `src/lib/arm_machine.cpp` | `ArmMachine`: what both ARM chips share (flash, SRAM, vector table, registers panel, serial bit timing) |
| `src/lib/samd21.cpp`, `src/lib/sam3x.cpp` | the ATSAMD21G18A and ATSAM3X8E peripherals |
| `include/arduinoemu/debug_info.h` | `DebugInfo`: ELF symbols, line tables, RAM sections, AVR and ARM |
| `include/arduinoemu/dwarf.h` | `dwarf::Info` (types, globals, scopes, location expressions, formatting), `dwarf::Frames` (CFA from `.debug_frame`) |
| `include/arduinoemu/util.h` | `detail::strf`, `fmt_time`, `parse_size`, `parse_freq`, `mono`, ELF constants |
| `include/arduinoemu/session.h`, `src/lib/session.cpp` | `Session`: the debugging core shared by the TUI and edb (§10.2) |
| `include/arduinoemu/commands.h`, `src/lib/commands.cpp` | `Commands`: gdb's command language on a `Session` |
| `include/arduinoemu/dap_server.h`, `src/lib/dap_server.cpp` | `DapServer`: the Debug Adapter Protocol (VS Code) |
| `include/arduinoemu/gdb_server.h`, `src/lib/gdb_server.cpp` | `GdbServer`: the GDB remote serial protocol (edb and the TUI) |
| `include/arduinoemu/json.h`, `src/lib/json.cpp` | a bounded JSON value, parser and writer |
| `edb.cpp` | `main` of `edb`: the command line, `--dap`, `--gdb` |
| `vscode/edb/package.json.in` | the VS Code extension (a manifest only), installed by `make vscode` |
| `examples/.vscode/` | `launch.json` and `tasks.json`: every board with edb, and with gdb through `edb --gdb` |
| `src/ui_util.h` | POSIX headers and the monotonic clock for the front end |
| `src/scope.h` | pin and variable logs, sampling, FFT, triggers, measurements |
| `src/watch.h` | watched variables and their write logs |
| `src/debugger.h` | the Graphicx UI, menus, board pictures, the loops; it holds a `std::unique_ptr<Machine>` |
| `tests/test_arduinoemu.cpp` | the emulator and UI self-test |
| `tests/test_thumb.cpp`, `tests/thumb_cases.h`, `tools/gen_thumb_tests.py` | the Cortex-M core alone, with machine code from arm-none-eabi-as |
| `tests/test_hostile.cpp`, `tests/hostile/`, `tools/gen_hostile.py` | malformed `.elf` files and DWARF (§8.6) |
| `tests/test_edb.cpp`, `tests/test_gdb.sh` | the Session, the commands, the DAP and GDB servers, malformed JSON and packets; a real gdb (§10.10) |
| `examples/api/two_boards.cpp` | the API example: several boards in one process |
| `tools/logo.cpp`, `logos/` | the logo generator and its output |
| `examples/` | demo, blink, asmtest (Nano), mega, attiny2313, zero, due |

## 3. Chips

Each board is a `Machine` made by `create_machine(Board, Options)`; everything a board differs in is per instance.
AVR chip differences are table driven (`McuConfig`): pins (`pin_map`, `pin_names`), ports, UART registers, ADC pins,
timers, vector names and count, the PC width (`pc22`). The ARM chips are three bus models on one core (§8, §11).

| Board | Chip | Flash | SRAM | EEPROM | Vectors | Pins |
|---|---|---|---|---|---|---|
| Nano | ATmega328P | 32 KB | 2 KB | 1 KB | 26 | 20 (D0..D13, A0..A5), plus A6, A7 analog only |
| Mega 2560 | ATmega2560 | 256 KB | 8 KB | 4 KB | 57 | 70 (D0..D53, A0..A15) |
| ATtiny2313 | ATtiny2313 | 2 KB | 128 B | 128 B | 19 | 18 (D0..D17) |
| Zero | ATSAMD21G18A | 256 KB (8 KB bootloader) | 32 KB | none | 16 + 28 | 27 (D0..D13, A0..A5, SDA, SCL, MISO, MOSI, SCK, LED_RX, LED_TX) |
| Due | ATSAM3X8E | 512 KB at 0x80000 | 96 KB | none | 16 + 45 | 70 (D0..D53, A0..A11, DAC0, DAC1, CANRX, CANTX) |
| Blue Pill | STM32F103C8 | 64 KB at 0x0800_0000 | 20 KB | none | 16 + 43 | 35 (PA0..PA15, PB0..PB15, PC13..PC15; Arduino numbers in §11.1) |

The Board menu lists every board of the table above; the board in use has a ✓ and the menu opens with it highlighted.
Picking one calls `switch_board()`: a new machine from `create_machine`, the logs reset, the firmware reloaded.
The menu and its actions come from one table, `BOARD_MENU` in `src/debugger.h`; a `static_assert` stops the build when
it has fewer rows than `NUM_BOARDS` (B7).
`--ram`/`--flash` stay with the Nano and `--freq` with the AVR boards. Firmware built for another board loads with a
warning.

## 4. Scope

Channels are the active pins, ADC inputs being converted, and scope-enabled watches. The selected channel has
measurements, a Hann-windowed FFT of the visible window in dB and a waterfall of successive FFTs. For a digital
channel, the FFT input is its 0/1 level. `x` expands the scope to the whole screen and back.

## 5. Variables

`dwarf::Info::load()` reads `.debug_info`, `.debug_abbrev`, `.debug_str`, `.debug_line_str`, `.debug_loc`,
`.debug_loclists`, `.debug_ranges` and `.debug_rnglists`; `dwarf::Frames` reads `.debug_frame`. `scope_at(pc)`
gives the innermost-first chain of functions, inlined subroutines and blocks. `locate()` evaluates the location
expression against a `dwarf::Machine` that the board fills (`Machine::dwarf_state`): registers (AVR: 32 one-byte
registers, DWARF register 32 is SP; ARM: r0..r15, 4 bytes, r13 is SP), `fbreg`, `call_frame_cfa` (the CFA from
`.debug_frame`: gcc for ARM gives every function that frame base), pieces, `stack_value`, and the typed operations
gcc writes for computed values (`DW_OP_convert`/`GNU_convert`, `const_type`, `reinterpret`, float `+ - * /`,
comparisons). `entry_value` is reported as optimized out. Data addresses: AVR 0x800000 + n, ARM the bus address.

A piece with no location inside a struct (padding, or a member the compiler dropped at this PC) is read as unknown:
the member shows `<optimized out>`, never a guessed 0.

The Locals tree has one group per function or inlined scope, with blocks merged into it. Parameters come first, then
locals, then statics of the chain, the sketch's globals, and the core/library globals (closed). Values that changed
are highlighted for one second. A global's group is decided by whether its name appears in the user's source files.

## 6. Build

`make` runs `git submodule sync --recursive` and `git submodule update --init --recursive` first, unless
`UPDATE=0`. `GRAPHICX=path` uses another Graphicx checkout. Targets: `arduinoemu` and `edb` (default), `lib`
(`build/lib/libarduinoemu.a`, built with `-Iinclude` only: the library needs no Graphicx), `edb` (library only,
no Graphicx), `vscode` (the VS Code extension into `~/.vscode/extensions`, `VSCODE_EXT=dir` elsewhere), `test`,
`examples`, `logos`, `clean`. A program using the library compiles with `-Iinclude` and links `build/lib/libarduinoemu.a`.

## 7. Tests

`make test` builds and runs `bin/test_thumb`, `bin/test_hostile`, `bin/test_edb`, `tests/test_gdb.sh`,
`bin/test_arduinoemu` and `bin/api_example`.

`bin/test_edb` (140) and `tests/test_gdb.sh` (8): §10.10, plus the Blue Pill (§11.5). `tests/member/` holds `member.cpp` and `member.elf` (the `this->` lookup). `tests/isr_frame/` holds `isr.c` and the two `.elf` files
built from it (-Og, -O0) for the ISR-with-locals unwind.

`bin/test_thumb` (35): the Cortex-M core with no chip around it. 27 programs (flags, shifts, loads/stores, push/pop,
loops, BL/BX, CBZ, IT blocks, divide, bitfields, CLZ/RBIT/REV, long multiplies, SSAT/USAT, LDRD/STRD/LDM/STM, TBB,
TBB and TBH at an address of 2 mod 4 (§11.4),
LDREX/STREX, SVC entry and return, PRIMASK, a Thumb-2 instruction on the M0+, an exception return to a forged
exception number) and 8 disassembly texts. The machine
code is in `tests/thumb_cases.h`, made by `tools/gen_thumb_tests.py` with arm-none-eabi-as, so the test needs no
assembler.

`bin/test_arduinoemu` (167):

- the CPU and peripherals on the AVR examples;
- the scope maths (frequency, duty, FFT peak);
- board detection;
- ATtiny2313 output, baud rate and `--freq`;
- on the Mega: far tables via ELPM, Timers 3–5 PWM, ADC8, INT0/INT4 and the running light;
- **Zero, Due and Blue Pill**, each on the same sketch (`examples/zero`, `examples/due`, `examples/bluepill`; the
  Blue Pill's PWM, LED and button are PA8, PC13, PB12, and its half scale reads 511, §11.2): the `.elf` names the board; `ready`
  and the echo of two received bytes; millis() and analogRead(A0) at half scale (`t=100 a0=512 v=1.65`); Serial at
  115200 baud; `analogWrite(9, 64)` is PWM at 25 % (Zero 732.4 Hz, Due 1 kHz, within 1 %); D13 blinks; one press of
  D2 counted by the interrupt; A0 at full scale reads 1023 / 3.30 V; no fault; the `.bin` (and the Zero's `.hex`)
  print the same lines;
- the UI offscreen: board pictures, the Globals and Locals tabs (struct expansion and statics after a board switch);
  for the Zero, the Due and the Blue Pill: the board picture and Cortex-M registers, a breakpoint on `x.ino:48` (`bluepill.ino:49`), the struct local
  `a0` (its `volts` computed by a typed DWARF expression; on the Due gcc dropped `high` at that PC, shown as
  `<optimized out>`), a global in SRAM; the board menu lists all six boards;
- the Blue Pill's chip and core pieces (§11.5): DWT, bit-band, RCC ready bits, TIM4 update timing, USART1 baud,
  a byte started in the middle of a run (S10).

`bin/test_hostile` (11): the malformed inputs of §8.6, each must end with a bounded result: six ELF files in
`tests/hostile/` (written by `tools/gen_hostile.py`) and five DWARF units built in memory.

`bin/api_example` runs the Nano blink, the Zero and the Due examples side by side for one simulated second and
fails if one of them sent nothing or did not blink.

The run must report 0 failures; under ASan/UBSan, no sanitizer report.

## 8. Reusable core API, Arduino Zero and Arduino Due (approved by Gustavo 2026-12-11, built)

**In plain words.** Today the AVR emulator lives inside `src/emu.h` and depends on global variables (`mcu`,
`F_CPU`, `FLASH_WORDS`, ...), so only one machine can exist per program and only the debugger can use it. This
change splits the emulator into a **library with a public API** (anyone can run firmware, feed serial, drive pins
and read logs from their own C++11 program, two machines side by side included), keeps the debugger as one user of
that API, and adds two **ARM** boards: the Arduino Zero (SAMD21, Cortex-M0+) and the Arduino Due (SAM3X8E,
Cortex-M3), with the features the AVR boards have.

### 8.1 Layers

```mermaid
flowchart TB
  subgraph API["libarduinoemu (include/arduinoemu/*.h, namespace arduinoemu)"]
    M["Machine (abstract)<br/>load · reset · run_until · step<br/>pins · serial ports · memory peek/poke<br/>pin logs · breakpoints · watch hook"]
    subgraph AVR["avr::"]
      AC["avr::Cpu (AVRe+ ISA)"] --> AS["avr::Soc: ATmega328P, ATmega2560, ATtiny2313<br/>(timers, USART, ADC, EEPROM, INT/PCINT, WDT)"]
    end
    subgraph ARM["arm::"]
      TC["arm::Cpu (ARMv6-M / ARMv7-M Thumb, Thumb-2)<br/>NVIC · SysTick · SCB · exceptions"] --> BUS["arm::Bus (interface)"]
      BUS --> SD["arm::Samd21: PORT, GCLK/PM/SYSCTRL, SERCOM USART, TC/TCC, ADC, EIC, NVMCTRL, USB"]
      BUS --> S3["arm::Sam3x: PIO A..D, PMC, UART, USART0..3, TC0..8, PWM, ADC, DACC, EFC, WDT, UOTGHS"]
    end
    AS --> M
    SD --> M
    S3 --> M
    E["elf / hex / bin loaders · symbols · DWARF (AVR + ARM, CFA)"]
  end
  D["arduinoemu debugger (Graphicx UI, -H, --serial)"] --> M
  T["tests, atomicx2 / agnocore benches, your program"] --> M
```

| Decision | Why | Rejected |
|---|---|---|
| **A1** Public API: `include/arduinoemu/` headers, `namespace arduinoemu`, `make lib` builds `build/lib/libarduinoemu.a`; the debugger links it | "every core usable by anyone, us included"; one tested implementation | header-only with globals (one machine per process, not an API) |
| **A2** No globals: chip, clock and memory sizes are per instance (`create_machine(Board, Options)`) | two machines in one process (e.g. two boards talking over a serial link) | keep `mcu`/`F_CPU` globals (breaks reuse) |
| **A3** One abstract `Machine`; CPU cores separate from SoCs (`arm::Cpu` talks to an `arm::Bus`) | a new ARM chip is a new bus, not a new core; the core is testable alone (instruction tests) | templates per machine (no run-time Board menu), a second ARM-only program (duplicates the UI) |
| **A4** Code addresses are byte addresses everywhere in the API (`pc()`), data addresses are the chip's own (AVR SRAM 0..RAMEND, ARM 0x2000_0000...) | one convention for breakpoints, line tables, watches | AVR word addresses leaking into the UI |
| **A5** Event-driven peripherals on ARM: each peripheral says when its next event is (SysTick wrap, timer compare, UART bit, ADC end); the core runs straight to the earliest one | speed (48/84 MHz real time) and Gustavo's wait/notify rule | ticking every peripheral after every instruction (the AVR model) |
| **A6** AVR behaviour unchanged: same results, same tests, same CLI | the AVR side is in use by atomicx2/agnocore | rewriting the AVR model |

### 8.2 The ARM boards

| Board | `--mcu` | Chip | Core | Clock | Flash | SRAM | Pins shown | Serial console |
|---|---|---|---|---|---|---|---|---|
| Arduino Zero | `zero`, `samd21` | ATSAMD21G18A | Cortex-M0+ (ARMv6-M) | 48 MHz | 256 KB at 0 (8 KB bootloader, sketch at 0x2000) | 32 KB at 0x2000_0000 | D0..D13, A0..A5, SDA, SCL, MISO, SCK, MOSI, LED RX/TX (27) | `Serial` = SERCOM5 (EDBG port); `Serial1` = SERCOM0 on D0/D1; `SerialUSB` = native USB |
| Arduino Due | `due`, `sam3x8e` | ATSAM3X8E | Cortex-M3 (ARMv7-M) | 84 MHz | 512 KB at 0x8_0000 | 96 KB at 0x2007_0000 | D0..D53, A0..A11, DAC0/1, CANRX/TX (70) | `Serial` = UART on D0/D1; `Serial1..3` = USART0, 1, 3 |

An `.elf` for ARM (`e_machine` 40) selects the board by itself: a load at 0x8_0000 is the Due, else the Zero.
Firmware: the official cores, `arduino-cli compile --fqbn arduino:samd:arduino_zero_native` /
`arduino:sam:arduino_due_x`. Reset reads the vector table (VTOR) at the first 128-byte block that holds one: an
initial SP inside SRAM and a Thumb reset vector inside flash. On the Zero the block after the 8 KB bootloader is
tried first, so an image that carries the bootloader still starts the sketch, as the bootloader would.

**What is emulated (the AVR feature set):**

| Feature | Zero (SAMD21) | Due (SAM3X8E) |
|---|---|---|
| CPU | every ARMv6-M instruction; a Thumb-2 instruction not in v6-M stops the core with `HardFault: undefined instruction at 0x…` (B5) | full ARMv7-M Thumb-2 (no FPU: the M3 has none), IT blocks, LDREX/STREX, SDIV/UDIV, bitfields |
| Exceptions | NVIC (32 IRQs, 4 priority levels), SysTick, SVC, PendSV, HardFault, PRIMASK, WFI/WFE sleep | NVIC (45 IRQs, 16 levels), BASEPRI, FAULTMASK, MSP/PSP, the same |
| GPIO, pull-ups, pin view | PORT A/B (and its IOBUS alias) | PIO A..D |
| millis/micros/delay | SysTick, as the core uses it | SysTick |
| Serial | SERCOM USART, bit-accurate TX waveform on the pin (fractional baud as the core sets it: 115385 for 115200), RX from the console; native USB: the controller resets and enables, no host, so `SerialUSB` is not carried (B4) | UART (CD = 45: 116667 for 115200) and USARTs, bit-accurate TX; native USB: the controller reports ready, `SerialUSB` not carried |
| PWM (`analogWrite`) | TCC0..2 / TC3..5 as the core sets them (732 Hz) | PWM controller (pins 6..9) and TC (2..5, 10..13), 1 kHz |
| ADC (`analogRead`) | ADC, 3.3 V reference, the UI voltages are 0..3.3 V | ADC (12-bit), 0..3.3 V; DAC0/1 values shown |
| External interrupts | EIC (`attachInterrupt`) | PIO interrupts (`attachInterrupt`) |
| Clock tree | GCLK/PM/SYSCTRL report ready; peripherals clocked from the CPU clock | PMC/EFC report ready; MCK = CPU clock |
| Debugger | source line, breakpoints, Locals/Watches/Globals (DWARF, with `.debug_frame` CFA for ARM frame bases), memory map, scope + FFT, disassembly, registers (r0..r15, xPSR, CONTROL, PRIMASK) | the same |

**Not emulated (stated in README "Boards"):** SPI/I2C devices (the registers accept traffic, reads give 0xFF),
DMA (DMAC/PDC), RTC/RTT alarms, CAN, Ethernet (the Due has none on the board), USB (the Zero's and the Due's
`SerialUSB`), flash writes from firmware (EFC/NVMCTRL commands), cycle-exact timing: each instruction costs its
documented base cycles (1, loads 2, taken branches 2–3, interrupt entry 15/12) without flash wait states. Time
(millis, PWM, baud) comes from SysTick and the peripheral counters in CPU cycles, so it is exact relative to the
simulated clock even where the instruction count differs from silicon.

### 8.3 Run loop (A5)

```mermaid
sequenceDiagram
  participant L as run_until(t)
  participant C as arm::Cpu
  participant S as Soc (peripherals)
  L->>S: next_event()  (earliest of SysTick, TC/TCC, UART bit, ADC, USB)
  loop until cycles >= min(t, next)
    L->>C: execute (fetch, decode, run)
    C->>S: bus read/write (a peripheral write may move next_event)
  end
  L->>S: service(cycles)  (counters, pin edges -> pin log, IRQ lines -> NVIC)
  S-->>C: pending IRQ -> exception entry
```

### 8.4 Decisions made while building

| Decision | Why | Rejected |
|---|---|---|
| **B1** A floating Due pin (no driver, no pull-up) keeps its last level | the Due core's `init()` turns every pull-up off; reading 0 at once latched a false falling edge in PIO_ISR and the first `attachInterrupt(FALLING)` counted a press nobody made. A real undriven pin holds its charge | floating reads 0 (the AVR model's rule; the AVR model is kept as it was, A6) |
| **B2** An ELF segment is loaded from the first allocated section it holds | arm-none-eabi-ld puts the ELF header and padding in the Zero's segment from address 0; loading them hid the vector table and miscounted the size | `PT_LOAD` bytes as they are (fault at reset), section-only loading (loses the `.data` load address) |
| **B3** A `.hex`/`.bin` takes its board from the `.elf` next to it (`x.hex` → `x.elf`, as arduino-cli leaves them) | a Zero `.bin` has no architecture in it | always needing `--mcu` for ARM images |
| **B4** No USB host model; `SerialUSB` is a stated limit on both ARM boards | the Zero proposal promised it, but a CDC enumeration model is a project of its own; the Arduino `Serial` on both boards is the UART the AVR boards also use | a half-working CDC that silently drops data |
| **B5** An undefined instruction stops the core with a message (not a HardFault exception entry) | the Arduino cores' HardFault handler is an endless loop; stopping where it happened, with the address, is what a debugger needs | entering the handler and spinning |
| **B6** Struct pieces with no location are unknown bytes, shown `<optimized out>` | on the Due gcc keeps `a0.raw` and `a0.volts` but drops `a0.high` at the breakpoint line; 0-filling showed `high=false` for a value that is true | filling with 0 (a wrong value on screen), failing the whole variable |
| **B7** The Board menu is built from `BOARD_MENU`, one row per board, the Zero named "Arduino Zero" only (Gustavo: "use only Zero instead of genuino"), checked against `NUM_BOARDS` at compile time; the menu opens on the board in use | the Zero and the Due had actions and ✓ checks but were missing from the menu's hand-written id list, so they could not be picked, and the highlight on the first row read as the current board (Gustavo, 2026-12-11, with a screenshot) | labels from `BoardInfo::board_name` alone (no chip name); a Graphicx change to open every menu on its checked row (a library behaviour change for one menu) |

```mermaid
flowchart LR
  F[".elf / .hex / .bin"] --> R["read_firmware<br/>(ELF: from the first section of each segment)"]
  R --> B{"board?"}
  B -->|"--mcu"| C["create_machine"]
  B -->|".elf e_machine/e_flags,<br/>or the .elf next to it"| C
  C --> L["Machine::load<br/>(ARM .bin at flash_base + boot_bytes)"]
  L --> V["set_flash: VTOR = first block with<br/>SP in SRAM + Thumb reset vector in flash"]
  V --> X["reset: SP, PC from VTOR"]
```

### 8.5 Proof (2026-12-11)

| What | Result |
|---|---|
| `make test` on a clean `-Werror` build | test_thumb 33/33, test_hostile 11/11, test_arduinoemu 139/139 (104 AVR unchanged + 35 ARM), api_example exit 0 |
| AVR headless output against the previous version | identical on 10 runs (demo .hex/.elf, Mega .elf/.hex, ATtiny, asmtest, `--ram`, `--freq`, blink, a breakpoint) |
| ASan + UBSan (`-O1 -g -fsanitize=address,undefined`), clean build | the same counts, no sanitizer report |
| Zero example, 0.35 s headless | `ready`, echo, `t=100 a0=512 v=1.65 high presses=0`; D9 732 Hz 25 %; 0.08 s wall (about 4.5x real time) |
| Due example, 0.35 s headless | the same lines; D9 1004 Hz 25 %; 0.11 s wall (about 3.3x real time) |
| API example, 1 s of each board in one process | Nano 18 bytes / 4 LED edges, Zero 331 bytes / 10, Due 331 bytes / 11 |

### 8.6 Security review (2026-12-11)

**In plain words.** A firmware file is untrusted input twice over: the loaders parse its ELF, HEX, line tables and
DWARF, and the emulated CPU runs its code. A file from the internet must never make arduinoEmu read or write outside
its own buffers, hang, or allocate without bound. An independent review attacked every parser and the core's
memory paths with crafted inputs under ASan/UBSan. Every finding is fixed and kept as a test.

```mermaid
flowchart LR
  F["firmware file (untrusted)"] --> L["read_firmware: ELF / HEX / BIN"]
  F --> D["DebugInfo: sections, symbols, .debug_line"]
  F --> W["dwarf::Info / Frames: DIEs, types, locations, CFA"]
  L --> C["arm::Cpu / Avr: guest code (untrusted)"]
  C -->|"loads, stores, exception frames"| B["bus and NVIC tables"]
```

| # | Where | Crafted input | Was | Fix |
|---|---|---|---|---|
| 1 | `arm_cpu.cpp` exception return | guest code forges the stacked xPSR exception number, returns to handler mode, returns again | **guest firmware writes host heap** past the NVIC tables | an exception number the chip lacks stops the core (the silicon faults with INVPC) |
| 2 | `machine.cpp` ELF | segment and section offsets past the end of the file | abort (reversed range) | segment clipped to the file; 64-bit offset sums |
| 3 | `machine.cpp` ELF | `e_phentsize` 0 with 65535 headers | 64 GB of copies | headers smaller than ELF32's are refused; loads above 16 MB are not firmware |
| 4 | `debug_info.h` | `.debug_line` / string tables of type NOBITS with a wild offset | wild read | a NOBITS section has no file bytes (its size is kept for the RAM map only) |
| 5 | `debug_info.h` | a line-program length that wraps the pointer | endless loop / read before the buffer | lengths compared with the bytes left |
| 6 | `debug_info.h` | DWARF 5 line header with no entry format and 2^62 entries | unbounded memory | no format: no entries |
| 7 | `dwarf.h` | block attribute of length 0xFFFFFFF0 | heap over-read | clamped to the section |
| 8 | `dwarf.h` | `.debug_loc` / `.debug_loclists` entry longer than the section | heap over-read | clamped to the section |
| 9 | `dwarf.h` | more than 524288 types before a struct member | signed overflow of a packed index, out-of-bounds write | member references kept as (type, member) pairs |
| 10 | `dwarf.h` | a pointer / array type that is its own target | endless recursion | depth limit `MAX_TYPE_DEPTH` (32) in `type_name`, `size_of`, `strip` |
| 11 | `dwarf.h` | `DW_FORM_indirect` to itself, repeated | recursion (stack overflow at -O0) | an indirect to an indirect is refused |
| 12 | `debugger.h` / `read_bytes` | a variable of 4 GB | 8 GB allocated | a value is read up to 64 KB (`MAX_VALUE_BYTES`) |
| 13 | `dwarf.h` | location expression `INT64_MIN / -1`; signed overflow in `+ - *` | SIGFPE (x86-64), undefined behaviour | `/ -1` negates, `% -1` is 0; `+ - *` wrap as unsigned |

Also: `.debug_info` absent no longer does pointer arithmetic on null; `fetch16` cannot wrap at address 0xFFFFFFFF.
**Clean in the review:** the HEX parser, `.bin` loading, `elf_board`, the vector-table scan, every guest load and
store at any 32-bit address (bus and system control space), `.debug_frame` parsing and the CFA interpreter,
range lists, the symbol table. **Proof:** `tests/test_hostile.cpp` (11) and the forged-return case in
`tests/test_thumb.cpp` (fails on the old core: the guest ran on with exception number 200); a random-mutation
fuzz of the three example ELFs through the loader and `DebugInfo` under ASan/UBSan (1200 mutants, 0 reports). **Not covered:** the time
`dwarf::Info::load` takes on a large crafted `.debug_info` (each unit re-reads its abbreviations; quadratic in the
worst case, bounded in memory).

**Limits found:** the Due's `analogWrite` PWM is 1004 Hz, not 1000 (the core's prescaler rounding, as on the chip);
`SerialUSB` (B4); local variables are as good as gcc's location lists (a dropped member shows `<optimized out>`).

## 9. The name (2026-12-11)

**In plain words.** The emulator outgrew the Nano: five boards, two architectures. It is now **arduinoEmu**
everywhere a reader or a program meets the name.

| Where | Name |
|---|---|
| Product, prose, logo | arduinoEmu |
| Repository and folder | `solariun/arduinoEmu`, `arduinoEmu/` |
| Binary, library, namespace, headers | `arduinoemu`, `libarduinoemu.a`, `namespace arduinoemu`, `#include "arduinoemu/machine.h"` |
| Header guards, environment | `ARDUINOEMU_*`, `ARDUINOEMU_SHOTS` |

| Decision | Why | Rejected |
|---|---|---|
| **N1** Rename everything, the C++ API included | one name to search for; the library is one day old, so no user's code breaks | keep `namespace nanoemu` (two names for one thing) |
| **N2** Commands, files and identifiers are lower case; the product name is camel case | Unix commands and C++ identifiers are lower case (snake_case rule); "arduinoEmu" is how Gustavo writes it | `ArduinoEmu` binary (needs the shift key on every run) |
| **N3** The prebuilt AVR firmware keeps printing `nanoemu demo`, `nanoemu Mega example`, `nanoemu asm self-test` | the demo and Mega images were built with a native avr-gcc 14.2 that is not on this machine, and asmtest needs avra; rebuilding them with Arduino's avr-gcc 7.3 would change the AVR baseline proved byte-identical in §8.5. Their sources keep the same strings so source and image agree | rebuilding the images with another compiler; editing strings inside the binaries |
| **N4** History keeps the old name | the changelog and the atomicx2 spec record what was true then | rewriting history |


## 10. edb: a gdb-like debugger on the shared core (approved by Gustavo 2026-12-12: CLI + DAP + RSP, name `edb`)

**In plain words.** Today the TUI is the only way to debug: everything a debugger does (load the symbols, set a
breakpoint at `file:line`, step a source line, show the variables in scope) lives in `src/debugger.h`, next to the
drawing code. `edb` is a second way in, with no screen: a command line with gdb's commands, and two protocols so
IDEs can drive it. VS Code talks to it directly (Debug Adapter Protocol, DAP), and gdb, CLion or Eclipse talk to
it as a remote target (GDB Remote Serial Protocol, RSP). To make "change the core once, both inherit it" true,
the debugging logic moves out of the TUI into the library as one class, `Session`. The TUI and the three edb front
ends become thin layers on top of it.

Gustavo's request (2026-12-12): "now I need a gdb like interface, so IDEs and also developers can also use it as
such enabled by edb command, with all the necessary commmands for example visual studio code can parse and use as
such a headless way to run our cores, the code must share the same core, alike an api, in a way that if we change
the core, both the ui and the edb will automatically henrit the changes, the core must be a shared API. Also add
documents and examples on how can we configure VSCODE to use it natevely for all board types".

### 10.1 Layers

```mermaid
flowchart TB
  subgraph LIB["libarduinoemu (include/arduinoemu/, shared by every program)"]
    M["Machine (exists)<br/>Avr, arm::Cpu + SAMD21 / SAM3X8E<br/>+ new: registers by number"]
    D["DebugInfo, dwarf (exist)<br/>+ new: full CFI unwind (backtrace)"]
    S["Session (new)<br/>firmware + symbols, breakpoints by spec,<br/>run / step / next / finish, stop reasons,<br/>stack frames, variables, registers,<br/>memory, watchpoints, pins, ADC, serial"]
    M --> S
    D --> S
  end
  S --> TUI["arduinoemu (TUI)<br/>Debugger draws a Session"]
  S --> CLI["edb (command line)<br/>gdb commands, -x script, -batch"]
  S --> DAP["edb --dap<br/>Debug Adapter Protocol on stdio"]
  S --> RSP["GdbServer: edb --gdb :PORT<br/>and arduinoemu --gdb :PORT (TUI)<br/>GDB Remote Serial Protocol"]
  DAP --> VSC["VS Code (any board, no gdb needed)"]
  RSP --> GDB["arm-none-eabi-gdb / avr-gdb<br/>VS Code cppdbg or cortex-debug, CLion, Eclipse"]
```

Every front end only calls `Session`. A fix or feature in `Machine`, `dwarf` or `Session` reaches the TUI and all
of edb with no change in them. The TUI's own checks (143 today) must pass unchanged after it moves onto `Session`:
that is the proof the move kept its behaviour.

### 10.2 The Session API (as built: `include/arduinoemu/session.h`)

In plain words: a `Session` is one board with its firmware and debugger state. A front end asks it to start a run,
then gives it slices of time (`advance`) until it says "stopped, and here is why". Everything else is questions
(where am I, what are the variables) and small actions (set a breakpoint, write a variable, drive a pin).

```mermaid
stateDiagram-v2
  [*] --> Stopped: load() (reason Entry, at the reset vector)
  Stopped --> Running: start(RUN_CONTINUE / STEP_LINE / NEXT_LINE / FINISH / STEP_INSN / NEXT_INSN / UNTIL)
  Running --> Running: advance(cycles) returns false (slice used up)
  Running --> Stopped: advance() returns true, StopInfo{Breakpoint | Step | Watchpoint | Fault}
  Running --> Stopped: pause() or request_pause() (any thread), StopInfo{Pause}
  Stopped --> Stopped: backtrace, scopes, evaluate, assign, read/write memory, breakpoints, pins
```

```cpp
namespace arduinoemu {
enum class StopReason { None, Breakpoint, Step, Watchpoint, Pause, Fault, Entry };
struct StopInfo { StopReason reason; uint32_t pc; int id; std::string text; };
struct Breakpoint { int id; std::string spec, cond; uint32_t addr; bool resolved, enabled, temp; uint32_t hits, ignore; std::string error; };
struct Watchpoint { int id; std::string expr; uint32_t addr, size; std::vector<uint8_t> old; bool enabled; uint32_t hits; };
struct StackFrame { int level; uint32_t pc, cfa; std::string function, file; int line; dwarf::Machine regs; uint32_t lookup_pc; };
struct VarItem;    // a variable, member, element or expression result: bytes + DWARF type, or a plain number
struct VarGroup;   // FUNCTION / INLINED (innermost first, parameters first), STATICS, GLOBALS, CORE

class Session {
public:
    Session(Board b = BOARD_NANO, const Options &o = Options());
    std::unique_ptr<Machine> m;  DebugInfo dbg;  std::string fw_path;  std::vector<std::string> src_dirs;
    bool load(const std::string &path, std::string &err, std::string *info = 0);   // stops at the reset vector
    bool switch_board(Board b, std::string &err, bool reload = true);
    void restart();
    // breakpoints: "loop", "zero.ino:48", "48", "0x21C0"; a pending one resolves when firmware loads
    int  add_breakpoint(const std::string &spec, std::string &err, const std::string &cond = "", bool temp = false);
    bool remove_breakpoint(int id);  void clear_breakpoints();  bool enable_breakpoint(int id, bool on);
    int  add_watchpoint(const std::string &expr, int frame, std::string &err);   // stops when a write changes it
    int  add_watch_address(uint32_t addr, uint32_t size, std::string &err);    // gdb Z2
    // running
    enum RunKind { RUN_CONTINUE, RUN_STEP_LINE, RUN_NEXT_LINE, RUN_FINISH, RUN_STEP_INSN, RUN_NEXT_INSN, RUN_UNTIL };
    bool start(RunKind k, std::string &err, uint32_t addr = 0, int frame = 0);
    bool advance(uint64_t cycles, StopInfo &stop);      // true: stopped
    void request_pause();  void pause();  StopInfo last_stop;
    std::function<void(const StopInfo &)> on_stop;     // every stop, whoever caused it (TUI + GDB server)
    // inspection
    std::vector<StackFrame> backtrace(int max_frames = MAX_FRAMES) const;
    std::vector<VarGroup> scopes(int frame, bool core = false);
    std::vector<VarItem> children(const VarItem &v);
    bool evaluate(const std::string &expr, int frame, VarItem &out, std::string &err);   // C expressions, $reg
    bool assign(const std::string &lhs, const std::string &rhs, int frame, std::string &err);
    std::string value_text(const VarItem &v);  std::string type_text(const VarItem &v) const;
    bool read_target(uint32_t addr, size_t n, std::vector<uint8_t> &out) const;   // gdb's address space (E9)
    bool write_target(uint32_t addr, const std::vector<uint8_t> &bytes);          // flash writes patch the image
    std::string disassemble_one(uint32_t addr, int &len) const;
    MemInfo mem_info() const;
    // board I/O (what the TUI does with the mouse)
    void drive_pin(int pin, int level);  void set_adc(int ch, int value);
    void serial_in(const std::string &s);  std::string serial_out();
};
// Machine gained registers by number: reg_count(), reg_info(i) {name, bits}, reg(i), set_reg(i, v), halt().
}
```

On top of `Session` (all in the library, so any program can serve the protocols):

| Class | File | What |
|---|---|---|
| `Commands` | `commands.h/.cpp` | gdb's command language: one line in, gdb's text out. edb's prompt, the DAP Debug Console and gdb's `monitor` all run it |
| `DapServer` | `dap_server.h/.cpp` | the Debug Adapter Protocol on two file descriptors (edb: stdin/stdout) |
| `GdbServer` | `gdb_server.h/.cpp` | the GDB remote protocol on TCP; `run()` for edb, `service()` for the TUI's loop |
| `json::Value`, `json::parse` | `json.h/.cpp` | the DAP's JSON, bounded (64 levels, 16 MiB) |

### 10.3 The protocols: what and why

| Front end | Who uses it | Board coverage | Needs on the user's machine |
|---|---|---|---|
| **edb (CLI)** | developers in a terminal, scripts, CI (`edb -batch -x cmds.gdb fw.elf`) | all 5 | nothing |
| **edb --dap** | VS Code natively; also Neovim (nvim-dap), Emacs (dape), Zed, Helix | all 5 | VS Code + the tiny `vscode/edb` folder (no JavaScript, no npm) |
| **edb --gdb :3333** | real gdb, VS Code cppdbg / cortex-debug, CLion, Eclipse | all 5 | arm-none-eabi-gdb (ships with the Arduino ARM cores; found here at 8.0.50) or avr-gdb (not shipped by Arduino; Homebrew tap osx-cross/avr, apt `gdb-avr`) |

Recommendation: all three, built in this order: `Session` (and the TUI moved onto it), CLI, DAP, RSP. The CLI is
also the DAP debug console: what you type in VS Code's Debug Console runs as an edb command.

| Decision | Why | Rejected |
|---|---|---|
| **E1** The debugging logic moves into the library as `Session`; TUI and edb only call it | Gustavo: "if we change the core, both the ui and the edb will automatically henrit the changes" | edb with its own copy of the breakpoint / step / variable code (two copies drift); edb driving the TUI's `Debugger` class (drags the screen code into a headless tool) |
| **E2** DAP for VS Code | VS Code's own protocol: breakpoints, stepping, variables, watch, hover, memory view, disassembly, all boards, no gdb to install | only RSP (AVR users need an avr-gdb that Arduino does not ship); a TypeScript extension that wraps edb (npm, node, a build step: a dependency) |
| **E3** RSP as well | any gdb-based IDE works, and gdb's own command set for those who want the real thing | GDB/MI emulation (edb pretending to be gdb: hundreds of commands and per-version quirks the IDEs rely on) |
| **E4** The VS Code side is one `package.json` that registers the debug type `edb` and runs `edb --dap` | no code, nothing to build; `make vscode` links it into `~/.vscode/extensions` | publishing to the Marketplace (account, signing; can come later) |
| **E5** One thread in the debugger's view | atomicx threads, FreeRTOS tasks are the firmware's business; the CPU has one | showing RTOS threads (later, per-RTOS awareness) |
| **E6** edb listens on 127.0.0.1 only unless `--gdb 0.0.0.0:PORT` is given | RSP can write any memory and register: it must not be open to the network by default | binding all interfaces |
| **E7** Serial: firmware output becomes DAP `output` events (and a CLI pane); input via `serial "text"` | the console UART is how sketches talk | a separate PTY only (still available: `--pty`) |
| **E8** The TUI serves the GDB remote protocol too: `arduinoemu --gdb [HOST:]PORT FW` and the Run menu's "GDB server" toggle. While gdb is attached, gdb and the TUI drive the same `Session`: a stop from either shows in both, and the screens keep updating | Gustavo, 2026-12-12: "if we are going to also add the remotre gdb like server please enable also at the UI"; one server class (`GdbServer`) serves edb and the TUI, so both inherit its changes | an RSP server in edb only |

### 10.4 edb commands (gdb names, so gdb users need nothing new)

| Group | Commands |
|---|---|
| Files | `file FW.elf`, `board nano\|mega\|attiny2313\|zero\|due`, `reload` |
| Breakpoints | `break SPEC [if COND]`, `tbreak`, `delete [N]`, `disable/enable N`, `info breakpoints`, `watch VAR`, `rwatch`/`awatch` (refused: writes only, stated) |
| Running | `run`, `continue [N]`, `step`, `next`, `finish`, `stepi`, `nexti`, `until LINE`, `interrupt` (Ctrl-C), `kill`, `reset` |
| Stack | `backtrace`, `frame N`, `up`, `down`, `info frame` |
| Data | `print EXPR`, `print/x`, `display EXPR`, `set var X = V`, `ptype`, `info locals`, `info args`, `info registers [NAME]`, `x/NFU ADDR`, `info symbol ADDR`, `list [SPEC]`, `disassemble [ADDR]` |
| Board | `pin D2 0\|1\|float`, `adc A0 512`, `serial "text"`, `info pins`, `info peripherals`, `info memory` (RAM / stack / heap use) |
| Session | `source FILE`, `help [CMD]`, `quit` |

Options: `edb [--board B] [-x FILE] [-ex CMD] [-batch] [-q] [--dap] [--gdb [HOST:]PORT] [--speed X] [--max-time S] [-S DIR] [--ram/--flash/--freq as arduinoemu] [FW]`.
Also built: `start` (run to `main`), `advance`, `condition N COND`, `ignore N COUNT`, `undisplay`, `whatis`, `info line / symbol / source / display / all-registers / serial / board`, `directory DIR`, `echo`, `monitor CMD`, `set listsize / pagination / confirm` (accepted, no effect). An empty line repeats `step`, `next`, `stepi`, `nexti`, `continue`, `list`, `x`. Abbreviations as gdb's (`b`, `c`, `n`, `s`, `si`, `ni`, `fin`, `bt`, `p`, `i`, `l`, `x`, `q` ...).

### 10.5 DAP requests (as built)

| Request | What edb does |
|---|---|
| `initialize` | capabilities: configurationDone, function / conditional / hit-count / instruction / data breakpoints, hover, setVariable, setExpression, restart, disassemble, read/writeMemory, stepping granularity, terminate |
| `launch` (`attach` is the same) | `program`, `board` (switches the board), `speed`, `stopOnEntry`, `runToEntryPoint`, `sourceDirs`; loads, then sends `initialized` |
| `setBreakpoints` | per source file, matched by file name; `condition`; `hitCondition` N stops at the Nth hit; answers the line the breakpoint really sits on |
| `setFunctionBreakpoints`, `setInstructionBreakpoints` | by name / by address |
| `dataBreakpointInfo`, `setDataBreakpoints` | a variable in memory, writes only (accessTypes `write`) |
| `configurationDone` | stop on entry, or run to `runToEntryPoint` (a temporary breakpoint), or run |
| `threads` | one: the board (E5) |
| `stackTrace` | the unwound frames; `instructionPointerReference` for the Disassembly view |
| `scopes` | one per variable group (each function / inlined function, statics, the sketch's globals, the core's globals as "expensive"), then Registers and Pins |
| `variables`, `setVariable`, `setExpression` | children of structs / arrays; a register or a variable written in place |
| `evaluate` | watch and hover: an expression; Debug Console (`repl`): an expression, else an edb command; `-exec CMD` or a backtick forces the command (E13) |
| `continue`, `next`, `stepIn`, `stepOut`, `pause` | `granularity: instruction` steps one instruction (the Disassembly view) |
| `readMemory`, `writeMemory`, `disassemble` | in gdb's address space (E9); disassembly can start before the reference |
| `restart`, `disconnect`, `terminate` | reset and run again; end |

Events: `initialized`, `stopped` (reason, `hitBreakpointIds`), `continued` (a run started from the Debug Console),
`output` (the board's serial output, category `stdout`; edb's notes, `console`), `memory`, `terminated`.

### 10.6 RSP (as built)

Packets: `qSupported` (`PacketSize=4000;QStartNoAckMode+;swbreak+;hwbreak+;vContSupported+`, plus
`qXfer:features:read+` on ARM), `QStartNoAckMode`, `qXfer:features:read:target.xml` (ARM), `?`, `g`/`G`, `p`/`P`,
`m`/`M`/`X` (binary with `}` escapes), `Z0`/`Z1`/`z0`/`z1` (both are breakpoints: an emulator has no limit),
`Z2`/`z2` (write watchpoints, 1..8 bytes of SRAM), `c`, `s`, `C`, `S`, `vCont?`, `vCont;c|s|t`, `k` (reset, drop
the client), `D`, `R`, `vRun`, `qC`, `qfThreadInfo`, `qsThreadInfo`, `qAttached`, `qThreadExtraInfo`, `H`, `T`,
`qRcmd` (gdb's `monitor`: any edb command, output as `O` packets), Ctrl-C (0x03) while running. Anything else gets
the empty reply ("not supported"), as the protocol asks. Stop replies: `T05swbreak:;` for a breakpoint,
`T05watch:ADDR;` for a watchpoint, `T02` for a pause, `T0b` for a fault, with `thread:1;`.

Registers: ARM in `reg_count()` order (r0..r12, sp, lr, pc, xpsr in `org.gnu.gdb.arm.m-profile`; msp, psp,
primask, basepri, faultmask, control in `org.gnu.gdb.arm.m-system`), described by the target XML. AVR as avr-gdb
expects with no XML: r0..r31, SREG (1 byte), SP (2), PC (4, a byte address); flash at 0, SRAM at 0x800000.

```mermaid
sequenceDiagram
  participant G as arm-none-eabi-gdb
  participant R as GdbServer
  participant S as Session
  G->>R: $qSupported...#xx, $qXfer:features:read:target.xml:0,fff#xx
  R-->>G: +$PacketSize=4000;...#xx, $l<target>...#xx
  G->>R: $Z0,21c0,2#xx (break zero.ino:48)
  R->>S: add_breakpoint("0x21c0")
  G->>R: $vCont;c#xx
  R->>S: start(RUN_CONTINUE)
  Note over R,S: edb: GdbServer::run() advances in slices<br/>TUI: the TUI's loop advances, service() reads packets
  S-->>R: on_stop(StopInfo{Breakpoint})
  R-->>G: $T05swbreak:;thread:1;#xx
```

### 10.7 VS Code, every board (as built)

| File | What |
|---|---|
| `vscode/edb/package.json.in` | the extension: no code, only a manifest. It registers the debug type `edb` (adapter: `edb --dap`), the launch attributes with descriptions, five snippets (one per board), `.ino`/`.pde` as C++ and breakpoints in C, C++ and assembly files |
| `make vscode` | writes it, with the absolute path of this `edb`, to `~/.vscode/extensions/arduinoemu.edb-1.0.0/package.json` (`VSCODE_EXT=dir` for elsewhere). VS Code lists it (`code --list-extensions`) |
| `examples/.vscode/launch.json` | open `examples/` in VS Code: "edb: Nano / Mega 2560 / ATtiny2313 / Zero / Due / Blink" (the extension), and "gdb: Zero / Due" (cppdbg + arm-none-eabi-gdb) and "gdb: Nano / Mega / ATtiny2313" (cppdbg + avr-gdb) |
| `examples/.vscode/tasks.json` | the background tasks the "gdb:" configurations start first: `edb --gdb 3333 --board B FW`, ready when edb prints "waiting for gdb on" |

### 10.8 Core work done for it

| Piece | Before | Now |
|---|---|---|
| Backtrace | only the CFA rule of `.debug_frame` | every register rule (same, undefined, offset, val_offset, register; remember/restore capped at 16), the return address column from the CIE (AVR 36: 2 or 3 bytes of word address, high byte first; ARM 14: LR), ARM exception frames (EXC_RETURN, PSP, the alignment bit), avr-gcc ISRs (E11) |
| Registers | `regs_text()` for the screen | `reg_count / reg_info / reg / set_reg` on `Machine`; `halt()` stops after the current instruction |
| Source stepping | the TUI stepped instructions | step / next by the line table (a call is stepped over by a return breakpoint plus SP check; an interrupt taken in a step is run to its return; stepping into a function stops after its prologue); finish by the caller's return address and the frame's CFA |
| Stop reasons | `Machine::event` text | `StopInfo` |
| Watchpoints | write marks per SRAM byte (the watch log) | stop when a write changes the value, old and new value reported |
| Pointers on ARM | `dwarf::Machine::mem_lo/hi` were 0 on ARM: pointer targets unreadable | set to SRAM, so `*p` and `p->x` work on the Zero and the Due |

### 10.9 Decisions made while building

| Decision | Why | Rejected |
|---|---|---|
| **E9** One address space for code and data, as gdb sees it: ARM as is; AVR flash at 0, SRAM at 0x800000 (`Session::read_target / write_target`). DAP memory references use it too | avr-gdb already works so; a DAP `instructionPointerReference` (code) and a variable's `memoryReference` (data) must not collide on a Harvard chip | separate DAP references per space (a second convention for the same thing) |
| **E10** gdb `load` writes flash through `M`/`X`; no memory map, no `vFlash` | an emulator's flash is an array: patching the image is exact and simple | `qXfer:memory-map` + `vFlashErase/Write/Done` (three more packets for the same result) |
| **E11** avr-gcc 7.3 ISRs: for a function starting with `push r1; push r0; in r0,SREG; push r0`, the stack offset is counted from the code (pushes minus pops up to the PC) and the CFA corrected by the difference | its CFI leaves out the SREG push and ignores the epilogue: the backtrace showed `0x0002 in 0x0002 ()` past `__vector_1`. Measured: CFI says 16 bytes at `__vector_1+44`, the code pushes 17 | trusting the CFI (wrong frames); a fixed +3 (the CFI does record two of the three pushes) |
| **E12** One thread per front end: `poll()` on the client's descriptors, blocking while the board is stopped, a 2 ms timeout pacing real time while it runs | event-driven with no locks; the board is advanced only from one thread | a reader thread with a queue and a condition variable (locks around every `Session` call for nothing) |
| **E13** Debug Console: an expression first, else an edb command; `-exec CMD` or `` `CMD `` forces a command | typing `a0.raw` or `bt` both just work | commands only (expressions need `p`); a prefix for every command |
| **E14** gdb attaching pauses a running board; one client at a time (a second connection is closed) | gdb assumes a stopped target on connect | queueing clients |
| **E15** The TUI serves gdb from its own loop (`GdbServer::service()` beside the PTY, every ≤ 10 ms) and passes stops through `Session::on_stop` | no thread in the TUI; the screen and gdb see the same stops | a server thread with locks around the session |
| **E16** `Watches` re-reads the machine from the session in its write hook | a board switch freed the machine while the watch hook still pointed at it (found by the test suite as a crash after the TUI moved onto `Session`) | re-attaching by hand everywhere a machine changes |

### 10.10 Proof (2026-12-12)

| What | Result |
|---|---|
| `make all test`, `-Werror` | test_thumb 33/33, test_hostile 11/11, **test_edb 134/134**, **test_gdb.sh 5/5**, test_arduinoemu 143/143, api_example OK |
| TUI behaviour after moving onto `Session` | headless output byte-identical to the previous binary on 10 runs (demo, mega, tiny, zero, due, blink, with and without breakpoints) |
| `bin/test_edb` | Session on all five boards (breakpoint, backtrace, locals, step/next/finish, stepi, watchpoint, the INT0 ISR unwound into `micros ← main`), 30 CLI transcripts, JSON (11 malformed texts, 100000 nested arrays, escapes), DAP over pipes (launch with a board switch, breakpoints by file name, stack, scopes, variables, evaluate, the Debug Console, readMemory and disassemble in the AVR flash space, next, stepOut refused, pause, a malformed message survived, an oversized Content-Length closes), RSP through `feed()` (qSupported, g size, target.xml, Z0 + c + stop reply, p, monitor, m/M/X with escapes, 7 malformed packets, an endless packet dropped; AVR: g layout, flash at 0, SRAM at 0x800000) |
| `tests/test_gdb.sh` | arm-none-eabi-gdb 8.0.50 against `edb --gdb`: Zero breakpoint + `info locals`, backtrace, a watchpoint (`New value = 200`); Due `load` + breakpoint + backtrace, `monitor info board`. Skipped, not failed, without that gdb |
| By hand | the TUI with `--gdb`: arm-none-eabi-gdb set a breakpoint, continued, printed `a0`, stepped, ran `monitor`; VS Code lists the extension built by `make vscode` (`code --list-extensions`) |
| AddressSanitizer + UndefinedBehaviorSanitizer (`-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined`) | the whole `make test` above: 0 failures, no sanitizer report |

### 10.11 Code review and security review (2026-12-12)

In plain words: the gdb port is the trust boundary. Whoever connects to it controls the emulated board (by
design), but must not reach this machine: its files, its memory, or the TUI it runs in. VS Code's DAP runs over
stdio, so its client is the IDE that started edb, and `program` reading a host file is by design.

```mermaid
flowchart LR
  net["gdb client<br/>(TCP, no authentication)"] -->|"packets"| G["GdbServer"]
  G -->|"qRcmd: board commands only"| C["Commands<br/>(host_files = false)"]
  C -.->|"refused: file, source,<br/>directory, board"| H["host files / the TUI's board"]
  ide["VS Code<br/>(stdio)"] --> D["DapServer"] --> C2["Commands<br/>(host_files = true)"]
```

Two independent reviews read the new code (no proof-of-concept was run; each fix below has a test that fails
without it, unless marked).

| # | Finding | Fix | Test |
|---|---|---|---|
| S1 high | `monitor file PATH` loaded any host file as raw flash, then `m` read it back; `monitor source` echoed each line's first word | `Commands::host_files`: `file`, `source`, `directory`, `board` are refused from `qRcmd` | rsp security: monitor file / source |
| S2 | `source /dev/zero`, a FIFO or a huge file: endless read | `source` takes regular files of at most 1 MiB (`stat`) | cli: source refuses a device |
| S3 | a client that never reads froze edb or the whole TUI (`send` waited forever) | 50 waits of 100 ms, then the client is dropped | by reading (needs a stalled socket) |
| S4 | input unbounded; junk bytes erased one by one (quadratic) | `MAX_INBUF` = 4 × `MAX_PACKET`; a read cursor, one erase per call; a `#` past `MAX_PACKET` drops the client | 200000 junk bytes |
| S5 | a web page could POST `$qRcmd,...#cs` to 127.0.0.1:3333 (bytes before `$` were skipped) | a connection whose first byte is not `+ - $ ^C` is closed before anything runs | starts like HTTP |
| S6 | `monitor monitor ...` recursed without limit (stack overflow from a 16 MiB DAP message) | repeated `monitor` words are dropped in a loop | 800 deep in one packet |
| S7 | `monitor board` in the TUI skipped the TUI's own switch (a pin index past a 20-entry table) | refused from `qRcmd` (S1) | monitor board |
| S8 low | a second pending client made `poll` spin at 100 % CPU | `service()` accepts and closes it | by reading |
| S9 low | no warning on a non-loopback bind | edb's stderr and the TUI's status say "open to the network, no authentication" | by hand |
| S10 low | `p`/`P` register number cast to int (-1 passed the check) | compared as `uint32_t` | by reading (`reg()` was bounds-checked anyway) |
| S11 low | 16 MiB of `[[],[],...]` built a tree of gigabytes (copies) | `json::MAX_NODES` = 2^20, moves instead of copies | json: more values than MAX_NODES |
| S12 low | DAP `frameId` / `startFrame` / `levels` overflowed `int` (UB) | clamped in `int64_t` (`frame_of`) | ASan/UBSan run |
| S13 low | edb died by SIGPIPE when the IDE closed the pipe | `SIGPIPE` ignored in `main` | by hand |
| R1 | an ISR with locals (a frame, or -O0) unwound to garbage: E11 counted pushes only, the CFI already counts the frame | when the ISR writes SPL/SPH, only the SREG push is missing, between the frame set-up and release (E17) | `tests/isr_frame/` -Og and -O0: 4 checks fail before |
| R2 | a send failing inside `process()` emptied `inbuf`, then `erase(0, pos)` threw | `erase(0, min(pos, size))`, and a drop counter around `packet()` | by reading |
| R3 | `Z0` answered OK from a stale map after `monitor delete` / the TUI cleared breakpoints: the target never stopped | the map entry counts only if the Session still has the breakpoint | by reading |
| R4 | a second `Z2` on the same address leaked the first watchpoint | the old one is removed first | by reading |
| R5 | ARM: frames above a handler of a PSP thread were read on MSP | PSP for every EXC_RETURN with the PSP bit | by reading (no RTOS example) |
| R6 | `sizeof` matched as a prefix (`sizeofBuf`) | must end at a non-identifier character | by reading |
| R7 | a Ctrl-C typed at the prompt paused the next run | cleared at the start of each run | by hand |
| R8 | a blank line in `source` / `-x` repeated the previous command | blank lines are skipped in scripts | by reading |
| R9 | `D` left the target halted (the protocol says it resumes); `"\ud800\u0041"` lost the `A`; DAP data breakpoints and `setVariable` on registers used frame 0 | detach removes gdb's breakpoints and resumes; the second escape is kept; an outer frame's variable gets the `dataId` `@FRAME:expr`; registers are written in frame 0 only | dap outer: the ISR's `buf[0]` watched from `leaf` (4 checks); the rest by reading |
| R10 | found while testing S6: `detail::strf` cut every text at 1023 bytes | formatted again at its exact size | 800 deep in one packet |

**E21** (2026-12-12). A gdb front end in VS Code (cppdbg) starts `edb --gdb` itself through `debugServerPath` and
ends it with the session; the ready line "waiting for gdb on" is on stderr. Rejected: a background preLaunchTask
(VS Code judges it by the whole workspace's error markers and leaves the server running); a new edb option to
fork once listening (a change to edb for what the IDE already offers).

**E20** (2026-12-12). A pointer (or reference) to a struct or union with members expands to the members of
`*pointer`, one level per expansion, as VS Code shows it with gdb; a null pointer, a pointer whose bytes are not
known, a pointer to a scalar (`char *` stays a string) or to an object larger than `MAX_READ` does not expand.
Rejected: a single child `*this` holding the object (one more click for the common case).

**E19** (2026-12-12). Name lookup order: the scope's locals and parameters, then the members of `*this` (when the
function has a `this`), then the statics of the functions in scope, then globals, then ELF symbols. Members of a
base class are not searched (a `DW_TAG_inheritance` member is skipped; `this->Base::x` is not parsed either).
Rejected: showing the members of `*this` as their own group in the Variables pane (`this` expands to them).

**E18** (2026-12-12). A function name with no symbol resolves to the lowest start address of its inlined copies
(`DW_TAG_inlined_subroutine`), so `break setup` works in an -Os sketch. gdb sets one location per copy; edb's
breakpoint has one address, so with several copies only the first in flash stops (a sketch's `setup` and `loop`
have one). The frame is still shown as the outer function (`main () at demo.ino:9`): inlined functions are not
separate frames (§10.12). Rejected: one breakpoint per copy (a change to `Breakpoint` and every front end, for
functions that are rarely inlined twice).

**E17** (from R1). avr-gcc's CFI for an ISR records the frame set-up (`in r28,SPL` ... `out SPL`) but not the
SREG push. So in an ISR that writes SP, the correction is the prologue's missing pushes (measured: the CFA after
the 3 pushes against the CFA at entry), applied between the last SP write of the set-up and the first of the
release; elsewhere the CFI's answer is used. Rejected: counting `sbiw`/`subi` on r28:r29 too (several forms, and
the CFI already has the number).

### 10.12 Limits and open questions

- The binary name `edb` is also the name of a Linux x86 debugger (edb-debugger, `/usr/bin/edb`). Installing ours
  to `/usr/local/bin` would shadow or be shadowed by it. Proposal: keep `edb` (Gustavo's name), say so in the
  README.
- Reverse execution (`stepBack`, `reverse-step`) is not planned.
- `rwatch`/`awatch` (read watchpoints) are refused: the models mark writes only.
- Not checked: VS Code's own windows driving edb (the adapter is proved by the DAP transcripts and VS Code accepts
  the extension; the README has no screenshots yet); avr-gdb (not installed here: the AVR side of the RSP is proved
  by the packet tests only); Linux.
- gdb uses the all-stop protocol: if the TUI resumes the board while gdb believes it is stopped, gdb is not told;
  the next stop gdb waits for is reported normally.
- `break FUNCTION` stops at the function's first address, before an -O0 prologue has stored the arguments, so
  `b` shows a stale value there (correct one `next` later); gdb places it after the prologue. Not changed here.
- Inlined functions are not separate frames (gdb shows them as frames); `finish` does not print the return value;
  DAP `logMessage` (logpoints) is ignored; EEPROM is not readable through gdb or DAP (`info peripherals` shows it).


## 11. Blue Pill (STM32F103C8) (asked by Gustavo 2026-12-14: "add also compatibility to stm32", option B "atomicx2 + arduinoEmu emulates it", board "bluepill"; design and download approved: "Approve both")

**In plain words.** A sixth board: the "Blue Pill", a cheap board with an STM32F103C8, a Cortex-M3 like the Due's
chip. The emulator's ARM core already ran every Cortex-M3 instruction, so the work was a new *chip model*: the
STM32's own peripherals (clock control, GPIO, serial ports, timers, ADC, external interrupts) as the official
STM32 Arduino core drives them, plus the board in the UI, edb and VS Code. Firmware is built with the official
core, unmodified (D3). Bringing it up found three bugs in the shared ARM core, fixed for every ARM board (11.4).

```mermaid
flowchart TB
  subgraph lib["libarduinoemu (shared)"]
    CPU["arm::Cpu: ARMv7-M, NVIC, SysTick<br/>+ DWT cycle counter (S6), bit-band (S8),<br/>Bus::sync before each access (S10)"]
    AM["ArmMachine: run loop, pins, store"]
    SAMD["Samd21 (Zero)"]
    SAM["Sam3x (Due)"]
    STM["Stm32f1 (Blue Pill):<br/>RCC, FLASH, GPIOA..C, AFIO, EXTI,<br/>USART1..3, TIM1..4, ADC1/2"]
  end
  CPU --> AM
  AM --> SAMD
  AM --> SAM
  AM --> STM
  STM --> UI["TUI: Blue Pill picture (S5)"]
  STM --> EDB["edb / DAP / gdb RSP: no change, the board is one more Machine"]
```

### 11.1 The board

| Board | `--mcu` | Chip | Core | Clock | Flash | SRAM | Pins | Serial console |
|---|---|---|---|---|---|---|---|---|
| Blue Pill | `bluepill`, `stm32f103`, `stm32f103c8` | STM32F103C8 | Cortex-M3 (ARMv7-M), 43 IRQs, 16 levels | 72 MHz (8 MHz HSE × 9; APB1 /2, APB2 /1, ADC /6) | 64 KB at 0x0800_0000 | 20 KB at 0x2000_0000 | 35, below; LED on PC13, lit when low | `Serial` = USART1 on PA9 (TX) / PA10 (RX); USART2 (PA2/PA3), USART3 (PB10/PB11) |

Arduino pin numbers, read from the core's variant (`variant_PILL_F103Cx.h`, STM32duino 3.1.0), not assumed:

| Arduino pins | Port pins |
|---|---|
| 0..16 | PB9, PB8, PB7, PB6, PB5, PB4, PB3, PA15, PA12, PA11, PA10, PA9, PA8, PB15, PB14, PB13, PB12 |
| 17..19 | PC13 (LED), PC14, PC15 |
| 20..29 = A0..A9 | PA0..PA7, PB0, PB1 |
| 30..34 | PB10, PB11, PB2, PA13, PA14 |

Firmware: `arduino-cli compile --fqbn STMicroelectronics:stm32:GenF1:pnum=BLUEPILL_F103C8,dbg=enable_sym` (S9). An
ARM `.elf` with a load at 0x0800_0000 selects the Blue Pill (S4); a `.bin` needs `--mcu bluepill`.

### 11.2 What is emulated (Reference: RM0008 rev 21, STM32F103x8 datasheet)

| Block | Model |
|---|---|
| CPU, exceptions | the Due's: full ARMv7-M, NVIC (43 IRQs on this chip, 16 levels), SysTick, BASEPRI, MSP/PSP, WFI/WFE |
| RCC | HSE/HSI/PLL/LSE/LSI "ready" bits follow their "on" bits at once; `CFGR.SWS` follows `SW`; `CSR` reset flags. PCLK1/PCLK2 and the ADC clock come from the `CFGR` prescalers applied to the emulated core clock (S3); timers run at ×2 when their APB is divided; peripheral enables kept |
| FLASH | `ACR` (latency, prefetch) kept; no wait states modelled (as on the Due) |
| GPIO A/B/C | `CRL`/`CRH` modes (input floating / pull-up / pull-down / analog, output push-pull / open-drain, alternate function), `IDR`, `ODR`, `BSRR`, `BRR`, `LCKR`; a floating input keeps its last level; pin view and pin log as the other boards |
| AFIO, EXTI | `MAPR` remaps of USART1 and TIM1..4, `EXTICR` pin selection, rising/falling triggers, `PR`, `SWIER`; IRQs EXTI0..4, EXTI9_5, EXTI15_10 (`attachInterrupt`) |
| USART1..3 | `SR`/`DR`/`BRR`/`CR1..3`: TXE/TC/RXNE/ORE flags and interrupts, bit-accurate TX waveform on the pin (TxShift), RX from the console; a bit lasts `BRR` cycles of the USART's own bus clock |
| TIM1..4 | prescaler, auto-reload with preload (shadow `PSC`/`ARR`/`CCR`), up/down/centre-aligned counting, `UG`, `UDIS`/`URS`, one-pulse, update and capture/compare interrupts (TIM1's split), output-compare modes and PWM mode 1/2 on their pins (`analogWrite`), `CCxE`/`CCxP`, TIM1 `BDTR.MOE` and complementary outputs |
| ADC1/2 | `SWSTART` or a second `ADON`, `CAL`/`RSTCAL` self-clearing, scan and continuous modes, sample times, 12-bit from the UI voltages, EOC flag and interrupt `ADC1_2`; channel 16 (temperature) and 17 (Vrefint) give fixed plausible values |
| SysTick, DWT, bit-band | millis/micros/delay as the core uses them; `DWT.CYCCNT` counts core cycles once `DEMCR.TRCENA` and `DWT_CTRL.CYCCNTENA` are set (S6); SRAM and peripheral bit-band aliases (S8) |
| Identity | `F_SIZE` = 64 KB, a fixed unique ID, `DBGMCU_IDCODE` 0x20036410 (F103 medium density, rev. X) |

**Not emulated (stated in README "Boards"):** USB (no host: `SerialUSB`/USB CDC not carried, as B4), SPI/I2C
devices (registers accept traffic, reads 0xFF), DMA, RTC alarms and backup domain beyond keeping writes, CAN, IWDG
/WWDG resets, flash writes from firmware (so the core's flash-emulated `EEPROM` library does not persist),
cycle-exact timing (as §8.2).

STM32duino's `analogRead` maps 12 bits to 10 as `((v + 1) >> 2) - 1`, so half scale reads 511, not 512 as on the
Arduino cores; the emulator gives the 12-bit value the hardware gives.

### 11.3 Decisions

| Decision | Why | Rejected |
|---|---|---|
| **S1** The official STM32duino core (`STMicroelectronics:stm32` 3.1.0, Board Manager) | maintained, HAL-based, what an Arduino user installs for an STM32 today; arduino-cli installs it like the other cores | Roger Clark's libmaple core (`Arduino_STM32`): not in the Board Manager, manual install, no longer the default |
| **S2** Blue Pill (F103C8, Cortex-M3) | Gustavo's choice; reuses the ARMv7-M core as it is | Black Pill / Nucleo (Cortex-M4F): needs the FPU and DSP instructions the core does not have |
| **S3** The emulated clock is the board's 72 MHz (or `--freq`); PCLK1/PCLK2 follow the firmware's `CFGR` prescalers | baud rates and timer rates depend on the bus clocks (USART1 is on APB2 at 72 MHz, USART2/3 on APB1 at 36 MHz, timers ×2 when APB1 is divided); the speed of the run stays a user setting | deriving the core clock from the PLL registers (a firmware that runs on HSI would silently change the simulated speed) |
| **S4** A load at 0x0800_0000 is the Blue Pill | the STM32 flash alias is unique among the boards | needing `--mcu` |
| **S5** A Blue Pill picture in the TUI: the board with its two 20-pin rows as printed, PC13 LED | the user sees the pins as printed on the board, as with the Zero | reusing another board's layout (the Due uses the Mega's; the Blue Pill's pin names match no Arduino board) |
| **S6** `DWT.CYCCNT` in the shared core (also visible on the Due) | STM32duino calls `dwt_init()` at start and spins on `CYCCNT` in `delayMicroseconds`: required, not optional | modelling it in the STM32 chip only (the Due's core has the same register) |
| **S7** Unknown STM32 registers keep what is written (`store`), as on the other ARM chips; a register the core polls is modelled explicitly | a polled bit that never becomes ready hangs the firmware where the debugger shows it, which is how missing models are found | answering every read with "ready" (hides missing models) |
| **S8** Bit-band aliases (0x2200_0000 → SRAM, 0x4200_0000 → peripherals) in the shared ARMv7-M core: a read gives one bit of the target word, a write is a read-modify-write of it | the F1 HAL turns the PLL and HSI on through bit-band (`RCC_CR_PLLON_BB`); without it `SystemClock_Config` ends in `Error_Handler` | per-chip aliases (bit-band is a Cortex-M3 core feature, the Due has it too) |
| **S9** Blue Pill firmware is built with `dbg=enable_sym` (the core's "Debug symbols" menu: `-g`) | the Arduino cores always pass `-g`; STM32duino only from this menu, and without it edb, gdb and the TUI have no source lines or variables ("0 lines") | `--optimize-for-debug` (changes the code as well, -Og); stripping nothing and asking the user to add the menu option |
| **S10** The core gives the bus its cycle count right before each peripheral read, write and service (`arm::Bus::sync`); `ArmMachine` keeps `Machine::cycles` from it | inside `run_until` the machine's copy of the clock was the run's start: a byte, a timer or an ADC conversion the firmware started mid-run started in the past, so STM32duino (one byte per `HAL_UART_Transmit_IT`, then TC) sent 10× the line rate, and the Zero and Due did so in their first run | reading `cpu.cycles` in every chip model (three models, dozens of places, easy to miss one); short run slices (hides it, costs speed) |

### 11.4 Bugs found in the shared ARM core (fixed for the Zero and the Due too)

| Bug | Seen as | Fix | Test (fails before, passes after) |
|---|---|---|---|
| No bit-band | Blue Pill stuck in `SystemClock_Config` | S8 | `Blue Pill: PLLON through its bit-band alias`; `an SRAM bit-band alias` |
| TBB/TBH with `Rn = PC` used a word-aligned base | HardFault at 0x0800_3AF2: a `switch` jump table whose `tbb` sits at an address of 2 mod 4 jumped to the wrong case | the base is the instruction + 4, not aligned (ARMv7-M ARM A7.7.185) | `test_thumb`: `tbb at 2 mod 4`, `tbh at 2 mod 4` |
| Stale clock inside a run | serial output 10× the baud; TX pin at an impossible duty | S10 | `Blue Pill: a byte written in the middle of a run takes its whole frame` |

### 11.5 Proof

| What | Result |
|---|---|
| `examples/bluepill/` (built with the core, S9) | "ready", echo, `millis()`, `analogRead` (511 at half scale), PWM 1000 Hz at 25 % on PA8, PC13 blinks, `attachInterrupt` on PB12, `.bin` runs like the `.elf`; 2 s simulated in 0.5 s |
| `tests/test_arduinoemu.cpp` | the shared ARM board test runs on the Blue Pill (pins from a table); DWT, bit-band, RCC, TIM4 update timing, USART1 baud from BRR, S10; board menu and picture; a struct local at a breakpoint |
| `bin/test_edb` | breakpoint on `analogRead` (a C function in the core), backtrace to `main`, watchpoint on a global |
| `tests/test_gdb.sh` | `info locals`, `bt`, `monitor info board` with arm-none-eabi-gdb (the Arduino 7-2017q4 gdb and STM32duino's 15.2 both work); lldb by hand: breakpoint, `frame variable`, backtrace to `Reset_Handler` |
| atomicx2 | `make test_emu`: Nano, Mega, Zero, Due, Blue Pill PASS (6 threads each; the Blue Pill at the same line rate as the others) |
| Sanitizers | the whole suite under `-fsanitize=address,undefined`: no report |

### 11.6 Code review and security review (independent reviewer; the guest firmware is untrusted)

How it was checked: a fuzzer under ASan/UBSan made 4000 random writes per seed (values biased to 0, 1, 0xFFFF,
0xFFFFFFFF, 31, 32, 63; byte, halfword and word stores, some through bit-band) to every STM32 block, DWT and DEMCR,
each followed by a run with a hang alarm; and a sweep of both bit-band alias ranges end to end.

| Finding | Kind | Outcome |
|---|---|---|
| ADC channel 21..31 (SQx is 5 bits) shifted `SMPR1` by 33..63: undefined behaviour, reached by a hostile firmware | security, confirmed | **fixed**: channels above 17 have no sample-time field (0); test `ADC channel 31 converts to 0, no fault` (fails under UBSan before) |
| A new APB prescaler in `RCC_CFGR` did not reach a running timer until its next update | correctness | **fixed**: the count is kept and the timer re-based on the new clock; test `a new APB1 prescaler slows a running TIM4 at once` (fails before) |
| Centre-aligned timers load their shadows (ARR, CCR, PSC) at underflow only; RM0008 loads them at overflow too (RCR = 0) | correctness | **limit, kept**: a preloaded duty change takes effect up to half a period late; loading ARR mid-period needs the counter re-based at the top, a larger change than its effect; STM32duino does not use centre-aligned mode |
| `ArmMachine::store` (unmodelled registers) grows by one entry per distinct address a firmware writes | robustness, not from this change (Zero and Due too) | **open**: follow-up, not done here |

Checked with nothing found: `ARR = 0` (period 0 guarded, no event), `PSC = 0xFFFF` (divider at most 8 × 65536, never 0),
`BRR` 0 or < 16 (no waveform, no division), every lookup indexed by a guest field (EXTICR, CNF, OC modes, AFIO remaps,
PPRE/HPRE/ADCPRE) in bounds, every event strictly in the future (no `service()` loop), bit-band address math (no
overflow, one level of recursion), the DWT range, the TBB/TBH base, and S10 on the Zero and Due (pin log times stay
in order).
