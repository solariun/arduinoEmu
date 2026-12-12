// arduinoEmu - Session: firmware, breakpoints, run control, call stack, variables and expressions (session.h).
// SPDX-License-Identifier: MIT
#include "arduinoemu/session.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <set>

#include "arduinoemu/arm_machine.h"
#include "arduinoemu/util.h"

namespace arduinoemu {

using detail::strf;

namespace {
const uint32_t ARM_EXC_RETURN_MASK = 0xFF000000u;    // LR values 0xFFFFFFxx mean "return from exception"
const uint32_t ARM_EXC_FRAME_WORDS = 8;              // r0-r3, r12, lr, pc, xpsr
const uint32_t ARM_EXC_FRAME_PC = 6, ARM_EXC_FRAME_LR = 5, ARM_EXC_FRAME_R12 = 4, ARM_EXC_FRAME_XPSR = 7;
const uint32_t ARM_XPSR_ALIGN_BIT = 9;               // the frame was padded by 4 bytes to align it
const uint32_t ARM_EXC_RETURN_PSP = 4;               // EXC_RETURN bit 2: the frame is on the process stack
const int ARM_REG_R12 = 12, ARM_REG_LR = 14, ARM_REG_PC = 15, ARM_REG_SP = 13;
const size_t MAX_EXPR_LEN = 4096;                    // longer expressions are refused
const int MAX_EXPR_DEPTH = 64;                       // nesting of parentheses / unary operators
const uint32_t MAX_READ = 64 * 1024;                 // a value read through a pointer
const uint32_t MAX_WATCH_BYTES = 8;                  // a watchpoint covers a scalar
const uint32_t MAX_INDEX_CHILDREN = 256;             // dwarf::Info::children() lists at most this many elements
// avr-gcc's ISR prologue (opcodes): push r1; push r0; in r0,SREG; push r0
const int AVR_ISR_PROLOGUE_WORDS = 4;
const uint16_t AVR_ISR_PROLOGUE[AVR_ISR_PROLOGUE_WORDS] = {0x921F, 0x920F, 0xB60F, 0x920F};
const uint16_t AVR_PUSH_POP_MASK = 0xFE0F, AVR_PUSH = 0x920F, AVR_POP = 0x900F;   // push Rd / pop Rd
const uint16_t AVR_OUT_MASK = 0xF800, AVR_OUT = 0xB800;                          // out A, Rr
const uint32_t AVR_IO_SPL = 0x3D, AVR_IO_SPH = 0x3E;
const int AVR_ISR_PROLOGUE_PUSHES = 3;                                           // r1, r0, SREG
const uint32_t AVR_SP_WRITE_GROUP = 8;                                           // SP writes closer than this: one change
}

const uint32_t Session::AVR_DATA_SPACE, Session::AVR_EEPROM_SPACE;

const char *stop_reason_name(StopReason r) {
    switch (r) {
    case StopReason::Breakpoint: return "breakpoint";
    case StopReason::Step: return "step";
    case StopReason::Watchpoint: return "watchpoint";
    case StopReason::Pause: return "pause";
    case StopReason::Fault: return "exception";
    case StopReason::Entry: return "entry";
    default: return "none";
    }
}

// ================================================================== setup
Session::Session(Board b, const Options &o) : m(create_machine(b, o)), mopts(o) {
    m->paused = true;
    hook_machine();
}

void Session::hook_machine() {
    m->on_watch = &Session::write_hook;
    m->watch_ctx = this;
    remark();
}

void Session::remark() {
    m->clear_wmarks();
    for (size_t i = 0; i < wps.size(); i++)
        if (wps[i].enabled)
            for (uint32_t k = 0; k < wps[i].size; k++) m->set_wmark(wps[i].addr + k, true);
    if (wl_marks) wl_marks(wl_ctx);
}

void Session::write_hook(void *ctx, uint32_t addr) {
    Session *s = static_cast<Session *>(ctx);
    if (s->executing && s->watch_hit < 0)
        for (size_t i = 0; i < s->wps.size(); i++) {
            Watchpoint &w = s->wps[i];
            if (!w.enabled || addr < w.addr || addr >= w.addr + w.size) continue;
            bool changed = false;
            for (uint32_t k = 0; k < w.size; k++) changed = changed || s->m->peek(w.addr + k) != w.old[k];
            if (!changed) continue;
            s->watch_hit = w.id;
            s->watch_addr = addr;
            s->m->halt();
            break;
        }
    if (s->wl_fn) s->wl_fn(s->wl_ctx, addr);
}

std::string Session::addr_text(uint32_t a) const { return strf(m->board.arch == ARCH_ARM ? "0x%08X" : "0x%04X", a); }

// ================================================================ firmware
static bool is_elf_file(const std::string &p) {
    FILE *f = fopen(p.c_str(), "rb");
    char h[4] = {0, 0, 0, 0};
    if (f) { size_t n = fread(h, 1, 4, f); (void)n; fclose(f); }
    return !memcmp(h, "\x7f" "ELF", 4);
}

bool Session::load(const std::string &path, std::string &err, std::string *info) {
    int size = 0;
    if (!m->load(path, err, size)) return false;
    fw_path = path;
    fw_size = size;
    m->reset(true);
    m->paused = true;
    m->user_map = 0;
    user_global.clear();
    dbg.clear();
    std::string ep = path;
    if (!is_elf_file(ep)) {
        size_t dot = path.rfind('.');
        ep = (dot == std::string::npos ? path : path.substr(0, dot)) + ".elf";
        if (!file_exists(ep) || !is_elf_file(ep)) ep.clear();
    }
    std::string inf;
    if (!ep.empty()) {
        std::string e;
        if (dbg.load(ep, e, m->board.flash_base, m->flash_size, m->ram_start, m->ram_end))
            inf = strf(", %zu symbols, %zu lines%s", dbg.funcs.size() + dbg.objs.size(), dbg.rows.size(),
                       ep != path ? strf(" from %s", base_name(ep).c_str()).c_str() : "");
        else inf = ", no debug info: " + e;
    }
    if (!dbg.user_word.empty()) m->user_map = &dbg.user_word[0];
    dbg.search = src_dirs;
    dbg.search.push_back(dir_name(path));
    apply_breakpoints();
    for (size_t i = 0; i < wps.size(); i++) wps[i].enabled = false;   // their addresses were the old firmware's
    remark();
    phase = PH_FREE;
    last_stop = StopInfo();
    last_stop.reason = StopReason::Entry;
    last_stop.pc = m->pc_addr();
    if (info) *info = inf;
    return true;
}

bool Session::switch_board(Board b, std::string &err, bool reload) {
    if (b == m->board.id) return true;
    Options o = b == BOARD_NANO ? mopts : Options();        // --ram / --flash are for the ATmega328P
    o.f_cpu = BOARDS[b].arch == ARCH_AVR ? mopts.f_cpu : 0;  // --freq is for the AVR boards
    m = create_machine(b, o);
    m->paused = true;
    wps.clear();
    phase = PH_FREE;
    hook_machine();
    if (reload && !fw_path.empty()) return load(fw_path, err);
    return true;
}

void Session::restart() {
    m->reset(true);
    m->paused = true;
    phase = PH_FREE;
    for (size_t i = 0; i < wps.size(); i++) wps[i].old.assign(wps[i].size, 0);
    remark();
    last_stop = StopInfo();
    last_stop.reason = StopReason::Entry;
    last_stop.pc = m->pc_addr();
}

// ============================================================= breakpoints
int Session::cur_file() const {
    int r = dbg.row_at(m->pc_addr());
    if (r < 0 && m->last_user_pc >= 0) r = dbg.row_at((uint32_t)m->last_user_pc);
    return r >= 0 ? dbg.rows[r].file : -1;
}

void Session::sync_bps() {
    m->clear_bps();
    for (size_t i = 0; i < bps.size(); i++)
        if (bps[i].enabled && bps[i].resolved) m->set_bp(bps[i].addr, true);
    if (phase == PH_TO_RETURN) m->set_bp(ret_addr, true);
    if (kind == RUN_UNTIL && until_addr && running()) m->set_bp(until_addr, true);
}

int Session::add_breakpoint(const std::string &spec, std::string &err, const std::string &cond, bool temp) {
    if (spec.empty()) { err = "no location"; return -1; }
    Breakpoint b;
    b.id = next_id;
    b.cond = cond;
    b.temp = temp;
    uint32_t a = 0;
    std::string e;
    int cf = cur_file();
    if (dbg.resolve(spec, cf, a, e)) {
        b.addr = a & ~1u;
        b.resolved = true;
    } else if (dbg.loaded() || !fw_path.empty()) {
        err = e;
        return -1;
    } else b.error = e;   // no firmware yet: kept, resolved at the next load
    // a bare line number belongs to the current file: store it with the file name, so it survives a change of file
    b.spec = spec;
    if (spec.find_first_not_of("0123456789") == std::string::npos && cf >= 0) b.spec = base_name(dbg.files[cf]) + ":" + spec;
    next_id++;
    bps.push_back(b);
    sync_bps();
    return b.id;
}

bool Session::remove_breakpoint(int id) {
    for (size_t i = 0; i < bps.size(); i++)
        if (bps[i].id == id) { bps.erase(bps.begin() + i); sync_bps(); return true; }
    for (size_t i = 0; i < wps.size(); i++)
        if (wps[i].id == id) { wps.erase(wps.begin() + i); remark(); return true; }
    return false;
}

void Session::clear_breakpoints() {
    bps.clear();
    wps.clear();
    sync_bps();
    remark();
}

bool Session::enable_breakpoint(int id, bool on) {
    for (size_t i = 0; i < bps.size(); i++)
        if (bps[i].id == id) { bps[i].enabled = on; sync_bps(); return true; }
    for (size_t i = 0; i < wps.size(); i++)
        if (wps[i].id == id) { wps[i].enabled = on; remark(); return true; }
    return false;
}

Breakpoint *Session::find_breakpoint(int id) {
    for (size_t i = 0; i < bps.size(); i++) if (bps[i].id == id) return &bps[i];
    return 0;
}

int Session::breakpoint_at(uint32_t addr) const {
    for (size_t i = 0; i < bps.size(); i++)
        if (bps[i].enabled && bps[i].resolved && bps[i].addr == (addr & ~1u)) return bps[i].id;
    return -1;
}

bool Session::toggle_breakpoint(const std::string &spec, std::string &msg) {
    uint32_t a;
    std::string e;
    if (!dbg.resolve(spec, cur_file(), a, e)) { msg = "breakpoint: " + e; return false; }
    uint32_t w = a & ~1u;
    bool had = false;
    for (size_t i = 0; i < bps.size();)
        if (bps[i].resolved && bps[i].addr == w) { bps.erase(bps.begin() + i); had = true; } else i++;
    if (had) {
        sync_bps();
        msg = "breakpoint removed at " + addr_text(w);
        return false;
    }
    add_breakpoint(spec, e);
    std::string at = dbg.where(w), ln = dbg.loc(dbg.row_at(w));
    msg = "breakpoint at " + addr_text(w) + strf(" %s %s", at.c_str(), ln.c_str());
    return true;
}

std::string Session::apply_breakpoints() {
    std::string errs;
    int cf = cur_file();
    for (size_t i = 0; i < bps.size(); i++) {
        uint32_t a;
        std::string e;
        Breakpoint &b = bps[i];
        if (dbg.resolve(b.spec, cf, a, e)) { b.addr = a & ~1u; b.resolved = true; b.error.clear(); }
        else { b.resolved = false; b.error = e; errs += (errs.empty() ? "" : "; ") + e; }
    }
    sync_bps();
    return errs;
}

int Session::add_watchpoint(const std::string &expr, int frame, std::string &err) {
    VarItem v;
    if (!evaluate(expr, frame, v, err)) return -1;
    if (!v.lval_mem) { err = "cannot watch " + expr + ": it is not in memory"; return -1; }
    uint32_t n = v.type >= 0 ? dbg.vars.size_of(v.type) : 0;
    if (n == 0 || n > MAX_WATCH_BYTES) { err = strf("cannot watch %s: %u bytes (a watchpoint covers 1..%u)", expr.c_str(), n, MAX_WATCH_BYTES); return -1; }
    return watch_range(expr, v.addr, n, err);
}

int Session::add_watch_address(uint32_t addr, uint32_t size, std::string &err) {
    if (size == 0 || size > MAX_WATCH_BYTES) { err = strf("a watchpoint covers 1..%u bytes", MAX_WATCH_BYTES); return -1; }
    return watch_range(strf("*0x%x", addr), addr, size, err);
}

int Session::watch_range(const std::string &expr, uint32_t addr, uint32_t n, std::string &err) {
    if (addr < m->ram_start || (uint64_t)addr + n > m->ram_end) { err = "cannot watch " + expr + ": outside SRAM"; return -1; }
    Watchpoint w;
    w.id = next_id++;
    w.expr = expr;
    w.addr = addr;
    w.size = n;
    for (uint32_t k = 0; k < n; k++) w.old.push_back(m->peek(addr + k));
    wps.push_back(w);
    remark();
    return w.id;
}

// =============================================================== running
uint64_t Session::irq_total() const {
    uint64_t t = 0;
    for (int v = 0; v < m->board.num_irqs; v++) t += m->irq_hits(v);
    return t;
}
bool Session::irq_taken(uint64_t before) const { return irq_total() != before; }

bool Session::is_call(uint32_t pc, int &len) const {
    std::string t;
    len = m->disasm(pc, t);
    size_t e = t.find(' ');
    std::string op = t.substr(0, e);
    if (m->board.arch == ARCH_ARM) return op == "bl" || op == "blx";
    return op == "call" || op == "rcall" || op == "icall" || op == "eicall";
}

static uint32_t read_le32(const Machine &m, uint32_t a) {
    return (uint32_t)m.peek(a) | (uint32_t)m.peek(a + 1) << 8 | (uint32_t)m.peek(a + 2) << 16 | (uint32_t)m.peek(a + 3) << 24;
}

bool Session::entry_return(uint32_t &ra, uint32_t &sp_after) const {
    if (m->board.arch == ARCH_ARM) {
        uint32_t lr = m->reg(ARM_REG_LR);
        if ((lr & ARM_EXC_RETURN_MASK) != ARM_EXC_RETURN_MASK) return false;
        uint32_t sp = (lr & ARM_EXC_RETURN_PSP) ? m->reg(ArmMachine::ARM_REG_PSP) : m->sp_addr();
        ra = read_le32(*m, sp + 4 * ARM_EXC_FRAME_PC) & ~1u;
        uint32_t xpsr = read_le32(*m, sp + 4 * ARM_EXC_FRAME_XPSR);
        sp_after = sp + 4 * ARM_EXC_FRAME_WORDS + (((xpsr >> ARM_XPSR_ALIGN_BIT) & 1) ? 4 : 0);
        return true;
    }
    dwarf::Machine dm;
    m->dwarf_state(dm);
    uint32_t sp = m->sp_addr(), v = 0;
    for (int k = 0; k < dm.ra_bytes; k++) v = (v << 8) | m->peek(sp + 1 + (uint32_t)k);
    ra = v * (uint32_t)dm.ra_scale;
    sp_after = sp + (uint32_t)dm.ra_bytes;
    return true;
}

void Session::begin_return(uint32_t ra, uint32_t sp_after) {
    ret_addr = ra & ~1u;
    ret_sp = sp_after;
    phase = PH_TO_RETURN;
    sync_bps();
}

void Session::end_return() {
    if (phase != PH_TO_RETURN) return;
    phase = PH_FREE;
    sync_bps();
}

int Session::row_start(uint32_t pc) const {
    int r = dbg.row_at(pc);
    if (r < 0 || dbg.rows[r].end || dbg.rows[r].addr != pc) return -1;
    return r;
}

bool Session::start(RunKind k, std::string &err, uint32_t addr, int frame) {
    pause_req = false;
    watch_hit = -1;
    phase = PH_FREE;
    kind = k;
    until_addr = 0;
    uint32_t pc = m->pc_addr();
    for (size_t i = 0; i < wps.size(); i++) {
        Watchpoint &w = wps[i];
        w.old.clear();
        for (uint32_t b = 0; b < w.size; b++) w.old.push_back(m->peek(w.addr + b));
    }
    switch (k) {
    case RUN_CONTINUE: break;
    case RUN_UNTIL: until_addr = addr & ~1u; break;
    case RUN_STEP_INSN: case RUN_NEXT_INSN: case RUN_STEP_LINE: case RUN_NEXT_LINE: {
        phase = PH_STEPPING;
        int r = dbg.row_at(pc);
        start_file = r >= 0 ? dbg.rows[r].file : -1;
        start_line = r >= 0 ? dbg.rows[r].line : 0;
        const Symbol *f = dbg.func_at(pc);
        start_func = f ? f->addr : 0;
        break;
    }
    case RUN_FINISH: {
        std::vector<StackFrame> bt = backtrace(frame + 2);
        if ((int)bt.size() <= frame + 1 || !bt[frame].cfa) {
            err = "\"finish\" not meaningful in the outermost frame";
            return false;
        }
        begin_return(bt[frame + 1].pc, bt[frame].cfa);
        break;
    }
    }
    m->event.clear();
    m->paused = false;
    sync_bps();
    return true;
}

void Session::finish_stop(StopReason r, int id, const std::string &text, StopInfo &out) {
    executing = false;
    m->paused = true;
    phase = PH_FREE;
    until_addr = 0;
    sync_bps();
    out = StopInfo();
    out.reason = r;
    out.pc = m->pc_addr();
    out.id = id;
    out.text = text;
    last_stop = out;
    if (on_stop) on_stop(out);
}

std::string Session::describe(uint32_t pc) const {
    const Symbol *f = dbg.func_at(pc);
    std::string s = f ? f->name : addr_text(pc) + " in ??";
    int r = dbg.row_at(pc);
    if (r >= 0) s += " at " + dbg.loc(r);
    else if (f) s += " (" + addr_text(pc) + ")";
    return s;
}

bool Session::at_user_breakpoint(StopInfo &out) {
    uint32_t pc = m->pc_addr();
    for (size_t i = 0; i < bps.size(); i++) {
        Breakpoint &b = bps[i];
        if (!b.enabled || !b.resolved || b.addr != (pc & ~1u)) continue;
        if (!b.cond.empty()) {
            VarItem v;
            std::string e;
            bool truth = true;
            if (evaluate(b.cond, 0, v, e)) {
                if (v.type < 0) truth = v.is_float ? v.fnum != 0 : v.num != 0;
                else {
                    VarItem n;
                    truth = evaluate("(" + b.cond + ") != 0", 0, n, e) ? n.num != 0 : true;
                }
            }
            if (!truth) continue;
        }
        b.hits++;
        if (b.ignore) { b.ignore--; continue; }
        int id = b.id;
        bool temp = b.temp;
        std::string text = strf("%sbreakpoint %d, ", temp ? "temporary " : "", id) + describe(pc);
        if (temp) bps.erase(bps.begin() + i);
        finish_stop(StopReason::Breakpoint, id, text, out);
        return true;
    }
    return false;
}

void Session::pause() {
    if (m->paused) return;
    StopInfo s;
    finish_stop(StopReason::Pause, -1, "paused at " + describe(m->pc_addr()), s);
}

// One instruction of a step. On a call that a "next" steps over, or an interrupt taken in the step, it switches
// to running to the return address (the caller then runs freely until it gets there).
bool Session::step_once(StopInfo &out, bool &stopped) {
    stopped = false;
    uint32_t pc0 = m->pc_addr(), sp0 = m->sp_addr();
    int len = 0;
    bool call = is_call(pc0, len);
    if (call && (kind == RUN_NEXT_LINE || kind == RUN_NEXT_INSN) && phase == PH_STEPPING) {
        begin_return(pc0 + (uint32_t)len, sp0);
        return true;
    }
    uint64_t irq0 = irq_total();
    m->paused = false;
    m->step();
    uint32_t pc = m->pc_addr();
    if (watch_hit >= 0) {
        Watchpoint *w = 0;
        for (size_t i = 0; i < wps.size(); i++) if (wps[i].id == watch_hit) w = &wps[i];
        std::string t = w ? strf("watchpoint %d: %s", w->id, w->expr.c_str()) : "watchpoint";
        int id = watch_hit;
        watch_hit = -1;
        finish_stop(StopReason::Watchpoint, id, t, out);
        stopped = true;
        return true;
    }
    if (m->paused && !m->event.empty() && m->event.compare(0, 10, "breakpoint") != 0) {
        finish_stop(StopReason::Fault, -1, m->event, out);
        stopped = true;
        return true;
    }
    m->paused = false;
    if (irq_taken(irq0)) {
        uint32_t ra, spa;
        if (entry_return(ra, spa)) { begin_return(ra, spa); return true; }
    }
    if (kind == RUN_STEP_INSN || kind == RUN_NEXT_INSN) {
        finish_stop(StopReason::Step, -1, describe(pc), out);
        stopped = true;
        return true;
    }
    if (phase == PH_INTO_PROLOGUE) {
        int r = row_start(pc);
        if (r >= 0 && (uint32_t)dbg.rows[r].line != entry_line) {
            finish_stop(StopReason::Step, -1, describe(pc), out);
            stopped = true;
        }
        return true;
    }
    if (call && kind == RUN_STEP_LINE) {
        int r = dbg.row_at(pc);
        if (r < 0) { begin_return(pc0 + (uint32_t)len, sp0); return true; }   // no source there: step over it
        phase = PH_INTO_PROLOGUE;
        entry_line = (uint32_t)dbg.rows[r].line;
        return true;
    }
    int r = row_start(pc);
    if (r >= 0) {
        const DebugInfo::Row &row = dbg.rows[r];
        const Symbol *f = dbg.func_at(pc);
        uint32_t fa = f ? f->addr : 0;
        if (row.file != start_file || row.line != start_line || fa != start_func) {
            if (!at_user_breakpoint(out)) finish_stop(StopReason::Step, -1, describe(pc), out);
            stopped = true;
            return true;
        }
    }
    if (breakpoint_at(pc) >= 0 && at_user_breakpoint(out)) stopped = true;
    return true;
}

bool Session::advance(uint64_t cycles, StopInfo &out) {
    if (m->paused) { out = last_stop; return true; }
    uint64_t end = m->cycles + cycles;
    executing = true;
    for (;;) {
        if (pause_req.exchange(false)) {
            finish_stop(StopReason::Pause, -1, "paused at " + describe(m->pc_addr()), out);
            return true;
        }
        if (m->cycles >= end) { executing = false; return false; }
        if (phase == PH_STEPPING || phase == PH_INTO_PROLOGUE) {
            bool stopped = false;
            step_once(out, stopped);
            if (stopped) return true;
            continue;
        }
        m->run_until(end);
        if (!m->paused) continue;
        uint32_t pc = m->pc_addr();
        if (watch_hit >= 0) {
            Watchpoint *w = 0;
            for (size_t i = 0; i < wps.size(); i++) if (wps[i].id == watch_hit) w = &wps[i];
            std::string t = w ? strf("watchpoint %d: %s", w->id, w->expr.c_str()) : "watchpoint";
            int id = watch_hit;
            watch_hit = -1;
            finish_stop(StopReason::Watchpoint, id, t, out);
            return true;
        }
        bool bp_here = m->has_bp(pc);
        if (!bp_here) {   // the machine stopped on its own: a fault, BKPT, an unknown instruction
            finish_stop(StopReason::Fault, -1, m->event.empty() ? "stopped at " + describe(pc) : m->event, out);
            return true;
        }
        if (phase == PH_TO_RETURN && pc == ret_addr) {
            if (m->sp_addr() >= ret_sp) {
                end_return();
                if (kind == RUN_FINISH || kind == RUN_NEXT_INSN || kind == RUN_STEP_INSN) {
                    finish_stop(StopReason::Step, -1, describe(pc), out);
                    return true;
                }
                phase = PH_STEPPING;   // back in the line being stepped: carry on with it
                m->paused = false;
                m->event.clear();
                int r = row_start(pc);
                if (r >= 0) {   // returned to the start of a line: that is a new line
                    const DebugInfo::Row &row = dbg.rows[r];
                    if (row.file != start_file || row.line != start_line) {
                        finish_stop(StopReason::Step, -1, describe(pc), out);
                        return true;
                    }
                }
                continue;
            }
        }
        if (kind == RUN_UNTIL && until_addr && pc == until_addr) {
            finish_stop(StopReason::Step, -1, describe(pc), out);
            return true;
        }
        if (at_user_breakpoint(out)) return true;
        m->paused = false;   // a breakpoint whose condition is false, or one of ours that did not apply
        m->event.clear();
    }
}

bool Session::run(RunKind k, uint64_t budget, StopInfo &stop, std::string &err, uint32_t addr) {
    if (!start(k, err, addr)) return false;
    if (!advance(budget, stop)) {
        pause();
        stop = last_stop;
        err = "still running after the cycle budget: paused";
        return false;
    }
    return true;
}

// =============================================================== the stack
// avr-gcc (7.3) starts an ISR with "push r1; push r0; in r0,SREG; push r0": its call frame information leaves the
// SREG push out, and it ignores the epilogue's pops. For such a function the stack offset is counted from the code
// instead (pushes and pops from the entry to `lookup_pc`; an ISR body is straight-line around them); the result is
// what to add to the CFA the CFI gives. 0 for any other code.
int Session::avr_isr_hidden(uint32_t lookup_pc, const dwarf::Machine &cur) const {
    if (m->board.arch != ARCH_AVR) return 0;
    const Symbol *f = dbg.func_at(lookup_pc);
    if (!f) return 0;
    for (int k = 0; k < AVR_ISR_PROLOGUE_WORDS; k++)
        if (code_word(f->addr + 2 * (uint32_t)k) != AVR_ISR_PROLOGUE[k]) return 0;
    dwarf::Machine a = cur, b = cur;
    a.pc = f->addr;
    b.pc = lookup_pc;
    uint32_t c_entry = 0, c_here = 0;
    if (!dbg.frames.cfa(a, c_entry) || !dbg.frames.cfa(b, c_here)) return 0;
    // An ISR that sets up a frame (locals, -O0) moves SP with "out SPL/SPH" too, which the CFI does record: there only
    // the SREG push is missing, between the frame set-up and the frame release
    std::vector<uint32_t> sp_writes;
    uint32_t fend = f->addr + std::max<uint32_t>(f->size, 2);
    for (uint32_t pc = f->addr; pc < fend;) {
        uint16_t w = code_word(pc);
        uint32_t io = ((w >> 5) & 0x30) | (w & 0x0F);
        if ((w & AVR_OUT_MASK) == AVR_OUT && (io == AVR_IO_SPL || io == AVR_IO_SPH)) sp_writes.push_back(pc);
        std::string t;
        pc += (uint32_t)std::max(2, m->disasm(pc, t));
    }
    if (!sp_writes.empty()) {
        uint32_t growth = c_entry - cur.sp;   // the CFI's offset at entry ...
        dwarf::Machine c = cur;
        c.pc = f->addr + 2 * AVR_ISR_PROLOGUE_WORDS;
        uint32_t after = 0;
        if (!dbg.frames.cfa(c, after)) return 0;
        int missing = AVR_ISR_PROLOGUE_PUSHES - (int)((after - cur.sp) - growth);   // ... and after the 3 pushes
        size_t first_end = 0;   // the set-up's last SP write, and the release's first one (writes 8 bytes apart or more)
        while (first_end + 1 < sp_writes.size() && sp_writes[first_end + 1] - sp_writes[first_end] < AVR_SP_WRITE_GROUP) first_end++;
        size_t last_start = sp_writes.size() - 1;
        while (last_start > 0 && sp_writes[last_start] - sp_writes[last_start - 1] < AVR_SP_WRITE_GROUP) last_start--;
        bool body = last_start > first_end && lookup_pc > sp_writes[first_end] && lookup_pc <= sp_writes[last_start];
        return body ? missing : 0;   // in the prologue / epilogue of such an ISR: the CFI's answer (may be a byte off)
    }
    int depth = 0;   // bytes pushed since the entry
    for (uint32_t pc = f->addr; pc < lookup_pc;) {
        uint16_t w = code_word(pc);
        if ((w & AVR_PUSH_POP_MASK) == AVR_PUSH) depth++;
        else if ((w & AVR_PUSH_POP_MASK) == AVR_POP) depth--;
        std::string t;
        pc += (uint32_t)std::max(2, m->disasm(pc, t));
    }
    return (int)(c_entry - cur.sp) + depth - (int)(c_here - cur.sp);
}

bool Session::is_avr_isr(uint32_t pc) const {
    if (m->board.arch != ARCH_AVR) return false;
    const Symbol *f = dbg.func_at(pc);
    if (!f) return false;
    for (int k = 0; k < AVR_ISR_PROLOGUE_WORDS; k++)
        if (code_word(f->addr + 2 * (uint32_t)k) != AVR_ISR_PROLOGUE[k]) return false;
    return true;
}

uint16_t Session::code_word(uint32_t a) const { return (uint16_t)(m->peek_code(a) | m->peek_code(a + 1) << 8); }

bool Session::unwind_one(const dwarf::Machine &cur, uint32_t lookup_pc, dwarf::Machine &caller, uint32_t &ra,
                         uint32_t &cfa) const {
    if (dbg.frames.unwind(cur, lookup_pc, caller, ra, cfa)) {
        int fix = avr_isr_hidden(lookup_pc, cur);
        if (fix) {   // the true CFA, and the return address (the interrupted instruction) under it
            cfa += (uint32_t)fix;
            uint32_t v = 0;
            for (int k = 0; k < cur.ra_bytes; k++) v = (v << 8) | cur.byte(cfa - (uint32_t)cur.ra_bytes + 1 + (uint32_t)k);
            ra = v * (uint32_t)cur.ra_scale;
            caller.sp = cfa;
            if (cur.sp_reg < cur.nregs) caller.regs[cur.sp_reg] = cfa;
        }
        return true;
    }
    // no call frame information: at a function's first instruction the return address is still easy to find
    const Symbol *f = dbg.func_at(lookup_pc);
    if (!f || f->addr != (lookup_pc & ~1u) || lookup_pc != cur.pc) return false;
    caller = cur;
    if (cur.ra_big_endian) {   // AVR: on top of the stack
        uint32_t v = 0;
        for (int k = 0; k < cur.ra_bytes; k++) v = (v << 8) | cur.byte(cur.sp + 1 + (uint32_t)k);
        ra = v * (uint32_t)cur.ra_scale;
        cfa = cur.sp + (uint32_t)cur.ra_bytes;
    } else {                   // ARM: in LR
        ra = cur.regs[ARM_REG_LR];
        cfa = cur.sp;
    }
    caller.sp = cfa;
    if (cur.sp_reg < cur.nregs) caller.regs[cur.sp_reg] = cfa;
    return true;
}

dwarf::Machine Session::frame_machine(int frame) const {
    if (frame <= 0) {
        dwarf::Machine M;
        m->dwarf_state(M);
        M.have_cfa = dbg.frames.cfa(M, M.cfa);
        return M;
    }
    std::vector<StackFrame> bt = backtrace(frame + 1);
    if ((int)bt.size() > frame) return bt[frame].regs;
    return frame_machine(0);
}

std::vector<StackFrame> Session::backtrace(int max_frames) const {
    std::vector<StackFrame> out;
    dwarf::Machine cur = frame_machine(0);
    uint32_t lookup = cur.pc;
    bool arm = m->board.arch == ARCH_ARM;
    for (int level = 0; level < max_frames && level < MAX_FRAMES; level++) {
        StackFrame f;
        f.level = level;
        f.pc = cur.pc;
        f.lookup_pc = lookup;
        const Symbol *s = dbg.func_at(lookup);
        f.function = s ? s->name : addr_text(cur.pc);
        int r = dbg.row_at(lookup);
        if (r >= 0) { f.file = dbg.files[dbg.rows[r].file]; f.line = dbg.rows[r].line; }
        dwarf::Machine caller;
        uint32_t ra = 0, cfa = 0;
        bool ok = unwind_one(cur, lookup, caller, ra, cfa);
        f.regs = cur;
        if (ok) { f.cfa = cfa; f.regs.cfa = cfa; f.regs.have_cfa = true; }
        else if (level > 0) f.regs.have_cfa = dbg.frames.cfa(cur, f.regs.cfa);
        out.push_back(f);
        if (!ok || ra == 0 || (s && s->name == "main")) break;
        if (arm && (ra & ARM_EXC_RETURN_MASK) == ARM_EXC_RETURN_MASK) {
            // an exception frame: the interrupted code's registers were stacked by the hardware
            // a thread on the process stack: PSP still points at its frame while handlers run (they use MSP)
            uint32_t sp = (ra & ARM_EXC_RETURN_PSP) ? m->reg(ArmMachine::ARM_REG_PSP) : cfa;
            dwarf::Machine x = caller;
            for (int k = 0; k < 4; k++) x.regs[k] = read_le32(*m, sp + 4 * (uint32_t)k);
            x.regs[ARM_REG_R12] = read_le32(*m, sp + 4 * ARM_EXC_FRAME_R12);
            x.regs[ARM_REG_LR] = read_le32(*m, sp + 4 * ARM_EXC_FRAME_LR);
            uint32_t xpc = read_le32(*m, sp + 4 * ARM_EXC_FRAME_PC) & ~1u;
            uint32_t xpsr = read_le32(*m, sp + 4 * ARM_EXC_FRAME_XPSR);
            x.sp = sp + 4 * ARM_EXC_FRAME_WORDS + (((xpsr >> ARM_XPSR_ALIGN_BIT) & 1) ? 4 : 0);
            x.regs[ARM_REG_SP] = x.sp;
            x.pc = xpc;
            x.regs[ARM_REG_PC] = xpc;
            x.have_cfa = false;
            cur = x;
            lookup = xpc;   // interrupted at this instruction (not after a call)
            continue;
        }
        caller.pc = arm ? ra & ~1u : ra;
        if (arm) caller.regs[ARM_REG_PC] = caller.pc;
        if (caller.pc < m->board.flash_base || caller.pc >= m->board.flash_base + m->flash_size) break;
        if (caller.sp <= cur.sp && level > 0) break;   // no progress: a corrupt stack
        bool isr = is_avr_isr(lookup);
        cur = caller;
        lookup = isr ? caller.pc : caller.pc - 1;   // an interrupt returns to the interrupted instruction itself
    }
    return out;
}

// ============================================================= variables
void Session::classify_globals() {
    const dwarf::Info &V = dbg.vars;
    user_global.assign(V.globals.size(), 0);
    std::set<std::string> words;
    for (size_t f = 0; f < dbg.files.size(); f++) {
        if (!dbg.file_user[f]) continue;
        std::string path;
        const std::vector<std::string> *lines = dbg.source((int)f, path);
        if (!lines) continue;
        for (size_t l = 0; l < lines->size(); l++) {
            const std::string &t = (*lines)[l];
            for (size_t i = 0; i < t.size();) {
                if (isalpha((unsigned char)t[i]) || t[i] == '_') {
                    size_t j = i;
                    while (j < t.size() && (isalnum((unsigned char)t[j]) || t[j] == '_')) j++;
                    words.insert(t.substr(i, j - i));
                    i = j;
                } else i++;
            }
        }
    }
    for (size_t i = 0; i < V.globals.size(); i++) user_global[i] = words.count(V.globals[i].name) != 0;
}

std::vector<VarGroup> Session::scopes(int frame, bool core) {
    std::vector<VarGroup> out;
    dwarf::Info &V = dbg.vars;
    if (V.empty()) return out;
    if (user_global.size() != V.globals.size()) classify_globals();
    dwarf::Machine M;
    uint32_t pc;
    if (frame <= 0) { M = frame_machine(0); pc = m->pc_addr(); }
    else {
        std::vector<StackFrame> bt = backtrace(frame + 1);
        if ((int)bt.size() <= frame) return out;
        M = bt[frame].regs;
        pc = bt[frame].lookup_pc;
    }
    bool arm = m->board.arch == ARCH_ARM;
    std::vector<int> chain = V.scope_at(pc);
    int fn = V.function_of(chain);
    std::set<std::string> in_chain;   // functions (inlined ones too) whose statics are in scope
    std::vector<int> pending;         // lexical blocks merge into the next function group
    for (size_t ci = 0; ci < chain.size(); ci++) {
        const dwarf::Scope &sc = V.scopes[chain[ci]];
        pending.push_back(chain[ci]);
        if (sc.kind == dwarf::Scope::BLOCK && ci + 1 < chain.size()) continue;
        VarGroup g;
        g.kind = sc.kind == dwarf::Scope::INLINED ? VarGroup::INLINED : VarGroup::FUNCTION;
        g.function = sc.name.empty() ? std::string("?") : sc.name;
        g.title = g.function + "()";
        g.call_line = sc.call_line;
        if (sc.kind == dwarf::Scope::INLINED) g.title += sc.call_line ? strf("  inlined at line %u", sc.call_line) : "  inlined";
        g.key = strf("f:%s:%zu", sc.name.c_str(), ci);
        for (size_t pi = 0; pi < pending.size(); pi++) {
            const dwarf::Scope &vs = V.scopes[pending[pi]];
            for (int pass = 0; pass < 2; pass++)   // parameters first
                for (size_t k = 0; k < vs.vars.size(); k++) {
                    const dwarf::Var &v = vs.vars[k];
                    // compiler-made variables are hidden, except "this" (gdb shows it among the arguments)
                    if (v.param != (pass == 0) || (v.artificial && v.name != "this") || v.name.empty() || v.name.compare(0, 2, "__") == 0) continue;
                    dwarf::Location L = V.locate(v, fn, pc, M);
                    VarItem it;
                    uint32_t n = V.size_of(v.type);
                    it.ok = dwarf::Info::read_bytes(L, n ? n : 1, M, it.bytes, &it.known);
                    it.key = strf("v:%d:%s", pending[pi], v.name.c_str());
                    it.name = it.ident = v.name;
                    it.type = v.type;
                    it.frame = frame;
                    it.param = v.param;
                    if (!it.ok) it.why = L.error.empty() ? "unavailable" : L.error;
                    if (L.memory()) { it.where = strf("%04X", L.pieces[0].addr); it.lval_mem = true; it.addr = L.pieces[0].addr; }
                    else if (it.ok && L.pieces.size() == 1 && L.pieces[0].kind == dwarf::Piece::REG) {
                        it.where = strf("r%u", L.pieces[0].addr);
                        if (frame <= 0) it.lval_reg = (int)L.pieces[0].addr;
                    }
                    g.vars.push_back(it);
                }
        }
        pending.clear();
        in_chain.insert(sc.name);
        out.push_back(g);
    }
    VarGroup st, gl, co;
    st.kind = VarGroup::STATICS; st.key = "statics"; st.title = "statics";
    gl.kind = VarGroup::GLOBALS; gl.key = "globals"; gl.title = "globals";
    co.kind = VarGroup::CORE; co.key = "core";
    for (size_t i = 0; i < V.globals.size(); i++) {
        const dwarf::Global &g = V.globals[i];
        if (g.addr < m->ram_start || g.addr >= m->ram_end) continue;
        VarGroup *into;
        if (!g.owner.empty()) {
            if (!in_chain.count(g.owner)) continue;
            into = &st;
        } else if (user_global[i]) into = &gl;
        else {
            into = &co;
            if (!core) continue;
        }
        VarItem it;
        uint32_t n = V.size_of(g.type);
        for (uint32_t k = 0; k < (n ? n : 1) && g.addr + k < m->ram_end; k++) it.bytes.push_back(m->peek(g.addr + k));
        it.key = strf("g:%s:%s", g.owner.c_str(), g.name.c_str());
        it.name = g.owner.empty() ? g.name : g.owner + "()::" + g.name;
        it.ident = g.name;
        it.type = g.type;
        it.where = strf(arm ? "%08X" : "%04X", g.addr);
        it.lval_mem = true;
        it.addr = g.addr;
        it.frame = frame;
        into->vars.push_back(it);
    }
    for (size_t i = 0; i < V.globals.size(); i++) if (V.globals[i].owner.empty()) co.count++;
    co.title = strf("Arduino core / library globals (%d)", co.count);
    if (!st.vars.empty()) out.push_back(st);
    if (!gl.vars.empty()) out.push_back(gl);
    if (co.count) out.push_back(co);
    return out;
}

bool Session::expandable(const VarItem &v) const {
    uint32_t a = 0;
    return v.ok && v.type >= 0 && v.fixed.empty() && (dbg.vars.aggregate(v.type) || pointee_aggregate(v, a) >= 0);
}

int Session::pointee_aggregate(const VarItem &v, uint32_t &addr) const {
    const dwarf::Info &V = dbg.vars;
    int st = v.type >= 0 ? V.strip(v.type) : -1;
    if (st < 0 || (V.types[st].kind != dwarf::K_POINTER && V.types[st].kind != dwarf::K_REF) || v.bytes.empty()) return -1;
    int tt = V.types[st].target;
    int ts = V.strip(tt);
    if (ts < 0 || (V.types[ts].kind != dwarf::K_STRUCT && V.types[ts].kind != dwarf::K_UNION) || !V.aggregate(tt)) return -1;
    if (!v.known.empty() && !dwarf::Info::known_range(&v.known[0], (uint32_t)v.known.size(), 0, (uint32_t)v.bytes.size())) return -1;
    addr = (uint32_t)dwarf::Info::load_int(&v.bytes[0], (uint32_t)std::min<size_t>(v.bytes.size(), sizeof(uint32_t)), false);
    if (addr == 0 || V.size_of(tt) > MAX_READ) return -1;   // a null pointer has nothing to show
    return tt;
}

std::string Session::type_text(const VarItem &v) const { return v.type >= 0 ? dbg.vars.type_name(v.type) : ""; }

std::vector<VarItem> Session::children(const VarItem &v) {
    std::vector<VarItem> out;
    if (!expandable(v)) return out;
    dwarf::Info &V = dbg.vars;
    uint32_t pa = 0;
    int pt = V.aggregate(v.type) ? -1 : pointee_aggregate(v, pa);
    if (pt >= 0) {   // a pointer: the object it points to, read from memory, stands in for it
        VarItem obj;
        obj.key = v.key + "/*";
        obj.name = "*" + v.name;
        obj.type = pt;
        obj.frame = v.frame;
        obj.ok = true;
        obj.lval_mem = true;
        obj.addr = pa;
        uint32_t n = V.size_of(pt);
        for (uint32_t k = 0; k < n; k++) obj.bytes.push_back(m->peek(pa + k));
        return children(obj);
    }
    dwarf::Machine M = frame_machine(0);
    uint32_t n = V.size_of(v.type);
    const uint8_t *km = v.known.empty() ? 0 : &v.known[0];
    std::vector<dwarf::Info::Child> kids = V.children(v.type, n);
    for (size_t i = 0; i < kids.size(); i++) {
        const dwarf::Info::Child &c = kids[i];
        uint32_t cs = V.size_of(c.type);
        VarItem it;
        it.key = v.key + "/" + c.name;
        it.name = c.name;
        it.type = c.type;
        it.frame = v.frame;
        if (c.offset < v.bytes.size()) it.bytes.assign(v.bytes.begin() + c.offset, v.bytes.begin() + std::min<size_t>(v.bytes.size(), c.offset + cs));
        if (c.offset < v.known.size()) it.known.assign(v.known.begin() + c.offset, v.known.begin() + std::min<size_t>(v.known.size(), c.offset + cs));
        it.ok = dwarf::Info::known_range(km, (uint32_t)v.bytes.size(), c.offset, std::max<uint32_t>(1, cs));
        if (!it.ok) it.why = "optimized out";
        if (v.lval_mem && !c.member) { it.lval_mem = true; it.addr = v.addr + c.offset; }
        if (v.lval_mem && c.member && !c.member->bit_size) { it.lval_mem = true; it.addr = v.addr + c.offset; }
        if (c.member && c.member->bit_size && !v.bytes.empty()) {
            it.fixed = V.member_value(*c.member, &v.bytes[0], (uint32_t)v.bytes.size(), M, 1);
            it.bit_size = c.member->bit_size;
            it.ok = true;
        }
        out.push_back(it);
    }
    return out;
}

std::string Session::value_text(const VarItem &v) {
    if (!v.ok) return "<" + v.why + ">";
    if (!v.fixed.empty()) return v.fixed;
    if (v.type < 0) return v.is_float ? strf("%g", v.fnum) : strf("%lld", (long long)v.num);
    dwarf::Machine M = frame_machine(0);
    const uint8_t *km = v.known.empty() ? 0 : &v.known[0];
    return dbg.vars.format(v.type, v.bytes.empty() ? 0 : &v.bytes[0], (uint32_t)v.bytes.size(), M, 0, km);
}

// ============================================================ expressions
class ExprParser {
public:
    ExprParser(Session &s, int frame, const std::string &text) : S(s), V(s.dbg.vars), fr(frame), t(text) {
        if (frame <= 0) { M = s.frame_machine(0); pc = s.m->pc_addr(); }
        else {
            std::vector<StackFrame> bt = s.backtrace(frame + 1);
            if ((int)bt.size() > frame) { M = bt[frame].regs; pc = bt[frame].lookup_pc; }
            else { M = s.frame_machine(0); pc = s.m->pc_addr(); fr = 0; }
        }
    }
    bool parse(VarItem &out, std::string &err) {
        if (t.size() > MAX_EXPR_LEN) { err = "expression too long"; return false; }
        if (!expr(out, 0)) { err = error.empty() ? "syntax error" : error; return false; }
        skip_ws();
        if (p < t.size()) { err = "unexpected '" + t.substr(p, 12) + "'"; return false; }
        return true;
    }
    // the value as a number (integers and floating point), for arithmetic and assignment
    bool number(const VarItem &v, bool &isf, int64_t &i, double &f) {
        if (!v.ok) { error = "value " + v.why; return false; }
        if (v.type < 0) { isf = v.is_float; i = v.num; f = v.fnum; return true; }
        int st = V.strip(v.type);
        if (st < 0) { error = "no type"; return false; }
        const dwarf::Type &ty = V.types[st];
        for (size_t k = 0; k < v.known.size(); k++) if (!v.known[k]) { error = "value optimized out"; return false; }
        if (ty.kind == dwarf::K_ARRAY) {   // an array is its address
            if (!v.lval_mem) { error = "array not in memory"; return false; }
            isf = false; i = v.addr; f = (double)i; return true;
        }
        if (ty.kind == dwarf::K_STRUCT || ty.kind == dwarf::K_UNION) { error = "not a scalar value"; return false; }
        uint32_t n = std::min<uint32_t>((uint32_t)v.bytes.size(), ty.size ? ty.size : (uint32_t)v.bytes.size());
        const uint8_t *b = v.bytes.empty() ? 0 : &v.bytes[0];
        if (!b) { error = "no value"; return false; }
        if (ty.kind == dwarf::K_BASE && ty.enc == dwarf::E_FLOAT) {
            isf = true;
            if (n == 4) { float x; memcpy(&x, b, 4); f = x; }
            else if (n == 8) { double x; memcpy(&x, b, 8); f = x; }
            else { error = "unsupported float size"; return false; }
            i = (int64_t)f;
            return true;
        }
        bool sign = ty.kind == dwarf::K_BASE && (ty.enc == dwarf::E_SIGNED || ty.enc == dwarf::E_SCHAR);
        if (ty.kind == dwarf::K_ENUM) sign = true;
        isf = false;
        i = (int64_t)dwarf::Info::load_int(b, n, sign);
        f = (double)i;
        return true;
    }

private:
    Session &S;
    dwarf::Info &V;
    int fr;
    std::string t;
    size_t p = 0;
    int depth = 0;
    dwarf::Machine M;
    uint32_t pc = 0;
    std::string error;

    void skip_ws() { while (p < t.size() && isspace((unsigned char)t[p])) p++; }
    bool peek_is(const char *s) {
        skip_ws();
        size_t n = strlen(s);
        return t.compare(p, n, s) == 0;
    }
    bool eat(const char *s) {
        if (!peek_is(s)) return false;
        size_t n = strlen(s);
        // "&" must not eat "&&", "<" not "<<" or "<=", ...
        if (n == 1 && p + 1 < t.size()) {
            char c = t[p], d = t[p + 1];
            if ((c == '&' && d == '&') || (c == '|' && d == '|') || (c == '<' && (d == '<' || d == '=')) ||
                (c == '>' && (d == '>' || d == '=')) || (c == '=' && d == '=') || (c == '!' && d == '=') ||
                (c == '-' && d == '>'))
                return false;
        }
        p += n;
        return true;
    }
    static VarItem num_item(int64_t v) { VarItem r; r.num = v; r.fnum = (double)v; return r; }
    static VarItem float_item(double v) { VarItem r; r.is_float = true; r.fnum = v; r.num = (int64_t)v; return r; }

    // precedence levels, loosest first
    bool expr(VarItem &out, int level) {
        static const char *const OPS[][4] = {{"||"}, {"&&"}, {"|"}, {"^"}, {"&"}, {"==", "!="}, {"<=", ">=", "<", ">"},
                                             {"<<", ">>"}, {"+", "-"}, {"*", "/", "%"}};
        static const int LEVELS = (int)(sizeof(OPS) / sizeof(OPS[0]));
        if (level >= LEVELS) return unary(out);
        if (!expr(out, level + 1)) return false;
        for (;;) {
            const char *op = 0;
            for (int k = 0; k < 4 && OPS[level][k]; k++) if (eat(OPS[level][k])) { op = OPS[level][k]; break; }
            if (!op) return true;
            VarItem rhs;
            if (!expr(rhs, level + 1)) return false;
            if (!binary(op, out, rhs)) return false;
        }
    }
    bool binary(const std::string &op, VarItem &a, const VarItem &b) {
        bool fa, fb;
        int64_t ia, ib;
        double xa, xb;
        if (!number(a, fa, ia, xa) || !number(b, fb, ib, xb)) return false;
        bool fl = fa || fb;
        if (op == "||") { a = num_item((fl ? (xa != 0 || xb != 0) : (ia || ib)) ? 1 : 0); return true; }
        if (op == "&&") { a = num_item((fl ? (xa != 0 && xb != 0) : (ia && ib)) ? 1 : 0); return true; }
        if (op == "==") { a = num_item(fl ? xa == xb : ia == ib); return true; }
        if (op == "!=") { a = num_item(fl ? xa != xb : ia != ib); return true; }
        if (op == "<") { a = num_item(fl ? xa < xb : ia < ib); return true; }
        if (op == "<=") { a = num_item(fl ? xa <= xb : ia <= ib); return true; }
        if (op == ">") { a = num_item(fl ? xa > xb : ia > ib); return true; }
        if (op == ">=") { a = num_item(fl ? xa >= xb : ia >= ib); return true; }
        if (fl && (op == "|" || op == "^" || op == "&" || op == "<<" || op == ">>" || op == "%")) {
            error = "integer operator on a floating point value";
            return false;
        }
        uint64_t ua = (uint64_t)ia, ub = (uint64_t)ib;
        if (op == "|") { a = num_item((int64_t)(ua | ub)); return true; }
        if (op == "^") { a = num_item((int64_t)(ua ^ ub)); return true; }
        if (op == "&") { a = num_item((int64_t)(ua & ub)); return true; }
        if (op == "<<") { a = num_item(ib >= 0 && ib < 64 ? (int64_t)(ua << ib) : 0); return true; }
        if (op == ">>") { a = num_item(ib >= 0 && ib < 64 ? ia >> ib : 0); return true; }
        if (op == "+") { a = fl ? float_item(xa + xb) : num_item((int64_t)(ua + ub)); return true; }
        if (op == "-") { a = fl ? float_item(xa - xb) : num_item((int64_t)(ua - ub)); return true; }
        if (op == "*") { a = fl ? float_item(xa * xb) : num_item((int64_t)(ua * ub)); return true; }
        if (op == "/") {
            if (fl) { a = float_item(xa / xb); return true; }
            if (ib == 0) { error = "division by zero"; return false; }
            a = num_item(ib == -1 ? (int64_t)(0 - ua) : ia / ib);
            return true;
        }
        if (op == "%") {
            if (ib == 0) { error = "division by zero"; return false; }
            a = num_item(ib == -1 ? 0 : ia % ib);
            return true;
        }
        error = "unknown operator " + op;
        return false;
    }
    bool unary(VarItem &out) {
        if (++depth > MAX_EXPR_DEPTH) { error = "expression nested too deeply"; return false; }
        bool r = unary_inner(out);
        depth--;
        return r;
    }
    bool unary_inner(VarItem &out) {
        if (eat("-")) {
            if (!unary(out)) return false;
            bool f; int64_t i; double x;
            if (!number(out, f, i, x)) return false;
            out = f ? float_item(-x) : num_item((int64_t)(0 - (uint64_t)i));
            return true;
        }
        if (eat("+")) return unary(out);
        if (eat("!")) {
            if (!unary(out)) return false;
            bool f; int64_t i; double x;
            if (!number(out, f, i, x)) return false;
            out = num_item(f ? x == 0 : i == 0);
            return true;
        }
        if (eat("~")) {
            if (!unary(out)) return false;
            bool f; int64_t i; double x;
            if (!number(out, f, i, x)) return false;
            if (f) { error = "~ on a floating point value"; return false; }
            out = num_item(~i);
            return true;
        }
        if (eat("*")) { if (!unary(out)) return false; return deref(out); }
        if (eat("&")) {
            if (!unary(out)) return false;
            if (!out.lval_mem) { error = "attempt to take the address of a value not in memory"; return false; }
            std::string tn = out.type >= 0 ? V.type_name(out.type) : "void";
            VarItem r = num_item(out.addr);
            r.fixed = strf("(%s *) 0x%X", tn.c_str(), out.addr);
            out = r;
            return true;
        }
        if (peek_is("sizeof") && (p + 6 >= t.size() || !(isalnum((unsigned char)t[p + 6]) || t[p + 6] == '_'))) {
            p += 6;
            if (!unary(out)) return false;
            out = num_item(out.type >= 0 ? V.size_of(out.type) : 8);
            return true;
        }
        return postfix(out);
    }
    bool postfix(VarItem &out) {
        if (!primary(out)) return false;
        for (;;) {
            if (eat("->")) { if (!deref(out) || !member(out)) return false; continue; }
            if (eat(".")) { if (!member(out)) return false; continue; }
            if (eat("[")) {
                VarItem ix;
                if (!expr(ix, 0)) return false;
                if (!eat("]")) { error = "expected ]"; return false; }
                bool f; int64_t i; double x;
                if (!number(ix, f, i, x)) return false;
                if (!index(out, i)) return false;
                continue;
            }
            return true;
        }
    }
    bool ident(std::string &id) {
        skip_ws();
        size_t s = p;
        while (p < t.size() && (isalnum((unsigned char)t[p]) || t[p] == '_' ||
                                (t[p] == ':' && p + 1 < t.size() && t[p + 1] == ':' && (p += 1)))) p++;
        if (s == p || isdigit((unsigned char)t[s])) { p = s; return false; }
        id = t.substr(s, p - s);
        return true;
    }
    bool primary(VarItem &out) {
        skip_ws();
        if (p >= t.size()) { error = "expression ends early"; return false; }
        char c = t[p];
        if (c == '(') {
            p++;
            if (!expr(out, 0)) return false;
            if (!eat(")")) { error = "expected )"; return false; }
            return true;
        }
        if (isdigit((unsigned char)c) || (c == '.' && p + 1 < t.size() && isdigit((unsigned char)t[p + 1]))) {
            const char *b = t.c_str() + p;
            char *e = 0;
            bool fl = false;
            for (size_t k = p; k < t.size() && (isalnum((unsigned char)t[k]) || t[k] == '.'); k++)
                if (t[k] == '.' || ((t[k] == 'e' || t[k] == 'E') && !(t.compare(p, 2, "0x") == 0 || t.compare(p, 2, "0X") == 0))) fl = true;
            if (fl) { double v = strtod(b, &e); out = float_item(v); }
            else { unsigned long long v = strtoull(b, &e, 0); out = num_item((int64_t)v); }
            p += (size_t)(e - b);
            while (p < t.size() && (t[p] == 'u' || t[p] == 'U' || t[p] == 'l' || t[p] == 'L' || t[p] == 'f' || t[p] == 'F')) p++;
            return true;
        }
        if (c == '\'') {
            p++;
            if (p >= t.size()) { error = "unterminated character"; return false; }
            int ch = (unsigned char)t[p++];
            if (ch == '\\' && p < t.size()) {
                char e = t[p++];
                ch = e == 'n' ? '\n' : e == 't' ? '\t' : e == 'r' ? '\r' : e == '0' ? 0 : (unsigned char)e;
            }
            if (p >= t.size() || t[p] != '\'') { error = "unterminated character"; return false; }
            p++;
            out = num_item(ch);
            return true;
        }
        if (c == '$') {
            p++;
            std::string id;
            if (!ident(id)) { error = "expected a register name after $"; return false; }
            return reg(id, out);
        }
        std::string id;
        if (!ident(id)) { error = std::string("unexpected '") + c + "'"; return false; }
        if (id == "true") { out = num_item(1); return true; }
        if (id == "false") { out = num_item(0); return true; }
        return lookup(id, out);
    }
    bool reg(const std::string &id, VarItem &out) {
        std::string l = id;
        for (size_t i = 0; i < l.size(); i++) l[i] = (char)tolower((unsigned char)l[i]);
        if (l == "pc") { out = num_item(M.pc); out.fixed = S.addr_text(M.pc); return true; }
        if (l == "sp") { out = num_item(M.sp); out.fixed = S.addr_text(M.sp); return true; }
        Machine &mm = *S.m;
        for (int i = 0; i < mm.reg_count(); i++) {
            std::string n = mm.reg_info(i).name;
            for (size_t k = 0; k < n.size(); k++) n[k] = (char)tolower((unsigned char)n[k]);
            if (n != l) continue;
            uint32_t v = mm.reg(i);
            if (fr > 0 && i < M.nregs && M.reg_bytes == 4) v = M.regs[i];   // ARM: the frame's own (restored) value
            if (fr > 0 && i < M.nregs && M.reg_bytes == 1) v = M.regs[i];
            out = num_item(v);
            if (fr <= 0) out.lval_reg = -2 - i;   // a machine register (assign writes it)
            return true;
        }
        error = "no register $" + id;
        return false;
    }
    bool lookup(const std::string &id, VarItem &out) {
        std::vector<int> chain = V.scope_at(pc);
        int fn = V.function_of(chain);
        std::set<std::string> fns;
        for (size_t ci = 0; ci < chain.size(); ci++) {
            const dwarf::Scope &sc = V.scopes[chain[ci]];
            fns.insert(sc.name);
            for (size_t k = 0; k < sc.vars.size(); k++) {
                const dwarf::Var &v = sc.vars[k];
                if (v.name != id) continue;
                dwarf::Location L = V.locate(v, fn, pc, M);
                uint32_t n = V.size_of(v.type);
                out = VarItem();
                out.name = out.ident = id;
                out.type = v.type;
                out.frame = fr;
                out.ok = dwarf::Info::read_bytes(L, n ? n : 1, M, out.bytes, &out.known);
                if (!out.ok) out.why = L.error.empty() ? "unavailable" : L.error;
                if (L.memory()) { out.lval_mem = true; out.addr = L.pieces[0].addr; }
                else if (out.ok && L.pieces.size() == 1 && L.pieces[0].kind == dwarf::Piece::REG && fr <= 0) out.lval_reg = (int)L.pieces[0].addr;
                return true;
            }
        }
        // inside a member function, a member of the object: "_counter" is this->_counter (C++ name lookup)
        if (id != "this" && id.find("::") == std::string::npos) {
            std::string saved = error;
            VarItem self;
            if (lookup("this", self) && deref(self) && member_named(self, id)) { out = self; out.name = id; return true; }
            error = saved;
        }
        // statics of the functions in scope ("step", or "loop::step" from anywhere), then globals
        std::string owner, name = id;
        size_t cc = id.rfind("::");
        if (cc != std::string::npos) { owner = id.substr(0, cc); name = id.substr(cc + 2); }
        const dwarf::Global *hit = 0;
        for (size_t i = 0; i < V.globals.size() && !hit; i++) {
            const dwarf::Global &g = V.globals[i];
            if (g.name != name) continue;
            if (!owner.empty() ? g.owner == owner : (!g.owner.empty() && fns.count(g.owner))) hit = &g;
        }
        for (size_t i = 0; i < V.globals.size() && !hit && owner.empty(); i++)
            if (V.globals[i].name == name && V.globals[i].owner.empty()) hit = &V.globals[i];
        if (hit) {
            out = VarItem();
            out.name = id;
            out.ident = hit->name;
            out.type = hit->type;
            out.frame = fr;
            uint32_t n = V.size_of(hit->type);
            for (uint32_t k = 0; k < (n ? n : 1) && k < MAX_READ; k++) out.bytes.push_back(S.m->peek(hit->addr + k));
            out.lval_mem = true;
            out.addr = hit->addr;
            return true;
        }
        // ELF symbols without DWARF: an object's bytes as a number, a function's address
        const Symbol *o = DebugInfo::find_in(S.dbg.objs, id);
        if (o) {
            uint64_t v = 0;
            for (uint32_t k = 0; k < o->size && k < 8; k++) v |= (uint64_t)S.m->peek(o->addr + k) << (8 * k);
            out = num_item((int64_t)v);
            out.name = id;
            out.lval_mem = o->size > 0;
            out.addr = o->addr;
            return true;
        }
        const Symbol *f = DebugInfo::find_in(S.dbg.funcs, id);
        if (f) { out = num_item(f->addr); out.fixed = S.addr_text(f->addr) + " <" + f->name + ">"; return true; }
        error = "No symbol \"" + id + "\" in current context.";
        return false;
    }
    bool deref(VarItem &v) {
        int st = v.type >= 0 ? V.strip(v.type) : -1;
        if (st >= 0 && V.types[st].kind == dwarf::K_ARRAY) return index(v, 0);
        if (st < 0 || (V.types[st].kind != dwarf::K_POINTER && V.types[st].kind != dwarf::K_REF)) {
            error = "attempt to take the contents of a non-pointer value";
            return false;
        }
        bool f; int64_t i; double x;
        if (!number(v, f, i, x)) return false;
        int tt = V.types[st].target;
        if (tt < 0) { error = "attempt to take the contents of a void pointer"; return false; }
        return at_address((uint32_t)i, tt, (v.name.empty() ? std::string("*?") : "*" + v.name), v);
    }
    bool at_address(uint32_t a, int type, const std::string &name, VarItem &out) {
        uint32_t n = V.size_of(type);
        if (n == 0) n = 1;
        if (n > MAX_READ) { error = "value too large"; return false; }
        VarItem r;
        r.name = name;
        r.type = type;
        r.frame = fr;
        for (uint32_t k = 0; k < n; k++) r.bytes.push_back(S.m->peek(a + k));
        r.lval_mem = true;
        r.addr = a;
        out = r;
        return true;
    }
    bool member(VarItem &v) {
        std::string id;
        if (!ident(id)) { error = "expected a member name"; return false; }
        return member_named(v, id);
    }
    bool member_named(VarItem &v, const std::string &id) {
        int st = v.type >= 0 ? V.strip(v.type) : -1;
        if (st < 0 || (V.types[st].kind != dwarf::K_STRUCT && V.types[st].kind != dwarf::K_UNION)) {
            error = "attempt to extract a component of a value that is not a structure";
            return false;
        }
        const dwarf::Type &ty = V.types[st];
        for (size_t k = 0; k < ty.members.size(); k++) {
            const dwarf::Member &mb = ty.members[k];
            if (mb.name != id) continue;
            VarItem r;
            r.name = v.name + "." + id;
            r.type = mb.type;
            r.frame = v.frame;
            uint32_t ms = V.size_of(mb.type);
            if (mb.offset < v.bytes.size()) r.bytes.assign(v.bytes.begin() + mb.offset, v.bytes.begin() + std::min<size_t>(v.bytes.size(), mb.offset + ms));
            if (mb.offset < v.known.size()) r.known.assign(v.known.begin() + mb.offset, v.known.begin() + std::min<size_t>(v.known.size(), mb.offset + ms));
            r.ok = v.ok;
            r.why = v.why;
            if (mb.bit_size) {
                if (v.bytes.empty()) { error = "no value"; return false; }
                uint64_t raw = dwarf::Info::load_int(&v.bytes[0] + std::min<size_t>(mb.offset, v.bytes.size() - 1),
                                                     (uint32_t)std::min<size_t>(8, v.bytes.size() - std::min<size_t>(mb.offset, v.bytes.size() - 1)), false);
                uint64_t val = (raw >> mb.bit_offset) & ((mb.bit_size >= 64) ? ~0ull : ((1ull << mb.bit_size) - 1));
                r = num_item((int64_t)val);
                r.name = v.name + "." + id;
                return (v = r, true);
            }
            if (v.lval_mem) { r.lval_mem = true; r.addr = v.addr + mb.offset; }
            v = r;
            return true;
        }
        error = "there is no member named " + id;
        return false;
    }
    bool index(VarItem &v, int64_t i) {
        int st = v.type >= 0 ? V.strip(v.type) : -1;
        if (st >= 0 && V.types[st].kind == dwarf::K_ARRAY) {
            const dwarf::Type &ty = V.types[st];
            uint32_t n = V.size_of(v.type);
            if (ty.dims.size() > 1 || (i >= 0 && (uint64_t)i < MAX_INDEX_CHILDREN)) {
                std::vector<dwarf::Info::Child> kids = V.children(v.type, n);
                if (i < 0 || (uint64_t)i >= kids.size()) {
                    if (ty.dims.size() > 1 || !v.lval_mem) { error = strf("index %lld out of range", (long long)i); return false; }
                } else {
                    const dwarf::Info::Child &c = kids[(size_t)i];
                    uint32_t cs = V.size_of(c.type);
                    VarItem r;
                    r.name = v.name + strf("[%lld]", (long long)i);
                    r.type = c.type;
                    r.frame = v.frame;
                    if (c.offset < v.bytes.size()) r.bytes.assign(v.bytes.begin() + c.offset, v.bytes.begin() + std::min<size_t>(v.bytes.size(), c.offset + cs));
                    if (c.offset < v.known.size()) r.known.assign(v.known.begin() + c.offset, v.known.begin() + std::min<size_t>(v.known.size(), c.offset + cs));
                    r.ok = v.ok;
                    r.why = v.why;
                    if (v.lval_mem) { r.lval_mem = true; r.addr = v.addr + c.offset; }
                    v = r;
                    return true;
                }
            }
            if (!v.lval_mem) { error = "array not in memory"; return false; }
            int et = ty.target;
            uint32_t es = V.size_of(et);
            return at_address(v.addr + (uint32_t)((int64_t)es * i), et, v.name + strf("[%lld]", (long long)i), v);
        }
        if (st >= 0 && V.types[st].kind == dwarf::K_POINTER) {
            bool f; int64_t a; double x;
            if (!number(v, f, a, x)) return false;
            int et = V.types[st].target;
            if (et < 0) { error = "cannot index a void pointer"; return false; }
            uint32_t es = V.size_of(et);
            return at_address((uint32_t)(a + (int64_t)es * i), et, v.name + strf("[%lld]", (long long)i), v);
        }
        error = "cannot subscript something that is not an array or a pointer";
        return false;
    }
};

bool Session::evaluate(const std::string &expr, int frame, VarItem &out, std::string &err) {
    ExprParser P(*this, frame, expr);
    if (!P.parse(out, err)) return false;
    if (out.name.empty()) out.name = expr;
    out.key = "e:" + expr;
    out.frame = frame;
    return true;
}

bool Session::assign(const std::string &lhs, const std::string &rhs, int frame, std::string &err) {
    VarItem v;
    if (!evaluate(lhs, frame, v, err)) return false;
    return set_value(v, rhs, err);
}

bool Session::set_value(const VarItem &v, const std::string &value, std::string &err) {
    VarItem r;
    if (!evaluate(value, v.frame, r, err)) return false;
    ExprParser P(*this, v.frame, "");
    bool isf;
    int64_t i;
    double f;
    if (!P.number(r, isf, i, f)) { err = "the new value is not a number"; return false; }
    // registers ($r0, $pc ...)
    if (v.lval_reg <= -2) { m->set_reg(-2 - v.lval_reg, (uint32_t)(isf ? (int64_t)f : i)); return true; }
    uint32_t n = v.type >= 0 ? dbg.vars.size_of(v.type) : 0;
    if (n == 0 || n > 8) { err = "cannot assign to this value"; return false; }
    std::vector<uint8_t> b(n, 0);
    int st = dbg.vars.strip(v.type);
    bool fl = st >= 0 && dbg.vars.types[st].kind == dwarf::K_BASE && dbg.vars.types[st].enc == dwarf::E_FLOAT;
    if (fl && n == 4) { float x = (float)(isf ? f : (double)i); memcpy(&b[0], &x, 4); }
    else if (fl && n == 8) { double x = isf ? f : (double)i; memcpy(&b[0], &x, 8); }
    else {
        uint64_t u = (uint64_t)(isf ? (int64_t)f : i);
        for (uint32_t k = 0; k < n; k++) b[k] = (uint8_t)(u >> (8 * k));
    }
    if (v.lval_mem) return write_memory(v.addr, b) ? true : (err = "cannot write memory there", false);
    if (v.lval_reg >= 0 && v.frame <= 0) {
        dwarf::Machine M;
        m->dwarf_state(M);
        if (M.reg_bytes == 1) for (uint32_t k = 0; k < n; k++) m->set_reg(v.lval_reg + (int)k, b[k]);
        else {
            uint32_t w = 0;
            for (uint32_t k = 0; k < n && k < 4; k++) w |= (uint32_t)b[k] << (8 * k);
            m->set_reg(v.lval_reg, w);
        }
        return true;
    }
    err = "cannot assign: the value is not in memory or in a register of the innermost frame";
    return false;
}

// =========================================================== memory, code
bool Session::read_memory(uint32_t addr, size_t n, std::vector<uint8_t> &out) const {
    out.clear();
    if (n > MAX_READ) return false;
    for (size_t i = 0; i < n; i++) out.push_back(m->peek(addr + (uint32_t)i));
    return true;
}

bool Session::write_memory(uint32_t addr, const std::vector<uint8_t> &bytes) {
    for (size_t i = 0; i < bytes.size(); i++) {
        uint32_t a = addr + (uint32_t)i;
        if (a < m->ram_start || a >= m->ram_end) {
            if (m->board.arch == ARCH_AVR && a < m->ram_start) { m->poke(a, bytes[i]); continue; }   // registers, I/O
            return false;
        }
        m->poke(a, bytes[i]);
        if (m->on_watch) m->on_watch(m->watch_ctx, a);   // the watch logs record writes from the debugger too
    }
    return true;
}

bool Session::read_target(uint32_t addr, size_t n, std::vector<uint8_t> &out) const {
    out.clear();
    if (n > MAX_READ) return false;
    for (size_t i = 0; i < n; i++) {
        uint32_t a = addr + (uint32_t)i;
        if (m->board.arch == ARCH_ARM) { out.push_back(m->peek(a)); continue; }
        if (a < AVR_DATA_SPACE) {
            if (a >= m->flash_size) break;
            out.push_back(m->peek_code(a));
        } else if (a < AVR_EEPROM_SPACE) out.push_back(m->peek(a - AVR_DATA_SPACE));
        else break;   // EEPROM: not readable this way (info peripherals shows its use)
    }
    return true;
}

bool Session::write_target(uint32_t addr, const std::vector<uint8_t> &b) {
    if (b.empty()) return true;
    if (m->board.arch == ARCH_AVR) {
        if (addr < AVR_DATA_SPACE) return write_flash(addr, b);
        if (addr < AVR_EEPROM_SPACE) return write_memory(addr - AVR_DATA_SPACE, b);
        return false;
    }
    uint32_t fb = m->board.flash_base;
    if (addr >= fb && (uint64_t)addr + b.size() <= (uint64_t)fb + m->flash_size) return write_flash(addr, b);
    return write_memory(addr, b);
}

uint32_t Session::target_data(uint32_t data_addr) const { return m->board.arch == ARCH_AVR ? data_addr + AVR_DATA_SPACE : data_addr; }

bool Session::write_flash(uint32_t addr, const std::vector<uint8_t> &bytes) {
    uint32_t base = m->board.flash_base;
    if (addr < base || (uint64_t)addr + bytes.size() > (uint64_t)base + m->flash_size) return false;
    std::vector<uint8_t> img(m->flash_size);
    for (uint32_t i = 0; i < m->flash_size; i++) img[i] = m->peek_code(base + i);
    std::copy(bytes.begin(), bytes.end(), img.begin() + (addr - base));
    m->set_flash(img);
    return true;
}

std::string Session::symbol_at(uint32_t addr) const {
    std::string w = dbg.where(addr);
    return w.empty() ? "" : "<" + w + ">";
}

std::string Session::disassemble_one(uint32_t addr, int &len) const {
    std::string t;
    len = m->disasm(addr, t);
    return t;
}

bool Session::source_at(uint32_t pc, std::string &file, int &line) const {
    int r = dbg.row_at(pc);
    if (r < 0) return false;
    file = dbg.files[dbg.rows[r].file];
    line = dbg.rows[r].line;
    return true;
}

MemInfo Session::mem_info() const {
    MemInfo r;
    memset(&r, 0, sizeof r);
    uint32_t lo = m->ram_start, hi = m->ram_end;
    r.sram = (int)(hi - lo);
    r.sp = m->sp_addr();
    // the stack: from the top of SRAM down to SP (AVR: SP points at the next free byte, ARM: at the last pushed)
    uint32_t top = m->board.arch == ARCH_ARM ? hi : hi - 1;
    r.stack = r.sp < hi ? (int)(top - r.sp) : 0;
    r.peak = m->min_sp_addr() < hi ? (int)(top - m->min_sp_addr()) : 0;
    std::map<std::string, DebugInfo::Region>::const_iterator d = dbg.ram_sec.find(".data"),
        b = dbg.ram_sec.find(".bss"), n = dbg.ram_sec.find(".noinit");
    r.symbols = d != dbg.ram_sec.end() || b != dbg.ram_sec.end();
    if (r.symbols) {
        if (d != dbg.ram_sec.end()) { r.data_lo = d->second.start; r.data_hi = d->second.start + d->second.size; }
        r.bss_lo = r.bss_hi = r.data_hi;
        if (b != dbg.ram_sec.end()) { r.bss_lo = b->second.start; r.bss_hi = b->second.start + b->second.size; }
        if (n != dbg.ram_sec.end()) r.bss_hi = std::max(r.bss_hi, n->second.start + n->second.size); // .noinit counted with .bss
        std::map<std::string, uint32_t>::const_iterator hs = dbg.marks.find("__heap_start"), bv = dbg.marks.find("__brkval");
        r.heap_lo = hs != dbg.marks.end() ? hs->second : r.bss_hi;
        uint32_t brk = 0;   // __brkval (avr-libc) is 0 until the first malloc(); ARM boards: no heap mark, heap shown empty
        if (bv != dbg.marks.end() && bv->second + 1 < hi) brk = m->peek(bv->second) | m->peek(bv->second + 1) << 8;
        r.heap_hi = brk > r.heap_lo && brk < hi ? brk : r.heap_lo;
        r.data = r.data_hi - r.data_lo;
        r.bss = r.bss_hi - r.bss_lo;
        r.heap = r.heap_hi - r.heap_lo;
        r.used = r.data + r.bss + r.heap + r.stack;
        r.avail = r.sp + 1 > r.heap_hi ? (int)(r.sp + 1 - r.heap_hi) : 0; // gap between the heap and the stack
    } else {
        int used = 0;
        for (uint32_t a = lo; a < hi; a++) used += (m->is_touched(a) || a > r.sp);
        r.used = used;
        r.avail = r.sram - used;
    }
    return r;
}

void Session::drive_pin(int pin, int level) {
    if (pin < 0 || pin >= m->board.npins) return;
    m->ext[pin] = (int8_t)(level < 0 ? -1 : level ? 1 : 0);
    m->pins_changed();
}

void Session::set_adc(int ch, int value) {
    if (ch < 0 || ch >= MAX_ADC) return;
    m->adcv[ch] = (uint16_t)std::max(0, std::min(ADC_FULL, value));
}

} // namespace arduinoemu
