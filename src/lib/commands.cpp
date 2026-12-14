// arduinoEmu - gdb's commands on a Session (commands.h).
// SPDX-License-Identifier: MIT
#include "arduinoemu/commands.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>
#include <sys/stat.h>

#include "arduinoemu/arm_machine.h"
#include "arduinoemu/util.h"

namespace arduinoemu {

using detail::strf;

namespace {
const int LIST_LINES = 10;               // lines "list" shows
const int MAX_REPEAT = 100000;           // "step N", "x/N": larger counts are clamped
const int MAX_EXAMINE = 4096;            // units x/ prints at most
const int MAX_SOURCE_DEPTH = 8;          // "source" files that source others
const off_t MAX_SOURCE_BYTES = 1 << 20;  // a command file larger than this is refused
const int REG_NAME_COL = 15, REG_HEX_COL = 19;

std::string trim(const std::string &s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}
std::string lower(std::string s) { for (size_t i = 0; i < s.size(); i++) s[i] = (char)tolower((unsigned char)s[i]); return s; }
std::vector<std::string> words(const std::string &s) {
    std::vector<std::string> w;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && isspace((unsigned char)s[i])) i++;
        size_t j = i;
        while (j < s.size() && !isspace((unsigned char)s[j])) j++;
        if (j > i) w.push_back(s.substr(i, j - i));
        i = j;
    }
    return w;
}

// command names and the abbreviations gdb accepts for them
struct Alias { const char *abbr, *name; };
const Alias ALIASES[] = {
    {"b", "break"}, {"br", "break"}, {"tb", "tbreak"}, {"c", "continue"}, {"cont", "continue"}, {"fg", "continue"},
    {"s", "step"}, {"n", "next"}, {"si", "stepi"}, {"ni", "nexti"}, {"fin", "finish"}, {"u", "until"}, {"r", "run"},
    {"bt", "backtrace"}, {"where", "backtrace"}, {"f", "frame"}, {"p", "print"}, {"inspect", "print"}, {"i", "info"},
    {"l", "list"}, {"d", "delete"}, {"disas", "disassemble"}, {"q", "quit"}, {"exit", "quit"}, {"h", "help"},
    {"k", "kill"}, {"disp", "display"}, {"call", "print"}, {"output", "print"}, {"dir", "directory"},
};

struct Help { const char *name, *text; };
const Help HELP[] = {
    {"file", "file FW         load firmware (.elf / .hex / .bin) and stop at reset"},
    {"board", "board NAME      switch board: nano, mega, attiny2313, zero, due, bluepill"},
    {"run", "run             restart from reset and run (r)"},
    {"start", "start           restart and stop at main()"},
    {"continue", "continue [N]    run until a breakpoint, a watchpoint or Ctrl-C (c); N: ignore this breakpoint N-1 times"},
    {"step", "step [N]        next source line, into calls (s)"},
    {"next", "next [N]        next source line, over calls (n)"},
    {"finish", "finish          run until the current function returns (fin)"},
    {"stepi", "stepi [N]       one instruction (si)"},
    {"nexti", "nexti [N]       one instruction, over calls (ni)"},
    {"until", "until LOC       run to a location (u)"},
    {"advance", "advance LOC     run to a location"},
    {"interrupt", "interrupt       stop a running program (Ctrl-C)"},
    {"kill", "kill            reset the board and stay stopped (k)"},
    {"break", "break [LOC] [if COND]  breakpoint at function, file:line, line or *0xADDR (b)"},
    {"tbreak", "tbreak LOC      breakpoint deleted when hit"},
    {"delete", "delete [N...]   delete breakpoints / watchpoints (all without N) (d)"},
    {"disable", "disable [N...]  disable breakpoints"},
    {"enable", "enable [N...]   enable breakpoints"},
    {"condition", "condition N [COND]  stop at breakpoint N only when COND is true"},
    {"ignore", "ignore N COUNT  pass breakpoint N COUNT times"},
    {"watch", "watch EXPR      stop when the variable is written with a new value"},
    {"backtrace", "backtrace [N]   the call stack (bt)"},
    {"frame", "frame [N]       select a frame (f)"},
    {"up", "up [N]          the caller's frame"},
    {"down", "down [N]        the callee's frame"},
    {"print", "print[/FMT] EXPR  value of an expression; FMT: x d u o t c a; print X = V assigns (p)"},
    {"display", "display[/FMT] EXPR  print an expression at every stop"},
    {"undisplay", "undisplay [N...]  stop displaying"},
    {"set", "set var X = V   assign; set listsize N"},
    {"ptype", "ptype EXPR      the type of an expression (whatis)"},
    {"x", "x/NFU ADDR      examine memory: N units, F format (x d u o t c a i s), U size (b h w g)"},
    {"list", "list [LOC]      source around a location (l)"},
    {"disassemble", "disassemble [LOC]  instructions of a function or around an address"},
    {"info", "info breakpoints|locals|args|registers|all-registers|frame|display|line|symbol|source|pins|peripherals|memory|serial|board"},
    {"pin", "pin NAME 0|1|float  drive an input pin (D2, A0, PB5)"},
    {"adc", "adc CH VALUE    an analog input, 0..1023 of VDD (adc 0 512, adc A0 512)"},
    {"serial", "serial \"TEXT\"   send bytes to the console UART (C escapes: \\n \\r \\t \\xNN)"},
    {"directory", "directory DIR   look for source files in DIR too (dir)"},
    {"source", "source FILE     run commands from a file"},
    {"echo", "echo TEXT       print text (C escapes)"},
    {"help", "help [CMD]      this list (h)"},
    {"quit", "quit            leave edb (q)"},
};

}

std::string c_unescape(const std::string &in) {
    std::string s = trim(in), o;
    if (s.size() >= 2 && s[0] == '"' && s[s.size() - 1] == '"') s = s.substr(1, s.size() - 2);
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] != '\\' || i + 1 >= s.size()) { o += s[i]; continue; }
        char c = s[++i];
        switch (c) {
        case 'n': o += '\n'; break;
        case 'r': o += '\r'; break;
        case 't': o += '\t'; break;
        case '0': o += '\0'; break;
        case 'e': o += '\x1b'; break;
        case 'x': {
            int v = 0, n = 0;
            while (n < 2 && i + 1 < s.size() && isxdigit((unsigned char)s[i + 1])) {
                char h = s[++i];
                v = v * 16 + (isdigit((unsigned char)h) ? h - '0' : (tolower((unsigned char)h) - 'a' + 10));
                n++;
            }
            o += (char)v;
            break;
        }
        default: o += c;
        }
    }
    return o;
}

std::string Commands::strip_rich(const std::string &s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '[') {
            if (i + 1 < s.size() && s[i + 1] == '[') { o += '['; i++; continue; }
            size_t e = s.find(']', i);
            if (e != std::string::npos) { i = e; continue; }
        }
        o += s[i];
    }
    return o;
}

std::vector<std::string> Commands::help_topics() const {
    std::vector<std::string> r;
    for (size_t i = 0; i < sizeof(HELP) / sizeof(HELP[0]); i++) r.push_back(HELP[i].name);
    return r;
}

bool Commands::parse_number(const std::string &s, int64_t &v, std::string &err, int frame_for_expr) {
    VarItem it;
    if (!S.evaluate(s, frame_for_expr, it, err)) return false;
    if (it.type < 0) { v = it.num; return true; }
    VarItem n;
    if (!S.evaluate("(" + s + ") + 0", frame_for_expr, n, err)) return false;
    v = n.num;
    return true;
}

bool Commands::parse_location(const std::string &spec, uint32_t &addr, std::string &err) {
    std::string t = trim(spec);
    if (!t.empty() && t[0] == '*') {
        int64_t v;
        if (!parse_number(t.substr(1), v, err)) return false;
        addr = (uint32_t)v;
        return true;
    }
    if (!S.dbg.resolve(t, S.cur_file(), addr, err)) return false;
    addr &= ~1u;
    return true;
}

bool Commands::start_run(Session::RunKind k, std::string &out, uint32_t addr) {
    std::string err;
    if (S.fw_path.empty()) { out += "The program is not being run: load firmware with \"file FW\".\n"; return false; }
    if (!S.start(k, err, addr, frame)) { out += err + "\n"; return false; }
    started = true;
    frame = 0;
    return true;
}

std::string Commands::source_line(const std::string &file, int line) {
    for (size_t f = 0; f < S.dbg.files.size(); f++) {
        if (S.dbg.files[f] != file) continue;
        std::string path;
        const std::vector<std::string> *lines = S.source_lines((int)f, path);
        if (lines && line >= 1 && line <= (int)lines->size()) return strf("%d\t%s\n", line, (*lines)[line - 1].c_str());
        return strf("%d\tin %s\n", line, file.c_str());
    }
    return "";
}

// "onButton()" (a C++ symbol) -> "onButton": the arguments follow as name=value
std::string Commands::plain_name(const std::string &f) {
    size_t p = f.find('(');
    return p != std::string::npos && p > 0 && f[f.size() - 1] == ')' ? f.substr(0, p) : f;
}

// the PC is inside a line's code, not at its first instruction
bool Commands::mid_line(uint32_t pc) const {
    int r = S.dbg.row_at(pc);
    return r >= 0 && S.dbg.rows[r].addr != pc;
}

std::string Commands::frame_args(const StackFrame &f) {
    std::string args;
    std::vector<VarGroup> g = S.scopes(f.level);
    // the frame's own function (an inlined function's parameters are not the frame's)
    if (g.empty() || g[0].kind != VarGroup::FUNCTION) return args;
    const std::string &n = g[0].function, fn = plain_name(f.function);   // DWARF "print" for the symbol "Print::print(int)"
    size_t at = fn.find(n);
    bool same = at != std::string::npos && (at == 0 || fn.compare(at - 2, 2, "::") == 0) &&
                (at + n.size() == fn.size() || fn[at + n.size()] == '(');
    if (same) {
        for (size_t i = 0; i < g[0].vars.size(); i++) {
            const VarItem &v = g[0].vars[i];
            if (!v.param) continue;
            args += (args.empty() ? "" : ", ") + v.name + "=" + S.value_text(v);
        }
    }
    return args;
}

std::string Commands::frame_line(const StackFrame &f, bool with_pc) {
    std::string args = frame_args(f);
    std::string s = strf("#%-2d ", f.level);
    if (with_pc) s += S.m->board.arch == ARCH_ARM ? strf("0x%08x in ", f.pc) : strf("0x%04x in ", f.pc);
    s += plain_name(f.function) + " (" + args + ")";
    if (!f.file.empty()) s += strf(" at %s:%d", base_name(f.file).c_str(), f.line);
    return s + "\n";
}

std::string Commands::stop_text(const StopInfo &st) {
    std::string o;
    std::vector<StackFrame> bt = S.backtrace(1);
    StackFrame f0 = bt.empty() ? StackFrame() : bt[0];
    const Symbol *fs = S.dbg.func_at(st.pc);
    uint32_t func = fs ? fs->addr : 0xFFFFFFFEu;
    switch (st.reason) {
    case StopReason::Breakpoint: {
        Breakpoint *b = S.find_breakpoint(st.id);
        o += strf("\n%s %d, ", b && b->temp ? "Temporary breakpoint" : "Breakpoint", st.id);
        if (!b && st.text.compare(0, 9, "temporary") == 0) o = strf("\nTemporary breakpoint %d, ", st.id);
        o += plain_name(f0.function) + " (" + frame_args(f0) + ") at " + (f0.file.empty() ? S.symbol_at(st.pc) : strf("%s:%d", base_name(f0.file).c_str(), f0.line)) + "\n";
        break;
    }
    case StopReason::Watchpoint: {
        for (size_t i = 0; i < S.wps.size(); i++)
            if (S.wps[i].id == st.id) {
                Watchpoint &w = S.wps[i];
                o += strf("\nHardware watchpoint %d: %s\n", w.id, w.expr.c_str());
                VarItem v;
                std::string e;
                if (S.evaluate(w.expr, 0, v, e)) {
                    VarItem was = v;   // the same type over the bytes before the write
                    if (v.type >= 0 && was.bytes.size() == w.old.size()) was.bytes = w.old;
                    o += "\nOld value = " + (was.bytes == w.old ? S.value_text(was) : std::string("?")) + "\nNew value = " + S.value_text(v) + "\n";
                }
            }
        o += plain_name(f0.function) + " (" + frame_args(f0) + ") at " + (f0.file.empty() ? S.symbol_at(st.pc) : strf("%s:%d", base_name(f0.file).c_str(), f0.line)) + "\n";
        break;
    }
    case StopReason::Pause:
        o += "\nProgram received signal SIGINT, Interrupt.\n" + frame_line(f0, true).substr(4);
        break;
    case StopReason::Fault:
        o += "\nProgram stopped: " + st.text + "\n" + frame_line(f0, true).substr(4);
        break;
    case StopReason::Step:
        if (func != last_stop_func || f0.file.empty()) o += frame_line(f0, f0.file.empty() || mid_line(st.pc)).substr(4);
        else if (mid_line(st.pc)) o += S.addr_text(st.pc) + "\t";   // stepi inside a line: gdb shows the address first
        break;
    default: break;
    }
    if (!f0.file.empty()) {
        o += source_line(f0.file, f0.line);
        for (size_t fi = 0; fi < S.dbg.files.size(); fi++) if (S.dbg.files[fi] == f0.file) { list_file = (int)fi; list_line = f0.line; }
    } else o += S.m->board.arch == ARCH_ARM ? strf("0x%08x in ?? ()\n", st.pc) : "";
    last_stop_func = func;
    for (size_t i = 0; i < displays.size(); i++) {
        VarItem v;
        std::string e;
        if (S.evaluate(displays[i].expr, 0, v, e)) o += strf("%d: %s%s = %s\n", displays[i].id, displays[i].fmt.empty() ? "" : ("/" + displays[i].fmt + " ").c_str(),
                                                          displays[i].expr.c_str(), format_value(v, displays[i].fmt).c_str());
    }
    return o;
}

std::string Commands::format_value(const VarItem &v, const std::string &fmt) {
    if (fmt.empty() || !v.ok) return S.value_text(v);
    int64_t n = v.num;
    if (v.type >= 0) {
        if (S.expandable(v)) return S.value_text(v);
        n = 0;
        uint32_t sz = (uint32_t)v.bytes.size();
        for (uint32_t k = 0; k < sz && k < 8; k++) n |= (int64_t)v.bytes[k] << (8 * k);
    }
    char f = fmt[fmt.size() - 1];
    switch (f) {
    case 'x': return strf("0x%llx", (unsigned long long)n);
    case 'o': return strf("0%llo", (unsigned long long)n);
    case 'd': return strf("%lld", (long long)n);
    case 'u': return strf("%llu", (unsigned long long)n);
    case 'c': return strf("%lld '%c'", (long long)n, isprint((int)(n & 0xFF)) ? (char)(n & 0xFF) : '?');
    case 'a': return S.addr_text((uint32_t)n) + " " + S.symbol_at((uint32_t)n);
    case 't': {
        std::string b;
        uint64_t u = (uint64_t)n;
        if (!u) return "0";
        while (u) { b.insert(b.begin(), (char)('0' + (u & 1))); u >>= 1; }
        return b;
    }
    default: return S.value_text(v);
    }
}

void Commands::list_around(int file, int line, std::string &out) {
    std::string path;
    const std::vector<std::string> *lines = S.source_lines(file, path);
    if (!lines) { out += "source not found: " + path + " (use \"directory DIR\")\n"; return; }
    int first = std::max(1, line), last = std::min((int)lines->size(), first + LIST_LINES - 1);
    for (int l = first; l <= last; l++) out += strf("%d\t%s\n", l, (*lines)[l - 1].c_str());
    list_file = file;
    list_line = last + 1;
}

int Commands::pin_index(const std::string &name) const {
    const BoardInfo &b = S.m->board;
    std::string n = lower(name);
    for (int i = 0; i < b.npins; i++) {
        if (lower(b.pin_names[i]) == n || lower(S.m->pin_port_name(i)) == n) return i;
    }
    if (!n.empty() && isdigit((unsigned char)n[0])) {
        int v = atoi(n.c_str());
        if (v >= 0 && v < b.npins) return v;
    }
    return -1;
}

std::string Commands::pins_table() {
    std::string o = "Pin    Port   Mode   Level\n";
    for (int i = 0; i < S.m->board.npins; i++)
        o += strf("%-6s %-6s %-6s %d\n", S.m->board.pin_names[i], S.m->pin_port_name(i).c_str(), S.m->pin_mode(i).c_str(), S.m->level(i));
    return o;
}

std::string Commands::registers(const std::string &names, bool all) {
    Machine &m = *S.m;
    std::vector<std::string> want = words(names);
    std::string o;
    int count = m.reg_count();
    for (int i = 0; i < count; i++) {
        RegInfo ri = m.reg_info(i);
        if (!want.empty()) {
            bool hit = false;
            for (size_t k = 0; k < want.size(); k++) {
                std::string w = lower(want[k]);
                if (!w.empty() && w[0] == '$') w = w.substr(1);
                hit = hit || w == lower(ri.name);
            }
            if (!hit) continue;
        } else if (!all && m.board.arch == ARCH_ARM && i > ArmMachine::ARM_REG_XPSR) continue;
        uint32_t v = m.reg(i);
        if (frame > 0) {   // the selected frame's own values where the unwinder restored them
            dwarf::Machine fm = S.frame_machine(frame);
            if (i < fm.nregs) v = fm.regs[i];
            if (std::string(ri.name) == "pc" || std::string(ri.name) == "PC") v = fm.pc;
            if (std::string(ri.name) == "sp" || std::string(ri.name) == "SP") v = fm.sp;
        }
        std::string hex = strf("0x%x", v);
        std::string nat = (std::string(ri.name) == "pc" || std::string(ri.name) == "PC") ? S.addr_text(v) + " " + S.symbol_at(v)
                                                                                           : strf("%u", v);
        std::string n = ri.name;
        o += n + std::string(std::max(1, REG_NAME_COL - (int)n.size()), ' ') + hex + std::string(std::max(1, REG_HEX_COL - (int)hex.size()), ' ') + nat + "\n";
    }
    if (o.empty()) o = "Invalid register `" + names + "'\n";
    return o;
}

std::string Commands::examine(const std::string &fmtarg, const std::string &arg) {
    // x/NFU: count, format, unit size
    int count = 1;
    char fmt = 'x', unit = 'w';
    std::string f = fmtarg;
    size_t i = 0;
    while (i < f.size() && isdigit((unsigned char)f[i])) i++;
    if (i) count = std::max(1, std::min(MAX_EXAMINE, atoi(f.substr(0, i).c_str())));
    for (; i < f.size(); i++) {
        char c = f[i];
        if (strchr("bhwg", c)) unit = c;
        else if (strchr("xduotcais", c)) fmt = c;
    }
    int64_t a;
    std::string err;
    if (!parse_number(arg, a, err, frame)) return err + "\n";
    uint32_t addr = (uint32_t)a;
    std::string o;
    if (fmt == 'i') {
        for (int k = 0; k < count; k++) {
            int len = 0;
            std::string t = S.disassemble_one(addr, len);
            o += strf("   %s %s:\t%s\n", S.addr_text(addr).c_str(), S.symbol_at(addr).c_str(), t.c_str());
            addr += (uint32_t)std::max(2, len);
        }
        return o;
    }
    if (fmt == 's') {
        std::string s;
        for (int k = 0; k < MAX_EXAMINE; k++) { uint8_t c = S.m->peek(addr + (uint32_t)k); if (!c) break; s += (char)c; }
        return S.addr_text(addr) + ":\t\"" + s + "\"\n";
    }
    int size = unit == 'b' ? 1 : unit == 'h' ? 2 : unit == 'g' ? 8 : 4;
    if (fmt == 'c') size = 1;
    int per_line = size == 1 ? 8 : size == 2 ? 8 : size == 4 ? 4 : 2;
    for (int k = 0; k < count; k++) {
        if (k % per_line == 0) {
            std::string sym = S.m->board.arch == ARCH_ARM ? S.symbol_at(addr) : "";   // AVR: a data address, not code
            o += (k ? "\n" : "") + S.addr_text(addr) + (sym.empty() ? "" : " " + sym) + ":";
        }
        uint64_t v = 0;
        for (int b = 0; b < size; b++) v |= (uint64_t)S.m->peek(addr + (uint32_t)b) << (8 * b);
        switch (fmt) {
        case 'd': o += strf("\t%lld", size == 1 ? (long long)(int8_t)v : size == 2 ? (long long)(int16_t)v : size == 4 ? (long long)(int32_t)v : (long long)v); break;
        case 'u': o += strf("\t%llu", (unsigned long long)v); break;
        case 'o': o += strf("\t0%llo", (unsigned long long)v); break;
        case 't': { std::string b; for (int q = size * 8 - 1; q >= 0; q--) b += (char)('0' + ((v >> q) & 1)); o += "\t" + b; break; }
        case 'c': o += strf("\t%d '%c'", (int)v, isprint((int)v) ? (char)v : '.'); break;
        case 'a': o += "\t" + S.addr_text((uint32_t)v) + " " + S.symbol_at((uint32_t)v); break;
        default: o += strf("\t0x%0*llx", size * 2, (unsigned long long)v);
        }
        addr += (uint32_t)size;
    }
    return o + "\n";
}

std::string Commands::breakpoints_table() {
    if (S.bps.empty() && S.wps.empty()) return "No breakpoints or watchpoints.\n";
    std::string o = "Num     Type           Disp Enb Address    What\n";
    for (size_t i = 0; i < S.bps.size(); i++) {
        const Breakpoint &b = S.bps[i];
        std::string what = b.resolved ? S.dbg.where(b.addr) : "<pending> " + b.spec;
        int r = b.resolved ? S.dbg.row_at(b.addr) : -1;
        if (r >= 0) what = "in " + what + " at " + S.dbg.loc(r);
        o += strf("%-7d %-14s %-4s %-3s %-10s %s\n", b.id, "breakpoint", b.temp ? "del" : "keep", b.enabled ? "y" : "n",
                  b.resolved ? S.addr_text(b.addr).c_str() : "", what.c_str());
        if (!b.cond.empty()) o += "\tstop only if " + b.cond + "\n";
        if (b.hits) o += strf("\tbreakpoint already hit %u time%s\n", b.hits, b.hits == 1 ? "" : "s");
        if (b.ignore) o += strf("\tWill ignore next %u crossings of breakpoint.\n", b.ignore);
    }
    for (size_t i = 0; i < S.wps.size(); i++) {
        const Watchpoint &w = S.wps[i];
        o += strf("%-7d %-14s %-4s %-3s %-10s %s\n", w.id, "hw watchpoint", "keep", w.enabled ? "y" : "n", "", w.expr.c_str());
    }
    return o;
}

std::string Commands::info(const std::string &what0, const std::string &arg) {
    std::string what = lower(what0);
    Machine &m = *S.m;
    if (what == "b" || what == "br" || what == "break" || what == "breakpoints" || what == "watchpoints") return breakpoints_table();
    if (what == "r" || what == "registers" || what == "reg") return registers(arg, false);
    if (what == "all-registers") return registers(arg, true);
    if (what == "locals" || what == "args") {
        std::vector<VarGroup> g = S.scopes(frame);
        std::string o;
        bool any = false;
        for (size_t i = 0; i < g.size(); i++) {
            if (g[i].kind != VarGroup::FUNCTION && g[i].kind != VarGroup::INLINED) continue;
            for (size_t k = 0; k < g[i].vars.size(); k++) {
                if (g[i].vars[k].param != (what == "args")) continue;
                o += g[i].vars[k].name + " = " + S.value_text(g[i].vars[k]) + "\n";
                any = true;
            }
            break;   // the innermost function
        }
        return any ? o : (what == "locals" ? "No locals.\n" : "No arguments.\n");
    }
    if (what == "frame" || what == "f") {
        std::vector<StackFrame> bt = S.backtrace(frame + 2);
        if ((int)bt.size() <= frame) return "No stack.\n";
        const StackFrame &f = bt[frame];
        std::string o = strf("Stack level %d, frame at %s:\n", frame, S.addr_text(f.cfa).c_str());
        o += " pc = " + S.addr_text(f.pc) + " in " + f.function + (f.file.empty() ? "" : strf(" (%s:%d)", f.file.c_str(), f.line)) + "\n";
        if ((int)bt.size() > frame + 1) o += " called by frame at " + S.addr_text(bt[frame + 1].cfa) + "\n";
        if (frame > 0) o += strf(" caller of frame at %s\n", S.addr_text(bt[frame - 1].cfa).c_str());
        return o;
    }
    if (what == "display") {
        if (displays.empty()) return "There are no auto-display expressions now.\n";
        std::string o = "Auto-display expressions now in effect:\nNum Enb Expression\n";
        for (size_t i = 0; i < displays.size(); i++) o += strf("%d:   y  %s\n", displays[i].id, displays[i].expr.c_str());
        return o;
    }
    if (what == "line") {
        uint32_t a = m.pc_addr();
        std::string err;
        if (!trim(arg).empty() && !parse_location(arg, a, err)) return err + "\n";
        int r = S.dbg.row_at(a);
        if (r < 0) return "No line number information available for address " + S.addr_text(a) + "\n";
        return strf("Line %d of \"%s\" is at address %s %s.\n", S.dbg.rows[r].line, S.dbg.files[S.dbg.rows[r].file].c_str(),
                    S.addr_text(S.dbg.rows[r].addr).c_str(), S.symbol_at(S.dbg.rows[r].addr).c_str());
    }
    if (what == "symbol") {
        int64_t v;
        std::string err;
        if (!parse_number(arg, v, err, frame)) return err + "\n";
        std::string w = S.dbg.where((uint32_t)v);
        if (!w.empty()) return w + " in section .text\n";
        for (size_t i = 0; i < S.dbg.objs.size(); i++) {
            const Symbol &o = S.dbg.objs[i];
            if ((uint32_t)v >= o.addr && (uint32_t)v < o.addr + std::max<uint32_t>(1, o.size))
                return o.name + ((uint32_t)v > o.addr ? strf(" + %u", (uint32_t)v - o.addr) : "") + " in section .data/.bss\n";
        }
        return "No symbol matches " + arg + ".\n";
    }
    if (what == "source") {
        int f = S.cur_file();
        if (f < 0) return "No current source file.\n";
        return "Current source file is " + S.dbg.files[f] + "\n";
    }
    if (what == "pins") return pins_table();
    if (what == "peripherals" || what == "periph") return strip_rich(m.periph_text()) + "\n";
    if (what == "memory" || what == "mem") {
        MemInfo mi = S.mem_info();
        std::string o = strf("RAM %d B, used %d, free %d, stack %d (peak %d), SP %s\n", mi.sram, mi.used, mi.avail, mi.stack, mi.peak,
                             S.addr_text(mi.sp).c_str());
        if (mi.symbols) o += strf("data %d, bss %d, heap %d\n", mi.data, mi.bss, mi.heap);
        o += strf("ROM %d of %u B\n", S.fw_size, m.flash_size - m.board.boot_bytes);
        return o;
    }
    if (what == "serial") {
        std::vector<SerialInfo> ports = m.serial_ports();
        std::string o;
        for (size_t i = 0; i < ports.size(); i++)
            o += strf("%-10s %s%s %g baud, tx %llu, rx %llu\n", ports[i].name.c_str(), ports[i].tx_on ? "TX " : "", ports[i].rx_on ? "RX" : "",
                      ports[i].baud, (unsigned long long)ports[i].txn, (unsigned long long)ports[i].rxn);
        return o.empty() ? "No serial port enabled.\n" : o;
    }
    if (what == "board") {
        const BoardInfo &b = m.board;
        return strf("%s (%s), %.0f MHz, flash %u B, SRAM %u B, %d pins\n", b.board_name, b.chip_name, m.f_cpu / 1e6, m.flash_size,
                    m.ram_end - m.ram_start, b.npins);
    }
    return "Undefined info command: \"" + what0 + "\".  Try \"help info\".\n";
}

bool Commands::execute(const std::string &line0, std::string &out) {
    started = false;
    repeat = 1;
    std::string line = trim(line0);
    if (line.empty()) line = last_line;
    if (line.empty() || line[0] == '#') return true;
    // the command word (print/x has its format glued on)
    size_t e = 0;
    while (e < line.size() && !isspace((unsigned char)line[e]) && line[e] != '/') e++;
    std::string cmd = lower(line.substr(0, e)), fmt;
    std::string rest = trim(line.substr(e));
    if (!rest.empty() && rest[0] == '/') {
        size_t q = 1;
        while (q < rest.size() && !isspace((unsigned char)rest[q])) q++;
        fmt = rest.substr(1, q - 1);
        rest = trim(rest.substr(q));
    }
    for (size_t i = 0; i < sizeof(ALIASES) / sizeof(ALIASES[0]); i++) if (cmd == ALIASES[i].abbr) cmd = ALIASES[i].name;
    std::vector<std::string> a = words(rest);
    std::string err;
    Machine &m = *S.m;
    // commands an empty line repeats
    if (cmd == "step" || cmd == "next" || cmd == "stepi" || cmd == "nexti" || cmd == "continue" || cmd == "list" || cmd == "x")
        last_line = line;
    else last_line.clear();

    if (!host_files && (cmd == "file" || cmd == "source" || cmd == "directory" || cmd == "board")) {
        out += "\"" + cmd + "\" is not available here: it reads files on the machine running edb (use gdb's own " + cmd + ")\n";
        return true;
    }
    if (cmd == "quit") return false;
    if (cmd == "help") {
        if (!a.empty()) {
            std::string c = lower(a[0]);
            for (size_t i = 0; i < sizeof(ALIASES) / sizeof(ALIASES[0]); i++) if (c == ALIASES[i].abbr) c = ALIASES[i].name;
            for (size_t i = 0; i < sizeof(HELP) / sizeof(HELP[0]); i++) if (c == HELP[i].name) { out += std::string(HELP[i].text) + "\n"; return true; }
            out += "Undefined command: \"" + a[0] + "\".\n";
            return true;
        }
        out += "edb commands (gdb names; abbreviations as in gdb):\n";
        for (size_t i = 0; i < sizeof(HELP) / sizeof(HELP[0]); i++) out += std::string("  ") + HELP[i].text + "\n";
        return true;
    }
    if (cmd == "echo") { out += c_unescape(rest); return true; }
    if (cmd == "file") {
        if (rest.empty()) { out += "file FW\n"; return true; }
        std::string info_s;
        if (!S.load(c_unescape(rest), err, &info_s)) out += err + "\n";
        else out += "Reading symbols from " + c_unescape(rest) + info_s + "\n";
        return true;
    }
    if (cmd == "board") {
        if (a.empty()) { out += info("board", ""); return true; }
        int b = find_board(a[0]);
        if (b < 0) { out += "unknown board " + a[0] + ": nano, mega, attiny2313, zero, due, bluepill\n"; return true; }
        if (!S.switch_board((Board)b, err)) out += err + "\n";
        else out += info("board", "");
        return true;
    }
    if (cmd == "directory") {
        if (!rest.empty()) { S.src_dirs.push_back(c_unescape(rest)); S.dbg.search.insert(S.dbg.search.begin(), c_unescape(rest)); }
        out += "Source directories searched: ";
        for (size_t i = 0; i < S.dbg.search.size(); i++) out += (i ? ":" : "") + S.dbg.search[i];
        out += "\n";
        return true;
    }
    if (cmd == "run" || cmd == "start") {
        if (S.fw_path.empty()) { out += "No executable file specified: use \"file FW\".\n"; return true; }
        S.restart();
        if (cmd == "start") {
            int id = S.add_breakpoint("main", err, "", true);
            if (id < 0) { out += err + "\n"; return true; }
            out += strf("Temporary breakpoint %d at %s\n", id, S.addr_text(S.find_breakpoint(id)->addr).c_str());
        }
        out += "Starting program: " + S.fw_path + "\n";
        start_run(Session::RUN_CONTINUE, out);
        return true;
    }
    if (cmd == "kill" || cmd == "reset") { S.restart(); frame = 0; out += "[board reset, stopped at " + S.addr_text(m.pc_addr()) + "]\n"; return true; }
    if (cmd == "interrupt") { S.pause(); return true; }
    if (cmd == "continue") {
        if (!a.empty()) {   // continue N: ignore the breakpoint stopped at N-1 more times
            int n = atoi(a[0].c_str());
            Breakpoint *b = S.last_stop.reason == StopReason::Breakpoint ? S.find_breakpoint(S.last_stop.id) : 0;
            if (b && n > 1) { b->ignore = (uint32_t)(n - 1); out += strf("Will ignore next %d crossings of breakpoint %d.  Continuing.\n", n - 1, b->id); }
        }
        if (start_run(Session::RUN_CONTINUE, out)) out += "Continuing.\n";
        return true;
    }
    if (cmd == "step" || cmd == "next" || cmd == "stepi" || cmd == "nexti") {
        Session::RunKind k = cmd == "step" ? Session::RUN_STEP_LINE : cmd == "next" ? Session::RUN_NEXT_LINE
                           : cmd == "stepi" ? Session::RUN_STEP_INSN : Session::RUN_NEXT_INSN;
        repeat = a.empty() ? 1 : std::max(1, std::min(MAX_REPEAT, atoi(a[0].c_str())));
        start_run(k, out);
        return true;
    }
    if (cmd == "finish") {
        std::vector<StackFrame> bt = S.backtrace(frame + 2);
        if (start_run(Session::RUN_FINISH, out) && (int)bt.size() > frame) out += "Run till exit from " + frame_line(bt[frame], false);
        return true;
    }
    if (cmd == "until" || cmd == "advance") {
        if (rest.empty()) { start_run(Session::RUN_NEXT_LINE, out); return true; }
        uint32_t addr;
        if (!parse_location(rest, addr, err)) { out += err + "\n"; return true; }
        start_run(Session::RUN_UNTIL, out, addr);
        return true;
    }
    if (cmd == "break" || cmd == "tbreak") {
        std::string spec = rest, cond;
        size_t ifp = rest.find(" if ");
        if (rest.compare(0, 3, "if ") == 0) { spec.clear(); cond = rest.substr(3); }
        else if (ifp != std::string::npos) { spec = trim(rest.substr(0, ifp)); cond = trim(rest.substr(ifp + 4)); }
        if (spec.empty()) spec = S.addr_text(m.pc_addr());
        if (!spec.empty() && spec[0] == '*') {
            int64_t v;
            if (!parse_number(spec.substr(1), v, err)) { out += err + "\n"; return true; }
            spec = strf("0x%llx", (unsigned long long)v);
        }
        int id = S.add_breakpoint(spec, err, cond, cmd == "tbreak");
        if (id < 0) { out += err + "\n"; return true; }
        Breakpoint *b = S.find_breakpoint(id);
        if (!b->resolved) { out += strf("Breakpoint %d (%s) pending.\n", id, spec.c_str()); return true; }
        int r = S.dbg.row_at(b->addr);
        out += strf("%s %d at %s", cmd == "tbreak" ? "Temporary breakpoint" : "Breakpoint", id, S.addr_text(b->addr).c_str());
        if (r >= 0) out += strf(": file %s, line %d.", base_name(S.dbg.files[S.dbg.rows[r].file]).c_str(), S.dbg.rows[r].line);
        out += "\n";
        return true;
    }
    if (cmd == "delete" || cmd == "clear") {
        if (a.empty() || (a.size() == 1 && (a[0] == "breakpoints" || a[0] == "display"))) {
            if (!a.empty() && a[0] == "display") displays.clear();
            else S.clear_breakpoints();
            return true;
        }
        for (size_t i = 0; i < a.size(); i++)
            if (!S.remove_breakpoint(atoi(a[i].c_str()))) out += "No breakpoint number " + a[i] + ".\n";
        return true;
    }
    if (cmd == "disable" || cmd == "enable") {
        bool on = cmd == "enable";
        if (a.empty()) {
            for (size_t i = 0; i < S.bps.size(); i++) S.bps[i].enabled = on;
            for (size_t i = 0; i < S.wps.size(); i++) S.wps[i].enabled = on;
            S.apply_breakpoints();
            S.remark();
            return true;
        }
        for (size_t i = 0; i < a.size(); i++)
            if (!S.enable_breakpoint(atoi(a[i].c_str()), on)) out += "No breakpoint number " + a[i] + ".\n";
        return true;
    }
    if (cmd == "condition") {
        if (a.empty()) { out += "Argument required (breakpoint number).\n"; return true; }
        Breakpoint *b = S.find_breakpoint(atoi(a[0].c_str()));
        if (!b) { out += "No breakpoint number " + a[0] + ".\n"; return true; }
        size_t sp = rest.find_first_of(" \t");
        b->cond = sp == std::string::npos ? "" : trim(rest.substr(sp));
        if (b->cond.empty()) out += strf("Breakpoint %d now unconditional.\n", b->id);
        return true;
    }
    if (cmd == "ignore") {
        if (a.size() < 2) { out += "Argument required (a breakpoint number and a count).\n"; return true; }
        Breakpoint *b = S.find_breakpoint(atoi(a[0].c_str()));
        if (!b) { out += "No breakpoint number " + a[0] + ".\n"; return true; }
        b->ignore = (uint32_t)std::max(0, atoi(a[1].c_str()));
        out += strf("Will ignore next %u crossings of breakpoint %d.\n", b->ignore, b->id);
        return true;
    }
    if (cmd == "watch" || cmd == "rwatch" || cmd == "awatch") {
        if (cmd != "watch") { out += "read watchpoints are not supported: the emulator marks writes only (use watch)\n"; return true; }
        int id = S.add_watchpoint(rest, frame, err);
        if (id < 0) out += err + "\n";
        else out += strf("Hardware watchpoint %d: %s\n", id, rest.c_str());
        return true;
    }
    if (cmd == "backtrace") {
        int n = a.empty() ? Session::MAX_FRAMES : std::max(1, atoi(a[0].c_str()));
        std::vector<StackFrame> bt = S.backtrace(n);
        for (size_t i = 0; i < bt.size(); i++) out += frame_line(bt[i], i > 0);
        if (bt.empty()) out += "No stack.\n";
        return true;
    }
    if (cmd == "frame" || cmd == "up" || cmd == "down") {
        std::vector<StackFrame> bt = S.backtrace();
        int n = a.empty() ? (cmd == "frame" ? frame : 1) : atoi(a[0].c_str());
        int want = cmd == "frame" ? n : cmd == "up" ? frame + n : frame - n;
        if (bt.empty()) { out += "No stack.\n"; return true; }
        if (want < 0) { out += "Bottom (innermost) frame selected; you cannot go down.\n"; want = 0; }
        if (want >= (int)bt.size()) { out += "Initial frame selected; you cannot go up.\n"; want = (int)bt.size() - 1; }
        frame = want;
        out += frame_line(bt[frame], frame > 0);
        if (!bt[frame].file.empty()) out += source_line(bt[frame].file, bt[frame].line);
        return true;
    }
    if (cmd == "print" || cmd == "display") {
        if (rest.empty()) {
            if (cmd == "display") { for (size_t i = 0; i < displays.size(); i++) { VarItem v; if (S.evaluate(displays[i].expr, frame, v, err)) out += strf("%d: %s = %s\n", displays[i].id, displays[i].expr.c_str(), format_value(v, displays[i].fmt).c_str()); } }
            return true;
        }
        // print x = 5 assigns (not ==, <=, >=, !=)
        size_t eq = std::string::npos;
        for (size_t i = 0; i < rest.size(); i++)
            if (rest[i] == '=' && (i + 1 >= rest.size() || rest[i + 1] != '=') && (i == 0 || !strchr("=!<>", rest[i - 1]))) { eq = i; break; }
        if (eq != std::string::npos && cmd == "print") {
            if (!S.assign(trim(rest.substr(0, eq)), trim(rest.substr(eq + 1)), frame, err)) { out += err + "\n"; return true; }
            rest = trim(rest.substr(0, eq));
        }
        VarItem v;
        if (!S.evaluate(rest, frame, v, err)) { out += err + "\n"; return true; }
        if (cmd == "display") {
            Display d = {next_display++, rest, fmt};
            displays.push_back(d);
            out += strf("%d: %s%s = %s\n", d.id, fmt.empty() ? "" : ("/" + fmt + " ").c_str(), rest.c_str(), format_value(v, fmt).c_str());
            return true;
        }
        out += strf("$%d = %s\n", ++history, format_value(v, fmt).c_str());
        return true;
    }
    if (cmd == "undisplay") {
        if (a.empty()) displays.clear();
        for (size_t i = 0; i < a.size(); i++) {
            int id = atoi(a[i].c_str());
            for (size_t k = 0; k < displays.size(); k++) if (displays[k].id == id) { displays.erase(displays.begin() + k); break; }
        }
        return true;
    }
    if (cmd == "set") {
        std::string r = rest;
        if (r.compare(0, 9, "variable ") == 0) r = r.substr(9);
        else if (r.compare(0, 4, "var ") == 0) r = r.substr(4);
        else if (r.compare(0, 9, "listsize ") == 0) return true;
        else if (r.compare(0, 11, "confirm off") == 0 || r.compare(0, 10, "pagination") == 0 || r.compare(0, 5, "width") == 0 ||
                 r.compare(0, 6, "height") == 0 || r.compare(0, 5, "print") == 0)
            return true;
        size_t eq = r.find('=');
        if (eq == std::string::npos) { out += "set var X = VALUE\n"; return true; }
        if (!S.assign(trim(r.substr(0, eq)), trim(r.substr(eq + 1)), frame, err)) out += err + "\n";
        return true;
    }
    if (cmd == "ptype" || cmd == "whatis") {
        VarItem v;
        if (!S.evaluate(rest, frame, v, err)) { out += err + "\n"; return true; }
        std::string t = S.type_text(v);
        if (t.empty()) t = v.is_float ? "double" : "long";
        out += "type = " + t + "\n";
        if (cmd == "ptype" && S.expandable(v)) {
            std::vector<VarItem> kids = S.children(v);
            out += "{\n";
            for (size_t i = 0; i < kids.size() && i < 64; i++) out += "    " + S.type_text(kids[i]) + " " + kids[i].name + ";\n";
            out += "}\n";
        }
        return true;
    }
    if (cmd == "x") { out += examine(fmt, rest.empty() ? "$pc" : rest); return true; }
    if (cmd == "info") {
        if (a.empty()) { out += "info breakpoints|locals|args|registers|all-registers|frame|display|line|symbol|source|pins|peripherals|memory|serial|board\n"; return true; }
        out += info(a[0], trim(rest.substr(a[0].size())));
        return true;
    }
    if (cmd == "list") {
        if (!rest.empty()) {
            uint32_t addr;
            if (!parse_location(rest, addr, err)) { out += err + "\n"; return true; }
            int r = S.dbg.row_at(addr);
            if (r < 0) { out += "no line information for " + rest + "\n"; return true; }
            list_around(S.dbg.rows[r].file, std::max(1, S.dbg.rows[r].line - LIST_LINES / 2), out);
            return true;
        }
        if (list_file < 0) {
            int r = S.dbg.row_at(m.pc_addr());
            if (r < 0) { std::string mainf; uint32_t ma; if (S.dbg.resolve("main", -1, ma, mainf)) r = S.dbg.row_at(ma); }
            if (r < 0) { out += "No symbol table is loaded.\n"; return true; }
            list_around(S.dbg.rows[r].file, std::max(1, S.dbg.rows[r].line - LIST_LINES / 2), out);
            return true;
        }
        list_around(list_file, list_line, out);
        return true;
    }
    if (cmd == "disassemble") {
        uint32_t lo = m.pc_addr(), hi;
        const Symbol *f = 0;
        if (!rest.empty()) {
            if (!parse_location(rest, lo, err)) { out += err + "\n"; return true; }
        }
        f = S.dbg.func_at(lo);
        if (f) { lo = f->addr; hi = f->addr + std::max<uint32_t>(f->size, 2); }
        else hi = lo + 32;
        out += "Dump of assembler code" + (f ? " for function " + f->name : std::string()) + ":\n";
        int guard = 0;
        for (uint32_t a2 = lo; a2 < hi && guard < MAX_EXAMINE; guard++) {
            int len = 0;
            std::string t = S.disassemble_one(a2, len);
            out += strf("%s %s %s:\t%s\n", a2 == m.pc_addr() ? "=>" : "  ", S.addr_text(a2).c_str(),
                        f ? strf("<+%u>", a2 - f->addr).c_str() : "", t.c_str());
            a2 += (uint32_t)std::max(2, len);
        }
        out += "End of assembler dump.\n";
        return true;
    }
    if (cmd == "pin") {
        if (a.size() < 2) { out += "pin NAME 0|1|float\n"; return true; }
        int p = pin_index(a[0]);
        if (p < 0) { out += "no pin " + a[0] + " on the " + std::string(m.board.board_name) + "\n"; return true; }
        std::string l = lower(a[1]);
        int lv = l == "1" || l == "high" ? 1 : l == "0" || l == "low" ? 0 : l == "float" || l == "z" || l == "-1" ? -1 : -2;
        if (lv == -2) { out += "level: 0, 1 or float\n"; return true; }
        S.drive_pin(p, lv);
        out += strf("%s driven %s\n", m.board.pin_names[p], lv < 0 ? "floating" : lv ? "high" : "low");
        return true;
    }
    if (cmd == "adc") {
        if (a.size() < 2) { out += "adc CH VALUE (0..1023)\n"; return true; }
        std::string c = lower(a[0]);
        int ch = c[0] == 'a' ? atoi(c.c_str() + 1) : atoi(c.c_str());
        int v = atoi(a[1].c_str());
        if (ch < 0 || ch >= MAX_ADC) { out += "no analog input " + a[0] + "\n"; return true; }
        S.set_adc(ch, v);
        out += strf("A%d = %d (%.3f V)\n", ch, std::max(0, std::min(ADC_FULL, v)), m.adc_volts(ch));
        return true;
    }
    if (cmd == "serial") {
        std::string bytes = c_unescape(rest);
        S.serial_in(bytes);
        out += strf("%zu bytes queued for the serial port\n", bytes.size());
        return true;
    }
    if (cmd == "source") {
        static int depth = 0;
        if (depth >= MAX_SOURCE_DEPTH) { out += "source: nested too deeply\n"; return true; }
        struct stat sb;
        std::string path = c_unescape(rest);
        if (stat(path.c_str(), &sb) != 0 || !S_ISREG(sb.st_mode) || sb.st_size > MAX_SOURCE_BYTES) {
            out += path + ": not a command file (a regular file of at most 1 MiB).\n";   // no FIFO, device or huge file
            return true;
        }
        std::ifstream f(path.c_str());
        if (!f) { out += path + ": No such file or directory.\n"; return true; }
        std::string l;
        depth++;
        bool keep = true;
        while (keep && std::getline(f, l)) {
            if (trim(l).empty()) continue;   // a blank line in a script repeats nothing (as in gdb)
            keep = execute(l, out);
            if (started) break;   // a run command: the front end takes over (the rest of the file is not run)
        }
        depth--;
        return keep;
    }
    if (cmd == "monitor") {   // "monitor X" is X; repeated words are dropped, not recursed into
        std::string r = rest;
        while (r.compare(0, 8, "monitor ") == 0) r = trim(r.substr(8));
        return r == "monitor" ? true : execute(r, out);
    }
    out += "Undefined command: \"" + cmd + "\".  Try \"help\".\n";
    return true;
}

} // namespace arduinoemu
