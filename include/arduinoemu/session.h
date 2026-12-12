// arduinoEmu - a debugging session: one board, its firmware and symbols, breakpoints, watchpoints, run control
// (continue, step / next / finish by source line, step by instruction), the call stack, variables and C-like
// expressions. Every debugger front end drives a Session: the TUI (arduinoemu), edb's command line, its Debug
// Adapter Protocol server (VS Code) and the GDB remote protocol server. A change here reaches all of them.
//
// Running is in slices: start(kind) begins a run, advance(cycles) runs at most that many CPU cycles and says
// whether the machine stopped (and why). A front end calls advance() from its own loop, between reading its
// input, so a pause request is seen within one slice. request_pause() may be called from another thread.
// SPDX-License-Identifier: MIT
#ifndef ARDUINOEMU_SESSION_H
#define ARDUINOEMU_SESSION_H

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "arduinoemu/debug_info.h"
#include "arduinoemu/dwarf.h"
#include "arduinoemu/machine.h"

namespace arduinoemu {

enum class StopReason { None, Breakpoint, Step, Watchpoint, Pause, Fault, Entry };
const char *stop_reason_name(StopReason r);   // "breakpoint", "step", ...

struct StopInfo {
    StopReason reason = StopReason::None;
    uint32_t pc = 0;
    int id = -1;                  // the breakpoint or watchpoint that stopped it (-1: none)
    std::string text;             // one line for a person: "breakpoint 1 at 0x0230 loop() demo.ino:42"
};

struct Breakpoint {
    int id = 0;
    std::string spec;             // as given: "loop", "demo.ino:42", "0x230"
    std::string cond;             // stop only when this expression is non-zero ("" = always)
    uint32_t addr = 0;
    bool resolved = false, enabled = true, temp = false;
    uint32_t hits = 0, ignore = 0;   // ignore: hits to pass before stopping
    std::string error;            // why it did not resolve
};

struct Watchpoint {
    int id = 0;
    std::string expr;
    uint32_t addr = 0, size = 0;  // data addresses
    std::vector<uint8_t> old;     // the value before the last write
    bool enabled = true;
    uint32_t hits = 0;
};

// One frame of the call stack. Frame 0 is where the CPU is; frame n + 1 called frame n.
struct StackFrame {
    int level = 0;
    uint32_t pc = 0;              // frame 0: the PC; outer frames: the return address
    uint32_t cfa = 0;             // the canonical frame address (SP at the call), 0 when unknown
    std::string function;         // "loop", "Uart::IrqHandler" (or "0x1A2" without symbols)
    std::string file;             // source file (full path as compiled), "" without line information
    int line = 0;
    dwarf::Machine regs;          // the frame's registers (callee-saved ones restored), for its variables
    uint32_t lookup_pc = 0;       // the address whose debug information applies (pc - 1 for outer frames)
};

// A variable, a struct member, an array element or an expression's result
struct VarItem {
    std::string key;              // stable across stops: "v:<scope>:<name>", "g:<owner>:<name>", parent + "/" + member
    std::string name;
    std::string ident;            // the bare name to watch it by ("step" for "loop()::step"), "" for members
    int type = -1;                // DWARF type (-1: a plain number, see num)
    int bit_size = 0;             // a bit field member: its width (fixed holds the value)
    bool param = false;           // a function's parameter
    std::vector<uint8_t> bytes, known;   // known: per byte, 0 where the location gave nothing (empty: all known)
    bool ok = true;
    std::string why;              // when !ok: "optimized out", ...
    std::string where;            // "@2000013C", "r24", ""
    bool lval_mem = false;        // writable memory at addr
    uint32_t addr = 0;
    int lval_reg = -1;            // held in registers from this one (frame 0 only)
    int frame = 0;
    std::string fixed;            // a value already formatted (bit fields, plain numbers)
    bool is_float = false;        // type < 0: num / fnum
    int64_t num = 0;
    double fnum = 0;
};

struct VarGroup {
    enum Kind { FUNCTION, INLINED, STATICS, GLOBALS, CORE };
    Kind kind = FUNCTION;
    std::string key, title, function;
    uint32_t call_line = 0;       // INLINED: the line it was inlined at
    std::vector<VarItem> vars;
    int count = 0;                // CORE without `core`: how many globals it holds (vars left empty)
};

// SRAM use: .data, .bss, the heap and the stack (from the .elf's sections and marks when it has them)
struct MemInfo {
    int sram, data, bss, heap, stack, peak, used, avail;
    uint32_t data_lo, data_hi, bss_lo, bss_hi, heap_lo, heap_hi, sp;
    bool symbols;
};

class Session {
public:
    explicit Session(Board b = BOARD_NANO, const Options &o = Options());
    Session(const Session &) = delete;
    Session &operator=(const Session &) = delete;

    std::unique_ptr<Machine> m;   // replaced by switch_board(): keep a reference to the pointer, not the machine
    DebugInfo dbg;
    Options mopts;                // --ram / --flash (the Nano), --freq (the AVR boards)
    std::string fw_path;
    int fw_size = 0;
    std::vector<std::string> src_dirs;   // extra directories for source files (-S)
    Machine &machine() { return *m; }
    const Machine &machine() const { return *m; }

    // ---- firmware
    // Loads .elf / .hex / .bin, resets the board (hard), reads symbols and lines from the .elf (or the .elf next
    // to a .hex / .bin), resolves the breakpoints again. info: ", 120 symbols, 300 lines" for a message.
    bool load(const std::string &path, std::string &err, std::string *info = 0);
    // A fresh machine of another board, the firmware loaded again; watchpoints are dropped
    bool switch_board(Board b, std::string &err, bool reload = true);
    void restart();               // hard reset, keeps the breakpoints, stopped at the reset vector

    // ---- breakpoints (ids are shared with watchpoints, as in gdb)
    std::vector<Breakpoint> bps;
    std::vector<Watchpoint> wps;
    int add_breakpoint(const std::string &spec, std::string &err, const std::string &cond = "", bool temp = false);
    bool remove_breakpoint(int id);           // a breakpoint or a watchpoint
    void clear_breakpoints();
    bool enable_breakpoint(int id, bool on);
    Breakpoint *find_breakpoint(int id);
    int breakpoint_at(uint32_t addr) const;   // the first enabled breakpoint there, or -1
    // the TUI's toggle: removes every breakpoint at the spec's address, or adds one; msg says which
    bool toggle_breakpoint(const std::string &spec, std::string &msg);
    std::string apply_breakpoints();          // resolves them again (after a load); the errors, "; " joined
    int cur_file() const;                     // the source file of the PC (or of the last user line run)
    int add_watchpoint(const std::string &expr, int frame, std::string &err);   // stops on a write to it
    int add_watch_address(uint32_t addr, uint32_t size, std::string &err);    // data address, 1..8 bytes (gdb Z2)

    // ---- running
    enum RunKind { RUN_CONTINUE, RUN_STEP_LINE, RUN_NEXT_LINE, RUN_FINISH, RUN_STEP_INSN, RUN_NEXT_INSN, RUN_UNTIL };
    // Starts a run from the current PC (the machine's paused flag goes false). RUN_UNTIL: to `addr`.
    // false (with err) when it cannot start: RUN_FINISH in the outermost frame, for instance.
    bool start(RunKind k, std::string &err, uint32_t addr = 0, int frame = 0);
    bool running() const { return !m->paused; }
    // Runs at most `cycles`. true when the run ended (stop filled in); false when the slice ran out first.
    bool advance(uint64_t cycles, StopInfo &stop);
    void request_pause() { pause_req = true; }  // any thread; seen at the next slice (or the next step)
    void pause();                               // now, from the session's thread (a Pause stop is reported)
    StopInfo last_stop;
    // called on every stop, whoever caused it (the TUI and the GDB server watch each other through this)
    std::function<void(const StopInfo &)> on_stop;
    // one call for scripts and tests: start, then advance until it stops or `budget` cycles pass
    bool run(RunKind k, uint64_t budget, StopInfo &stop, std::string &err, uint32_t addr = 0);

    // ---- the call stack
    std::vector<StackFrame> backtrace(int max_frames = MAX_FRAMES) const;
    static const int MAX_FRAMES = 64;

    // ---- variables and expressions
    // The variables of a frame, by scope: one group per function / inlined function (innermost first, the
    // parameters first in each), the statics of those functions, the sketch's globals and, with `core`, the
    // globals of the Arduino core and libraries.
    std::vector<VarGroup> scopes(int frame, bool core = false);
    // members of a struct / union, elements of an array; for a non-null pointer (or reference) to a struct / union,
    // the members of the object it points to (as gdb front ends show "this")
    std::vector<VarItem> children(const VarItem &v);
    bool expandable(const VarItem &v) const;
    std::string value_text(const VarItem &v);          // "{raw=512, volts=1.65161}", "42", "<optimized out>"
    std::string type_text(const VarItem &v) const;     // "Sample", "int", ""
    // a C expression in a frame: names, 123 0x1F 'a' 1.5, . -> [] * & unary - ! ~, * / % + - << >> < <= > >=
    // == != & ^ | && ||, $pc $sp $r0 (registers); and "x = value" assigns
    bool evaluate(const std::string &expr, int frame, VarItem &out, std::string &err);
    bool assign(const std::string &lhs, const std::string &rhs, int frame, std::string &err);
    bool set_value(const VarItem &v, const std::string &value, std::string &err);   // writes a variable

    // ---- memory and code
    // data space (SRAM, peripherals); flash through code_bytes. AVR: data addresses, as in the firmware.
    bool read_memory(uint32_t addr, size_t n, std::vector<uint8_t> &out) const;
    bool write_memory(uint32_t addr, const std::vector<uint8_t> &bytes);
    bool write_flash(uint32_t addr, const std::vector<uint8_t> &bytes);   // patches the flash image (gdb load)
    // One address space for code and data, as gdb sees it: ARM as is; AVR flash at 0, SRAM / registers / I/O at
    // AVR_DATA_SPACE, EEPROM at AVR_EEPROM_SPACE (avr-gdb's convention). The GDB and DAP servers address memory so.
    static const uint32_t AVR_DATA_SPACE = 0x800000, AVR_EEPROM_SPACE = 0x810000;
    bool read_target(uint32_t addr, size_t n, std::vector<uint8_t> &out) const;   // stops short at unreadable bytes
    bool write_target(uint32_t addr, const std::vector<uint8_t> &bytes);           // flash writes patch the image
    uint32_t target_data(uint32_t data_addr) const;                                // a data address in that space
    uint8_t code_byte(uint32_t addr) const { return m->peek_code(addr); }
    std::string disassemble_one(uint32_t addr, int &len) const;   // "0x0230: ldi r24, 0x01  <loop+4>"
    std::string symbol_at(uint32_t addr) const;                   // "<loop+0x4>" or ""
    std::string describe(uint32_t pc) const;                      // "loop at demo.ino:42"
    std::string addr_text(uint32_t a) const;                      // 0x0230 (AVR) / 0x00002E6E (ARM)
    bool source_at(uint32_t pc, std::string &file, int &line) const;
    const std::vector<std::string> *source_lines(int file, std::string &path) { return dbg.source(file, path); }

    MemInfo mem_info() const;

    // ---- board I/O
    void drive_pin(int pin, int level);           // -1 floating, 0, 1
    void set_adc(int ch, int value);              // 0..ADC_FULL
    void serial_in(const std::string &s) { for (size_t i = 0; i < s.size(); i++) m->rxq.push_back((uint8_t)s[i]); }
    std::string serial_out() { std::string s; s.swap(m->txout); return s; }

    // ---- write listeners: another user of the machine's write hook (the TUI's watch logs)
    typedef void (*WriteFn)(void *ctx, uint32_t addr);
    typedef void (*MarkFn)(void *ctx);           // sets that user's write marks
    void set_write_listener(WriteFn w, MarkFn mk, void *ctx) { wl_fn = w; wl_marks = mk; wl_ctx = ctx; remark(); }
    void remark();                               // all write marks again (after a list changes)

    dwarf::Machine frame_machine(int frame) const;   // registers and memory as the DWARF evaluator sees a frame

private:
    std::atomic<bool> pause_req{false};
    int next_id = 1;
    // the run in progress
    RunKind kind = RUN_CONTINUE;
    enum Phase { PH_FREE, PH_STEPPING, PH_TO_RETURN, PH_INTO_PROLOGUE };
    Phase phase = PH_FREE;
    uint32_t ret_addr = 0, ret_sp = 0;          // PH_TO_RETURN: run to ret_addr with SP >= ret_sp
    uint32_t until_addr = 0;
    int start_file = -1, start_line = 0;         // where a source step began
    uint32_t start_func = 0;                     // the function's address (symbol) where it began
    uint32_t entry_line = 0;                     // PH_INTO_PROLOGUE: the line of the function's entry
    int watch_hit = -1;                          // set by the write hook while running
    uint32_t watch_addr = 0;
    bool executing = false;
    WriteFn wl_fn = 0;
    MarkFn wl_marks = 0;
    void *wl_ctx = 0;
    std::vector<uint8_t> user_global;            // per dbg.vars.globals: named in user source

    void hook_machine();
    int watch_range(const std::string &expr, uint32_t addr, uint32_t n, std::string &err);
    int avr_isr_hidden(uint32_t lookup_pc, const dwarf::Machine &cur) const;
    int pointee_aggregate(const VarItem &v, uint32_t &addr) const;   // the struct type v points to, -1 if none
    bool is_avr_isr(uint32_t pc) const;
    uint16_t code_word(uint32_t a) const;
    void sync_bps();                                         // the machine's breakpoint flags from bps + ours
    static void write_hook(void *ctx, uint32_t addr);
    void finish_stop(StopReason r, int id, const std::string &text, StopInfo &out);
    bool step_once(StopInfo &out, bool &stopped);          // one instruction of a source / instruction step
    bool is_call(uint32_t pc, int &len) const;
    bool irq_taken(uint64_t before) const;
    uint64_t irq_total() const;
    bool entry_return(uint32_t &ra, uint32_t &sp_after) const;   // at an IRQ entry: where it returns to
    void begin_return(uint32_t ra, uint32_t sp_after);
    void end_return();
    bool at_user_breakpoint(StopInfo &out);                  // a breakpoint here that should stop (conditions)
    void classify_globals();
    bool unwind_one(const dwarf::Machine &cur, uint32_t lookup_pc, dwarf::Machine &caller, uint32_t &ra,
                    uint32_t &cfa) const;
    int row_start(uint32_t pc) const;                        // the line row starting exactly here, or -1
    friend class ExprParser;
};

} // namespace arduinoemu

#endif
