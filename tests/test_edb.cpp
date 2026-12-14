// arduinoEmu - edb's core and front ends (spec §10.9): the Session (breakpoints, stepping, the call stack, variables,
// watchpoints) on all five boards, the gdb command language (Commands), the DAP server over pipes, the GDB remote
// protocol server through feed(), and malformed input for the JSON and RSP parsers.
// Run from the repository root (the example firmware is read from examples/).
#include "arduinoemu/commands.h"
#include "arduinoemu/dap_server.h"
#include "arduinoemu/gdb_server.h"
#include "arduinoemu/json.h"
#include "arduinoemu/session.h"
#include "arduinoemu/util.h"

#include <cstdio>
#include <cstring>
#include <poll.h>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace arduinoemu;
using arduinoemu::detail::strf;

static int checks = 0, failures = 0;
static void check(bool ok, const std::string &name, const std::string &detail = "") {
    checks++;
    if (!ok) failures++;
    printf("%s  %s%s%s\n", ok ? "PASS" : "FAIL", name.c_str(), detail.empty() ? "" : "  -- ", detail.c_str());
}
static bool has(const std::string &s, const std::string &part) { return s.find(part) != std::string::npos; }

static const uint64_t BUDGET = 400000000;      // cycles a run may take before a test gives up (seconds of firmware)
static const int DAP_TIMEOUT_MS = 20000;       // a DAP answer that takes longer fails the test

static bool run_to_stop(Session &S, Session::RunKind k, StopInfo &st, uint32_t addr = 0) {
    std::string err;
    return S.run(k, BUDGET, st, err, addr);
}
static std::string var(Session &S, const std::string &expr, int frame = 0) {
    VarItem v;
    std::string err;
    if (!S.evaluate(expr, frame, v, err)) return "<" + err + ">";
    return S.value_text(v);
}

// ------------------------------------------------------------------ Session on every board
static void session_zero() {
    Session S(BOARD_ZERO);
    std::string err, info;
    check(S.load("examples/zero/zero.elf", err, &info), "Zero: load the .elf", err);
    check(S.last_stop.reason == StopReason::Entry && S.m->paused, "Zero: a loaded firmware waits at the reset vector");
    int id = S.add_breakpoint("zero.ino:48", err);
    check(id > 0 && S.find_breakpoint(id)->resolved, "Zero: breakpoint at zero.ino:48 resolves", err);
    StopInfo st;
    check(run_to_stop(S, Session::RUN_CONTINUE, st) && st.reason == StopReason::Breakpoint && st.id == id, "Zero: continue stops at it", st.text);
    std::vector<StackFrame> bt = S.backtrace();
    check(bt.size() == 2 && bt[0].function == "loop" && bt[0].line == 48 && bt[1].function == "main", "Zero: backtrace loop <- main",
          bt.size() > 1 ? bt[1].function : "");
    check(var(S, "a0") == "{raw=512, volts=1.65161, high=true}", "Zero: a struct local", var(S, "a0"));
    check(var(S, "a0.raw * 2 + 1") == "1025", "Zero: an expression over it", var(S, "a0.raw * 2 + 1"));
    check(run_to_stop(S, Session::RUN_NEXT_LINE, st) && st.reason == StopReason::Step && S.backtrace(1)[0].line == 49, "Zero: next goes to line 49");
    check(run_to_stop(S, Session::RUN_FINISH, st) && S.backtrace(1)[0].function == "main", "Zero: finish returns to main");
    std::string e2;
    check(S.assign("a0.raw", "7", 1, e2) || !e2.empty(), "Zero: assign answers (a value or a reason)", e2);
}

static void session_due() {
    Session S(BOARD_DUE);
    std::string err;
    check(S.load("examples/due/due.elf", err), "Due: load the .elf", err);
    S.add_breakpoint("analogRead", err);
    StopInfo st;
    check(run_to_stop(S, Session::RUN_CONTINUE, st) && st.reason == StopReason::Breakpoint, "Due: breakpoint on analogRead");
    std::vector<StackFrame> bt = S.backtrace();
    check(bt.size() == 3 && bt[1].function == "loop" && bt[2].function == "main", "Due: analogRead <- loop <- main");
    S.clear_breakpoints();
    S.add_breakpoint("due.ino:40", err);
    run_to_stop(S, Session::RUN_CONTINUE, st);
    S.clear_breakpoints();
    int w = S.add_watchpoint("last", 0, err);
    check(w > 0, "Due: watchpoint on a global", err);
    std::string before = var(S, "last");
    check(run_to_stop(S, Session::RUN_CONTINUE, st) && st.reason == StopReason::Watchpoint && st.id == w, "Due: it stops on the write", st.text);
    check(var(S, "last") != before && atoi(var(S, "last").c_str()) % 100 == 0, "Due: the new value (a multiple of 100 ms)", before + " -> " + var(S, "last"));
    check(S.add_watchpoint("1 + 2", 0, err) < 0, "Due: a value not in memory cannot be watched", err);
}

// The Blue Pill (spec §11): STM32duino's analogRead is a C function in the core; the same session as the Due's
static void session_bluepill() {
    Session S(BOARD_BLUEPILL);
    std::string err;
    check(S.load("examples/bluepill/bluepill.elf", err), "Blue Pill: load the .elf", err);
    S.add_breakpoint("analogRead", err);
    StopInfo st;
    check(run_to_stop(S, Session::RUN_CONTINUE, st) && st.reason == StopReason::Breakpoint, "Blue Pill: breakpoint on analogRead", st.text);
    std::vector<StackFrame> bt = S.backtrace();
    check(bt.size() >= 3 && bt[1].function == "loop" && bt[bt.size() - 1].function == "main", "Blue Pill: analogRead <- loop <- main",
          bt.size() > 1 ? bt[1].function + " / " + bt[bt.size() - 1].function : "");
    S.clear_breakpoints();
    S.add_breakpoint("bluepill.ino:41", err);
    run_to_stop(S, Session::RUN_CONTINUE, st);
    S.clear_breakpoints();
    int w = S.add_watchpoint("last", 0, err);
    check(w > 0, "Blue Pill: watchpoint on a global", err);
    std::string before = var(S, "last");
    check(run_to_stop(S, Session::RUN_CONTINUE, st) && st.reason == StopReason::Watchpoint && st.id == w, "Blue Pill: it stops on the write", st.text);
    check(var(S, "last") != before && atoi(var(S, "last").c_str()) % 100 == 0, "Blue Pill: the new value (a multiple of 100 ms)", before + " -> " + var(S, "last"));
}

static void session_nano() {
    Session S(BOARD_NANO);
    std::string err;
    check(S.load("examples/demo/demo.elf", err), "Nano: load the demo", err);
    S.add_breakpoint("analogRead", err);
    StopInfo st;
    run_to_stop(S, Session::RUN_CONTINUE, st);
    std::vector<StackFrame> bt = S.backtrace();
    check(bt.size() == 2 && bt[0].function == "analogRead" && bt[1].function == "main" && bt[1].line == 31,
          "Nano: analogRead <- main demo.ino:31 (loop is inlined)");
    check(var(S, "pin") == "0", "Nano: a parameter", var(S, "pin"));
    check(var(S, "$sp") == strf("0x%04X", S.m->sp_addr()), "Nano: $sp", var(S, "$sp"));
    S.clear_breakpoints();
    int w = S.add_watchpoint("presses", 0, err);
    S.drive_pin(2, 0);   // the button: setup() has armed INT0 on a falling edge by now
    run_to_stop(S, Session::RUN_CONTINUE, st);
    check(st.reason == StopReason::Watchpoint && st.id == w, "Nano: the INT0 handler's write stops the run", st.text);
    bt = S.backtrace();
    bool through = bt.size() >= 4 && bt[0].function.find("onButton") == 0 && bt[1].function == "__vector_1" && bt[3].function == "main";
    check(through, "Nano: the call stack goes through the ISR (avr-gcc's unrecorded SREG push) into the interrupted code",
          bt.size() > 2 ? bt[2].function : "");
}

// a function inlined everywhere (setup in an -Os sketch) has no symbol: break on its inlined code, as gdb does
static void session_inlined_function() {
    Session S(BOARD_NANO);
    std::string err;
    S.load("examples/demo/demo.elf", err);
    int id = S.add_breakpoint("setup", err);
    check(id > 0, "inlined: break setup resolves (no symbol, inlined into main)", err);
    StopInfo st;
    run_to_stop(S, Session::RUN_CONTINUE, st);
    std::vector<StackFrame> bt = S.backtrace();
    check(st.reason == StopReason::Breakpoint && !bt.empty() && bt[0].line == 9 && bt[0].file.find("demo.ino") != std::string::npos,
          "inlined: it stops at setup's first line (demo.ino:9)", bt.empty() ? "" : strf("%s:%d", bt[0].file.c_str(), bt[0].line));
    check(S.add_breakpoint("no_such_function", err) < 0 && has(err, "unknown location"), "inlined: an unknown name is still refused", err);
}

// inside a member function, a member name means this->member (C++ lookup), and "this" is among the arguments
static void session_member_lookup() {
    Session S(BOARD_NANO);
    std::string err;
    check(S.load("tests/member/member.elf", err), "member: load", err);
    S.add_breakpoint("member.cpp:8", err);
    StopInfo st;
    run_to_stop(S, Session::RUN_CONTINUE, st);
    check(var(S, "count") == "41", "member: count is this->count", var(S, "count"));
    check(var(S, "this->count + 1") == "42", "member: this->count still works", var(S, "this->count + 1"));
    check(S.assign("count", "7", 0, err) && var(S, "count") == "7", "member: assigning count writes this->count", err);
    std::vector<VarGroup> g = S.scopes(0);
    bool this_shown = false;
    for (size_t i = 0; i < g.size(); i++)
        for (size_t k = 0; k < g[i].vars.size(); k++) if (g[i].vars[k].name == "this" && g[i].vars[k].param) this_shown = true;
    check(this_shown, "member: this is shown among the arguments");
    // a pointer to a struct expands to the object's members (VS Code's Variables pane, the TUI's Locals)
    VarItem self;
    for (size_t i = 0; i < g.size(); i++)
        for (size_t k = 0; k < g[i].vars.size(); k++) if (g[i].vars[k].name == "this") self = g[i].vars[k];
    std::vector<VarItem> kids = S.children(self);
    check(S.expandable(self) && kids.size() == 1 && kids[0].name == "count" && S.value_text(kids[0]) == "7",
          "member: this expands to its members (count = 7)", kids.empty() ? "" : kids[0].name + "=" + S.value_text(kids[0]));
    check(kids.size() == 1 && kids[0].lval_mem && S.set_value(kids[0], "9", err) && var(S, "count") == "9",
          "member: a member shown under this can be changed", err);
    VarItem nul = self;
    std::fill(nul.bytes.begin(), nul.bytes.end(), 0);
    check(!S.expandable(nul) && S.children(nul).empty(), "member: a null pointer does not expand");
    VarItem v;
    check(!S.evaluate("nosuch", 0, v, err) && has(err, "No symbol"), "member: an unknown name is still refused", err);
}

// an ISR with a stack frame (locals): the CFI already counts the frame, only the SREG push is missing
static void session_isr_frame() {
    const char *opts[] = {"Og", "O0"};
    for (int k = 0; k < 2; k++) {
        Session S(BOARD_NANO);
        std::string err, o = opts[k];
        check(S.load("tests/isr_frame/isr_" + o + ".elf", err), "ISR frame -" + o + ": load", err);
        S.add_breakpoint("leaf", err);
        S.drive_pin(2, 0);
        StopInfo st;
        run_to_stop(S, Session::RUN_CONTINUE, st);
        std::vector<StackFrame> bt = S.backtrace();
        bool ok = bt.size() == 3 && bt[0].function == "leaf" && bt[1].function == "__vector_1" && bt[1].line == 9 &&
                  bt[2].function == "main" && bt[2].line == 14;
        check(ok, "ISR frame -" + o + ": leaf <- __vector_1 isr.c:9 <- main isr.c:14", bt.size() > 2 ? bt[2].function : "");
        run_to_stop(S, Session::RUN_FINISH, st);
        bt = S.backtrace();
        check(bt.size() == 2 && bt[0].function == "__vector_1" && bt[1].function == "main", "ISR frame -" + o + ": finish lands in the ISR");
    }
}

static void session_mega() {
    Session S(BOARD_MEGA);
    std::string err;
    check(S.load("examples/mega/mega.elf", err), "Mega: load the .elf", err);
    S.add_breakpoint("mega.ino:64", err);
    StopInfo st;
    run_to_stop(S, Session::RUN_CONTINUE, st);
    check(st.reason == StopReason::Breakpoint && var(S, "a0.raw") == "512", "Mega: breakpoint, a local struct member", var(S, "a0.raw"));
    check(!S.start(Session::RUN_FINISH, err) && has(err, "outermost"), "Mega: finish in main is refused", err);
    check(S.add_breakpoint("no_such_function", err) < 0, "Mega: an unknown location is refused", err);
}

static void session_tiny() {
    Session S(BOARD_TINY2313);
    std::string err;
    check(S.load("examples/attiny2313/tiny.elf", err), "ATtiny2313: load the .elf", err);
    S.add_breakpoint("main", err);
    StopInfo st;
    run_to_stop(S, Session::RUN_CONTINUE, st);
    check(S.backtrace(1)[0].line == 26, "ATtiny2313: main stops at its first line");
    run_to_stop(S, Session::RUN_NEXT_LINE, st);
    check(S.backtrace(1)[0].line == 27, "ATtiny2313: next");
    uint32_t pc = S.m->pc_addr();
    run_to_stop(S, Session::RUN_STEP_INSN, st);
    check(S.m->pc_addr() == pc + 2, "ATtiny2313: stepi moves one instruction");
}

// ------------------------------------------------------------------ the command language
static std::string cli(Commands &C, Session &S, const std::string &line) {
    std::string out;
    C.execute(line, out);
    if (C.run_started()) {
        StopInfo st;
        while (!S.advance(BUDGET, st)) {}
        out += C.stop_text(st);
    }
    return out;
}

static void commands() {
    Session S(BOARD_ZERO);
    Commands C(S);
    std::string o = cli(C, S, "file examples/zero/zero.elf");
    check(has(o, "Reading symbols from examples/zero/zero.elf"), "cli: file", o);
    o = cli(C, S, "break zero.ino:48");
    check(has(o, "Breakpoint 1 at 0x000021C0: file zero.ino, line 48."), "cli: break", o);
    o = cli(C, S, "run");
    check(has(o, "Breakpoint 1, loop () at zero.ino:48") && has(o, "48\t"), "cli: run stops with gdb's banner and the line", o);
    o = cli(C, S, "p a0.raw");
    check(o == "$1 = 512\n", "cli: print", o);
    o = cli(C, S, "p/x a0.raw");
    check(o == "$2 = 0x200\n", "cli: print/x", o);
    o = cli(C, S, "bt");
    check(has(o, "#0  loop () at zero.ino:48") && has(o, "#1  0x00002f5a in main () at main.cpp:53"), "cli: backtrace", o);
    o = cli(C, S, "info breakpoints");
    check(has(o, "keep y") && has(o, "already hit 1 time"), "cli: info breakpoints", o);
    o = cli(C, S, "ptype a0");
    check(has(o, "type = Sample") && has(o, "raw;"), "cli: ptype", o);
    o = cli(C, S, "up");
    check(has(o, "#1  0x00002f5a in main ()"), "cli: up", o);
    o = cli(C, S, "down");
    check(has(o, "#0  loop ()"), "cli: down", o);
    o = cli(C, S, "next");
    check(has(o, "49\t"), "cli: next", o);
    o = cli(C, S, "");
    check(!o.empty(), "cli: an empty line repeats next", o);
    o = cli(C, S, "x/2xw $sp");
    check(has(o, "0x20007"), "cli: x/2xw", o);
    o = cli(C, S, "info registers pc");
    check(has(o, "pc ") && has(o, "<loop"), "cli: info registers pc", o);
    o = cli(C, S, "disassemble");
    check(has(o, "Dump of assembler code for function loop:") && has(o, "=> "), "cli: disassemble", o);
    o = cli(C, S, "display/x a0.raw");
    check(has(o, "1: /x a0.raw = 0x200"), "cli: display", o);
    o = cli(C, S, "adc 0 1023");
    check(has(o, "A0 = 1023"), "cli: adc", o);
    o = cli(C, S, "frobnicate");
    check(has(o, "Undefined command: \"frobnicate\""), "cli: an unknown command", o);
    o = cli(C, S, "rwatch a0");
    check(has(o, "not supported"), "cli: rwatch is refused with a reason", o);
    o = cli(C, S, "delete");
    o = cli(C, S, "tbreak zero.ino:48");
    check(has(o, "Temporary breakpoint 2"), "cli: tbreak", o);
    o = cli(C, S, "continue");
    check(has(o, "1: /x a0.raw = 0x3ff"), "cli: the display shows the new ADC value at the next stop", o);
    check(S.bps.empty(), "cli: the temporary breakpoint is gone after its hit");
    o = cli(C, S, "source /dev/zero");
    check(has(o, "not a command file"), "cli: source refuses a device (no endless read)", o);
    std::string out;
    check(!C.execute("quit", out), "cli: quit ends");
    check(c_unescape("\"a\\n\\x41\\t\"") == "a\nA\t", "cli: C escapes");
}

// ------------------------------------------------------------------ JSON
static void json_parser() {
    json::Value v;
    std::string err;
    check(json::parse("{\"a\":[1,2.5,\"x\\u00e9\\n\",true,null],\"b\":{}}", v, err) && v.get("a").size() == 5 &&
              v.get("a").at(2).as_string() == "x\xc3\xa9\n", "json: a document", err);
    check(json::parse(v.dump(), v, err), "json: dump parses back", err);
    const char *bad[] = {"", "{", "[1,]", "{\"a\" 1}", "\"\\x\"", "\"abc", "tru", "01x", "{\"a\":1}x", "[\"\\ud800\"", "\"\x01\""};
    bool all = true;
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) all = all && !json::parse(bad[i], v, err);
    check(all, "json: malformed texts are errors");
    std::string deep(100000, '[');
    check(!json::parse(deep, v, err) && has(err, "deep"), "json: 100000 nested arrays stop at the depth limit", err);
    check(json::parse("1e999", v, err) && v.as_int(-1) == -1, "json: a huge number is no integer");
    std::string many = "[";
    for (size_t i = 0; i <= json::MAX_NODES; i++) many += "[],";
    many += "[]]";
    check(!json::parse(many, v, err) && has(err, "too many"), "json: more values than MAX_NODES are refused", err);
    check(json::quote(std::string("a\"\\\x01", 4)) == "\"a\\\"\\\\\\u0001\"", "json: quote escapes");
    std::vector<uint8_t> b, back;
    for (int i = 0; i < 300; i++) b.push_back((uint8_t)(i * 7));
    check(base64_decode(base64_encode(b), back) && back == b, "base64: round trip");
    check(!base64_decode("ab$c", back), "base64: a bad character is an error");
}

// ------------------------------------------------------------------ DAP over pipes
struct DapClient {
    int to_server, from_server;
    int seq;
    std::string buf;
    DapClient(int to, int from) : to_server(to), from_server(from), seq(0) {}
    void send(const std::string &cmd, const json::Value &args) {
        json::Value m = json::Value::object();
        m.set("seq", ++seq);
        m.set("type", "request");
        m.set("command", cmd);
        m.set("arguments", args);
        std::string b = m.dump();
        std::string all = strf("Content-Length: %zu\r\n\r\n", b.size()) + b;
        if (write(to_server, all.data(), all.size()) < 0) {}
    }
    bool next(json::Value &out) {
        for (;;) {
            size_t he = buf.find("\r\n\r\n");
            if (he != std::string::npos) {
                size_t len = (size_t)atol(buf.c_str() + buf.find(':') + 1);
                if (buf.size() >= he + 4 + len) {
                    std::string err;
                    bool ok = json::parse(buf.substr(he + 4, len), out, err);
                    buf.erase(0, he + 4 + len);
                    return ok;
                }
            }
            pollfd p = {from_server, POLLIN, 0};
            if (poll(&p, 1, DAP_TIMEOUT_MS) <= 0) return false;
            char tmp[65536];
            ssize_t n = read(from_server, tmp, sizeof tmp);
            if (n <= 0) return false;
            buf.append(tmp, (size_t)n);
        }
    }
    // the response to request `s` (events before it are skipped; `event` collects the one named, if any)
    bool response(int s, json::Value &out) {
        for (;;) {
            if (!next(out)) return false;
            if (out.get("type").as_string() == "response" && out.get("request_seq").as_int() == s) return true;
        }
    }
    bool event(const std::string &name, json::Value &out) {
        for (;;) {
            if (!next(out)) return false;
            if (out.get("type").as_string() == "event" && out.get("event").as_string() == name) return true;
        }
    }
    json::Value request(const std::string &cmd, const json::Value &args = json::Value::object()) {
        send(cmd, args);
        json::Value r;
        response(seq, r);
        return r;
    }
};

static void dap() {
    int a[2], b[2];
    if (pipe(a) || pipe(b)) { check(false, "dap: pipes"); return; }
    Session S(BOARD_NANO);
    Commands C(S);
    DapServer D(S, C, a[0], b[1]);
    std::thread t([&D]() { D.run(); });
    DapClient c(a[1], b[0]);
    json::Value r = c.request("initialize");
    check(r.get("success").as_bool() && r.get("body").get("supportsDisassembleRequest").as_bool(), "dap: initialize lists the capabilities");
    json::Value la = json::Value::object();
    la.set("program", "examples/mega/mega.elf");
    la.set("board", "mega");
    la.set("speed", 0);
    c.send("launch", la);
    json::Value ev;
    check(c.event("initialized", ev), "dap: launch switches the board, loads, sends initialized");
    json::Value sb = json::Value::object(), src = json::Value::object(), bps = json::Value::array(), bp = json::Value::object();
    src.set("path", "/somewhere/else/mega.ino");   // matched by file name
    bp.set("line", 64);
    bps.push(bp);
    sb.set("source", src);
    sb.set("breakpoints", bps);
    r = c.request("setBreakpoints", sb);
    check(r.get("body").get("breakpoints").at(0).get("verified").as_bool(), "dap: a source breakpoint is verified", r.dump());
    c.request("configurationDone");
    check(c.event("stopped", ev) && ev.get("body").get("reason").as_string() == "breakpoint", "dap: it stops at the breakpoint", ev.dump());
    json::Value th = json::Value::object();
    th.set("threadId", 1);
    r = c.request("stackTrace", th);
    const json::Value f0 = r.get("body").get("stackFrames").at(0);   // a copy: r is reused below
    check(f0.get("line").as_int() == 64 && f0.get("source").get("name").as_string() == "mega.ino", "dap: stackTrace", r.dump().substr(0, 200));
    json::Value fa = json::Value::object();
    fa.set("frameId", f0.get("id").as_int());
    json::Value scopes = c.request("scopes", fa).get("body").get("scopes");
    bool found = false;
    for (size_t s = 0; s < scopes.size() && !found; s++) {   // a8 is a local of loop(), inlined into main()
        json::Value va = json::Value::object();
        va.set("variablesReference", scopes.at(s).get("variablesReference").as_int());
        r = c.request("variables", va);
        for (size_t i = 0; i < r.get("body").get("variables").size(); i++) {
            const json::Value &x = r.get("body").get("variables").at(i);
            if (x.get("name").as_string() == "a8") found = x.get("value").as_string() == "{raw=512, volts=2.50244, high=true}" && x.get("variablesReference").as_int() > 0;
        }
    }
    check(found, "dap: variables of a scope, a struct with children");
    json::Value eva = json::Value::object();
    eva.set("expression", "a0.raw + 1");
    eva.set("frameId", f0.get("id").as_int());
    eva.set("context", "watch");
    r = c.request("evaluate", eva);
    check(r.get("body").get("result").as_string() == "513", "dap: evaluate", r.dump());
    eva.set("expression", "info frame");
    eva.set("context", "repl");
    r = c.request("evaluate", eva);
    check(has(r.get("body").get("result").as_string(), "Stack level 0"), "dap: the Debug Console runs edb commands", r.dump());
    json::Value rm = json::Value::object();
    rm.set("memoryReference", f0.get("instructionPointerReference").as_string());
    rm.set("count", 4);
    r = c.request("readMemory", rm);
    std::vector<uint8_t> bytes;
    base64_decode(r.get("body").get("data").as_string(), bytes);
    check(bytes.size() == 4 && (bytes[0] | bytes[1]) != 0, "dap: readMemory at the PC reads code (AVR flash space)", r.dump());
    json::Value da = json::Value::object();
    da.set("memoryReference", f0.get("instructionPointerReference").as_string());
    da.set("instructionOffset", -2);
    da.set("instructionCount", 5);
    r = c.request("disassemble", da);
    check(r.get("body").get("instructions").size() == 5 && r.get("body").get("instructions").at(2).get("address").as_string() == f0.get("instructionPointerReference").as_string(),
          "dap: disassemble around the PC (2 before, the PC third)", r.dump().substr(0, 300));
    r = c.request("next", th);
    check(c.event("stopped", ev) && ev.get("body").get("reason").as_string() == "step", "dap: next");
    r = c.request("stepOut", th);
    check(!r.get("success").as_bool() && has(r.get("message").as_string(), "outermost"), "dap: stepOut in main fails with the reason", r.dump());
    json::Value nb = json::Value::object();
    nb.set("source", src);
    nb.set("breakpoints", json::Value::array());
    c.request("setBreakpoints", nb);
    c.request("continue", th);
    r = c.request("pause", th);
    check(c.event("stopped", ev) && ev.get("body").get("reason").as_string() == "pause", "dap: pause stops a running program");
    std::string junk = "Content-Length: 5\r\n\r\n{bad}";
    if (write(a[1], junk.data(), junk.size()) < 0) {}
    check(c.event("output", ev) && has(ev.get("body").get("output").as_string(), "bad DAP message"), "dap: a malformed body is reported, the server lives on");
    r = c.request("threads");
    check(r.get("success").as_bool(), "dap: and answers the next request");
    c.request("disconnect");
    t.join();
    check(true, "dap: disconnect ends the server");
    close(a[0]); close(a[1]); close(b[0]); close(b[1]);

    // a header too long or a body too large closes the connection
    if (pipe(a) || pipe(b)) return;
    Session S2(BOARD_NANO);
    Commands C2(S2);
    DapServer D2(S2, C2, a[0], b[1]);
    std::thread t2([&D2]() { D2.run(); });
    std::string huge = "Content-Length: 99999999999\r\n\r\n";
    if (write(a[1], huge.data(), huge.size()) < 0) {}
    t2.join();
    check(true, "dap: a Content-Length past the limit closes the connection");
    close(a[0]); close(a[1]); close(b[0]); close(b[1]);
}

// a data breakpoint on a variable of an outer frame: buf of the ISR, seen from leaf (which writes buf[0])
static void dap_outer_frame() {
    int a[2], b[2];
    if (pipe(a) || pipe(b)) { check(false, "dap outer: pipes"); return; }
    Session S(BOARD_NANO);
    Commands C(S);
    DapServer D(S, C, a[0], b[1]);
    std::thread t([&D]() { D.run(); });
    DapClient c(a[1], b[0]);
    c.request("initialize");
    json::Value la = json::Value::object(), ev;
    la.set("program", "tests/isr_frame/isr_Og.elf");
    la.set("board", "nano");
    la.set("speed", 0);
    la.set("stopOnEntry", true);
    c.send("launch", la);
    c.event("initialized", ev);
    json::Value fb = json::Value::object(), fl = json::Value::array(), f = json::Value::object();
    f.set("name", "leaf");
    fl.push(f);
    fb.set("breakpoints", fl);
    c.request("setFunctionBreakpoints", fb);
    c.request("configurationDone");
    c.event("stopped", ev);
    json::Value pin = json::Value::object(), th = json::Value::object();
    pin.set("expression", "pin D2 0");
    pin.set("context", "repl");
    c.request("evaluate", pin);
    th.set("threadId", 1);
    c.request("continue", th);
    check(c.event("stopped", ev) && has(ev.get("body").get("description").as_string(), "leaf"), "dap outer: stops in leaf, called from the ISR", ev.dump());
    json::Value r = c.request("stackTrace", th);
    const json::Value f1 = r.get("body").get("stackFrames").at(1);
    json::Value di = json::Value::object();
    di.set("name", "buf[0]");   // buf is 10 bytes: a watchpoint covers 1..8
    di.set("frameId", f1.get("id").as_int());
    r = c.request("dataBreakpointInfo", di);
    std::string id = r.get("body").get("dataId").as_string();
    check(id == "@1:buf[0]", "dap outer: dataBreakpointInfo names the frame of the variable", r.dump());
    json::Value sd = json::Value::object(), dl = json::Value::array(), d = json::Value::object();
    d.set("dataId", id);
    dl.push(d);
    sd.set("breakpoints", dl);
    r = c.request("setDataBreakpoints", sd);
    check(r.get("body").get("breakpoints").at(0).get("verified").as_bool(), "dap outer: the data breakpoint on the ISR's buf is set", r.dump());
    c.request("continue", th);
    check(c.event("stopped", ev) && ev.get("body").get("reason").as_string() == "data breakpoint", "dap outer: leaf's write to b[0] (the ISR's buf) stops", ev.dump());
    c.request("disconnect");
    t.join();
    close(a[0]); close(a[1]); close(b[0]); close(b[1]);
}

// ------------------------------------------------------------------ RSP
static std::string rsp_packet(const std::string &p) {
    unsigned sum = 0;
    for (size_t i = 0; i < p.size(); i++) sum += (unsigned char)p[i];
    return strf("$%s#%02x", p.c_str(), sum & 0xFF);
}
static std::string body(const std::string &reply) {   // the payload of the first packet in a reply
    size_t a = reply.find('$'), b = reply.find('#', a);
    return a == std::string::npos || b == std::string::npos ? "<none: " + reply + ">" : reply.substr(a + 1, b - a - 1);
}

static void rsp() {
    Session S(BOARD_ZERO);
    Commands C(S);
    std::string err;
    S.load("examples/zero/zero.elf", err);
    GdbServer G(S, C);
    std::string r = G.feed(rsp_packet("qSupported:multiprocess+"));
    check(r[0] == '+' && has(body(r), "PacketSize=4000") && has(body(r), "qXfer:features:read+"), "rsp: qSupported (ARM: a target description)", r);
    check(body(G.feed(rsp_packet("QStartNoAckMode"))) == "OK", "rsp: no-ack mode");
    int bytes = 0;
    for (int i = 0; i < S.m->reg_count(); i++) bytes += S.m->reg_info(i).bits / 8;
    check(body(G.feed(rsp_packet("g"))).size() == (size_t)bytes * 2, "rsp: g sends every register", strf("%d bytes", bytes));
    std::string xml = body(G.feed(rsp_packet("qXfer:features:read:target.xml:0,fff")));
    check(xml[0] == 'l' && has(xml, "org.gnu.gdb.arm.m-profile") && has(xml, "name=\"xpsr\""), "rsp: target.xml");
    uint32_t bp_addr = 0;
    S.dbg.resolve("zero.ino:48", -1, bp_addr, err);
    check(body(G.feed(rsp_packet(strf("Z0,%x,2", bp_addr)))) == "OK", "rsp: Z0");
    check(G.feed(rsp_packet("c")).empty(), "rsp: c runs, the reply waits for the stop");
    StopInfo st;
    while (!S.advance(BUDGET, st)) {}
    check(body(G.take()) == "T05swbreak:;thread:1;", "rsp: the stop reply names a software breakpoint");
    check(body(G.feed(rsp_packet("p0f"))) == strf("%02x%02x%02x%02x", bp_addr & 0xFF, (bp_addr >> 8) & 0xFF, (bp_addr >> 16) & 0xFF, bp_addr >> 24), "rsp: p reads the PC");
    std::string mon = G.feed(rsp_packet("qRcmd," + std::string("696e666f20626f617264")));   // "info board"
    check(has(mon, "$O") && body(mon.substr(mon.find('#') + 3)) == "OK", "rsp: monitor output as O packets, then OK");
    check(body(G.feed(rsp_packet("m20000000,4"))).size() == 8, "rsp: m reads RAM");
    check(body(G.feed(rsp_packet("M20000100,2:abcd"))) == "OK" && S.m->peek(0x20000100) == 0xAB, "rsp: M writes RAM");
    check(body(G.feed(rsp_packet("X20000102,2:}\x03}\x04"))) == "OK" && S.m->peek(0x20000102) == '#' && S.m->peek(0x20000103) == '$',
          "rsp: X takes escaped binary");
    // malformed
    check(body(G.feed(rsp_packet("m0,ffffffff"))).size() <= GdbServer::MAX_PACKET, "rsp: a huge m length is clamped");
    check(body(G.feed(rsp_packet("Zq,zz"))) == "E01", "rsp: Z with garbage");
    check(body(G.feed(rsp_packet("P99=00"))) == "E01", "rsp: P on a register that does not exist");
    check(body(G.feed(rsp_packet("M0,4:zz"))) == "E01", "rsp: M with bad hex");
    check(body(G.feed(rsp_packet("qXfer:features:read:target.xml:ffffff,10"))) == "l", "rsp: qXfer past the end");
    check(body(G.feed(rsp_packet("Z3,20000000,4"))) == "", "rsp: read watchpoints are not offered");
    check(body(G.feed(rsp_packet("vUnknownThing"))) == "", "rsp: an unknown packet gets the empty reply");
    G.feed("$" + std::string(GdbServer::MAX_PACKET + 100, 'a'));   // never terminated: the client is dropped
    check(body(G.feed(rsp_packet("?"))).compare(0, 3, "T05") == 0, "rsp: an endless packet is dropped, the next one is served");
    // security review fixes (spec §10.11)
    G.feed(rsp_packet("QStartNoAckMode"));
    auto hex = [](const std::string &t) { std::string h; for (size_t i = 0; i < t.size(); i++) h += strf("%02x", (unsigned char)t[i]); return h; };
    std::string fw = S.fw_path;
    std::string mf = G.feed(rsp_packet("qRcmd," + hex("file /etc/hosts")));
    check(S.fw_path == fw && has(mf, hex("not available")), "rsp security: monitor file cannot load a host file", S.fw_path);
    std::string ms = G.feed(rsp_packet("qRcmd," + hex("source /etc/hosts")));
    check(has(ms, hex("not available")), "rsp security: monitor source cannot read a host file");
    check(has(G.feed(rsp_packet("qRcmd," + hex("board nano"))), hex("not available")) && S.m->board.id == BOARD_ZERO,
          "rsp security: monitor board cannot switch the board under the front end");
    std::string deep;
    for (int i = 0; i < 800; i++) deep += "monitor ";   // 800 deep, inside one packet
    std::string md = G.feed(rsp_packet("qRcmd," + hex(deep + "info board")));
    check(has(md, hex("Arduino Zero")), "rsp security: monitor monitor ... is one command, no recursion", md.substr(0, 80));
    std::string junk(200000, 'x');
    G.feed(junk);   // junk between packets: skipped in one pass (no quadratic erase)
    check(body(G.feed(rsp_packet("?"))).compare(0, 3, "T05") == 0, "rsp security: 200000 junk bytes are skipped, the next packet is served");
    GdbServer H(S, C);
    std::string http = H.feed("POST / HTTP/1.1\r\nHost: 127.0.0.1:3333\r\n\r\n" + rsp_packet("qRcmd," + hex("pin D2 0")));
    check(http.empty(), "rsp security: a connection that starts like HTTP is closed before a packet runs", http);

    // AVR: avr-gdb's address spaces and register layout
    Session A(BOARD_NANO);
    Commands CA(A);
    A.load("examples/demo/demo.elf", err);
    GdbServer GA(A, CA);
    GA.feed(rsp_packet("QStartNoAckMode"));
    check(body(GA.feed(rsp_packet("g"))).size() == 39 * 2, "rsp avr: g is r0-r31, SREG, SP (2), PC (4)");
    check(body(GA.feed(rsp_packet("m0,4"))) == "0c949200", "rsp avr: address 0 is flash (the reset vector's jmp)");
    A.m->poke(0x100, 0x5A);
    check(body(GA.feed(rsp_packet("m800100,1"))) == "5a", "rsp avr: 0x800000 + n is SRAM byte n");
    check(body(GA.feed(rsp_packet("qXfer:features:read:target.xml:0,100"))) == "E00", "rsp avr: no target description (avr-gdb has its own)");
}

int main() {
    session_zero();
    session_due();
    session_bluepill();
    session_nano();
    session_inlined_function();
    session_member_lookup();
    session_isr_frame();
    dap_outer_frame();
    session_mega();
    session_tiny();
    commands();
    json_parser();
    dap();
    rsp();
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
