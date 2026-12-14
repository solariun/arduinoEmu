// arduinoEmu - Debug Adapter Protocol server (dap_server.h).
// SPDX-License-Identifier: MIT
#include "arduinoemu/dap_server.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <poll.h>
#include <unistd.h>

#include "arduinoemu/util.h"

namespace arduinoemu {

using detail::strf;
using json::Value;

namespace {
const int THREAD_ID = 1;                  // one CPU, one thread
const double MAX_SLICE_S = 0.05;          // emulated seconds run between looks at the input (at speed 1)
const uint64_t FAST_SLICE = 400000;       // cycles per slice at speed 0 (as fast as possible)
const int PACE_POLL_MS = 2;               // real-time pacing: the poll timeout between slices
const size_t READ_CHUNK = 65536;
const size_t MAX_MEMORY_REQUEST = 65536;  // readMemory / writeMemory bytes
const int MAX_DISASSEMBLE = 4096;         // instructions in one disassemble request
const int MAX_INSN_BYTES = 4;             // the longest instruction on both cores (AVR call/jmp, Thumb-2)
const int MIN_INSN_BYTES = 2;
const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string hex_addr(uint32_t a) { return strf("0x%08x", a); }
// a DAP frameId (frame level + 1) as a frame level, clamped (the number comes from the client)
int frame_of(const Value &args) {
    int64_t id = args.get("frameId").as_int(1);
    return (int)std::max<int64_t>(0, std::min<int64_t>(id - 1, Session::MAX_FRAMES));
}
bool parse_addr(const std::string &s, uint32_t &a) {
    if (s.empty()) return false;
    char *e = 0;
    unsigned long v = strtoul(s.c_str(), &e, 0);
    if (!e || *e) return false;
    a = (uint32_t)v;
    return true;
}
const char *dap_reason(StopReason r) {
    switch (r) {
    case StopReason::Breakpoint: return "breakpoint";
    case StopReason::Step: return "step";
    case StopReason::Watchpoint: return "data breakpoint";
    case StopReason::Pause: return "pause";
    case StopReason::Fault: return "exception";
    case StopReason::Entry: return "entry";
    default: return "pause";
    }
}
}

std::string base64_encode(const std::vector<uint8_t> &b) {
    std::string o;
    size_t i = 0;
    for (; i + 2 < b.size(); i += 3) {
        uint32_t v = (uint32_t)b[i] << 16 | (uint32_t)b[i + 1] << 8 | b[i + 2];
        o += B64[v >> 18]; o += B64[(v >> 12) & 63]; o += B64[(v >> 6) & 63]; o += B64[v & 63];
    }
    if (i + 1 == b.size()) {
        uint32_t v = (uint32_t)b[i] << 16;
        o += B64[v >> 18]; o += B64[(v >> 12) & 63]; o += "==";
    } else if (i + 2 == b.size()) {
        uint32_t v = (uint32_t)b[i] << 16 | (uint32_t)b[i + 1] << 8;
        o += B64[v >> 18]; o += B64[(v >> 12) & 63]; o += B64[(v >> 6) & 63]; o += '=';
    }
    return o;
}

bool base64_decode(const std::string &s, std::vector<uint8_t> &out) {
    out.clear();
    uint32_t acc = 0;
    int bits = 0;
    for (size_t i = 0; i < s.size(); i++) {
        char c = s[i];
        if (c == '=') break;
        if (c == '\n' || c == '\r' || c == ' ') continue;
        const char *p = strchr(B64, c);
        if (!p || !c) return false;
        acc = (acc << 6) | (uint32_t)(p - B64);
        bits += 6;
        if (bits >= 8) { bits -= 8; out.push_back((uint8_t)(acc >> bits)); acc &= (1u << bits) - 1; }
    }
    return true;
}

DapServer::DapServer(Session &s, Commands &c, int in, int out) : S(s), C(c), in_fd(in), out_fd(out) {}

void DapServer::send(const Value &msg0) {
    Value msg = msg0;
    msg.set("seq", seq++);
    std::string body = msg.dump();
    std::string all = strf("Content-Length: %zu\r\n\r\n", body.size()) + body;
    size_t off = 0;
    while (off < all.size()) {
        ssize_t n = write(out_fd, all.data() + off, all.size() - off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { quit = true; return; }
        off += (size_t)n;
    }
}

void DapServer::respond(const Value &req, bool ok, const Value &body, const std::string &message) {
    Value r = Value::object();
    r.set("type", "response");
    r.set("request_seq", req.get("seq").as_int());
    r.set("success", ok);
    r.set("command", req.get("command").as_string());
    if (!message.empty()) r.set("message", message);
    if (ok || body.size()) r.set("body", body);
    if (!ok && !message.empty()) {
        Value b = Value::object(), e = Value::object();
        e.set("id", 1);
        e.set("format", message);
        e.set("showUser", false);
        b.set("error", e);
        r.set("body", b);
    }
    send(r);
}

void DapServer::event(const std::string &name, const Value &body) {
    Value e = Value::object();
    e.set("type", "event");
    e.set("event", name);
    e.set("body", body);
    send(e);
}

void DapServer::output(const std::string &category, const std::string &text) {
    if (text.empty()) return;
    Value b = Value::object();
    b.set("category", category);
    b.set("output", text);
    event("output", b);
}

void DapServer::pump_serial() { output("stdout", S.serial_out()); }

Value DapServer::source_json(int file) {
    Value s = Value::object();
    if (file < 0 || file >= (int)S.dbg.files.size()) return s;
    std::string path;
    S.source_lines(file, path);
    s.set("name", base_name(S.dbg.files[file]));
    s.set("path", path);
    return s;
}

void DapServer::send_stopped(const StopInfo &st) {
    resume_refs();
    C.frame = 0;
    Value b = Value::object();
    b.set("reason", dap_reason(st.reason));
    b.set("threadId", THREAD_ID);
    b.set("allThreadsStopped", true);
    if (!st.text.empty()) b.set("description", st.text);
    if (st.reason == StopReason::Fault) b.set("text", st.text);
    if (st.reason == StopReason::Breakpoint && st.id >= 0) {
        Value ids = Value::array();
        ids.push(st.id);
        b.set("hitBreakpointIds", ids);
    }
    event("stopped", b);
}

void DapServer::begin_run(Session::RunKind k, const Value &req) {
    std::string err;
    int frame = frame_of(req.get("arguments"));
    if (!S.start(k, err, 0, frame)) { respond(req, false, Value::object(), err); return; }
    resume_refs();
    Value b = Value::object();
    if (k == Session::RUN_CONTINUE) b.set("allThreadsContinued", true);
    respond(req, true, b);
}

void DapServer::start_after_config() {
    std::string err;
    if (req_stop_on_entry || S.fw_path.empty()) {
        StopInfo st = S.last_stop;
        st.reason = StopReason::Entry;
        send_stopped(st);
        return;
    }
    if (!entry_point.empty()) {
        int id = S.add_breakpoint(entry_point, err, "", true);
        if (id < 0) output("console", "runToEntryPoint: " + err + "\n");
    }
    if (!S.start(Session::RUN_CONTINUE, err)) output("console", err + "\n");
}

Value DapServer::var_json(const VarItem &v, const std::string &eval, int parent_ref) {
    Value o = Value::object();
    o.set("name", v.name);
    o.set("value", S.value_text(v));
    std::string t = S.type_text(v);
    if (!t.empty()) o.set("type", t);
    if (!eval.empty()) o.set("evaluateName", eval);
    int ref = 0;
    if (S.expandable(v)) {
        Ref r;
        r.kind = Ref::CHILDREN;
        r.frame = v.frame;
        r.group = 0;
        r.item = v;
        r.eval_name = eval;
        ref = add_ref(r);
    }
    o.set("variablesReference", ref);
    if (v.lval_mem) o.set("memoryReference", hex_addr(S.target_data(v.addr)));
    if (parent_ref > 0) {
        Shown sh = {v.name, eval, v, false, -1};
        shown[parent_ref].push_back(sh);
    }
    return o;
}

bool DapServer::extract(std::string &body, bool &bad) {
    bad = false;
    size_t he = inbuf.find("\r\n\r\n");
    if (he == std::string::npos) {
        if (inbuf.size() > MAX_HEADER) bad = true;
        return false;
    }
    if (he > MAX_HEADER) { bad = true; return false; }
    size_t len = std::string::npos;
    size_t p = 0;
    while (p < he) {
        size_t e = inbuf.find("\r\n", p);
        if (e == std::string::npos || e > he) e = he;
        std::string h = inbuf.substr(p, e - p);
        const char key[] = "content-length:";
        if (h.size() > sizeof key - 1) {
            std::string k = h.substr(0, sizeof key - 1);
            for (size_t i = 0; i < k.size(); i++) k[i] = (char)tolower((unsigned char)k[i]);
            if (k == key) {
                std::string v = h.substr(sizeof key - 1);
                char *end = 0;
                unsigned long n = strtoul(v.c_str(), &end, 10);
                if (v.find_first_of("0123456789") == std::string::npos || n > MAX_BODY) { bad = true; return false; }
                len = (size_t)n;
            }
        }
        p = e + 2;
    }
    if (len == std::string::npos) { bad = true; return false; }
    if (inbuf.size() < he + 4 + len) return false;
    body = inbuf.substr(he + 4, len);
    inbuf.erase(0, he + 4 + len);
    return true;
}

void DapServer::handle_text(const std::string &text) {
    Value req;
    std::string err;
    if (!json::parse(text, req, err) || !req.is_object()) { output("console", "edb: bad DAP message: " + err + "\n"); return; }
    if (req.get("type").as_string() != "request") return;
    handle(req);
}

int DapServer::run() {
    double last = detail::mono();
    char buf[READ_CHUNK];
    while (!quit) {
        bool run_now = S.running();
        int timeout = run_now ? (speed > 0 ? PACE_POLL_MS : 0) : -1;
        pollfd pfd = {in_fd, POLLIN, 0};
        int r = poll(&pfd, 1, timeout);
        if (r < 0 && errno != EINTR) break;
        if (r > 0 && (pfd.revents & (POLLIN | POLLHUP | POLLERR))) {
            ssize_t n = read(in_fd, buf, sizeof buf);
            if (n <= 0) break;
            inbuf.append(buf, (size_t)n);
            std::string body;
            bool bad = false;
            while (!quit && extract(body, bad)) handle_text(body);
            if (bad) break;   // a framing error: the stream cannot be resynchronised
        }
        if (!S.running()) { last = detail::mono(); continue; }
        Machine &m = *S.m;
        uint64_t slice = FAST_SLICE;
        if (speed > 0) {
            double now = detail::mono();
            double dt = std::min(now - last, MAX_SLICE_S);
            last = now;
            slice = std::max<uint64_t>(1, (uint64_t)(dt * m.f_cpu * speed));
        }
        StopInfo st;
        bool stopped = S.advance(slice, st);
        pump_serial();
        if (stopped) send_stopped(st);
    }
    return 0;
}

void DapServer::handle(const Value &req) {
    std::string cmd = req.get("command").as_string();
    const Value &args = req.get("arguments");
    std::string err;
    Machine &m = *S.m;

    if (cmd == "initialize") {
        Value c = Value::object();
        const char *caps[] = {"supportsConfigurationDoneRequest", "supportsFunctionBreakpoints", "supportsConditionalBreakpoints",
                              "supportsHitConditionalBreakpoints", "supportsEvaluateForHovers", "supportsSetVariable",
                              "supportsRestartRequest", "supportsDisassembleRequest", "supportsReadMemoryRequest",
                              "supportsWriteMemoryRequest", "supportsInstructionBreakpoints", "supportsDataBreakpoints",
                              "supportsSteppingGranularity", "supportsSetExpression", "supportsTerminateRequest"};
        for (size_t i = 0; i < sizeof caps / sizeof caps[0]; i++) c.set(caps[i], true);
        respond(req, true, c);
        return;
    }
    if (cmd == "launch" || cmd == "attach") {
        std::string program = args.get("program").as_string();
        std::string board = args.get("board").as_string();
        if (args.has("speed")) speed = args.get("speed").as_number(1.0);
        req_stop_on_entry = args.get("stopOnEntry").as_bool(false);
        entry_point = args.get("runToEntryPoint").as_string();
        const Value &dirs = args.get("sourceDirs");
        for (size_t i = 0; i < dirs.size(); i++) {
            std::string d = dirs.at(i).as_string();
            if (!d.empty()) { S.src_dirs.push_back(d); S.dbg.search.push_back(d); }
        }
        if (!board.empty()) {
            int b = find_board(board);
            if (b < 0) { respond(req, false, Value::object(), "unknown board \"" + board + "\": nano, mega, attiny2313, zero, due, bluepill"); return; }
            if (b != (int)m.board.id && !S.switch_board((Board)b, err, false)) { respond(req, false, Value::object(), err); return; }
        }
        if (!program.empty() && program != S.fw_path) {
            std::string info;
            if (!S.load(program, err, &info)) { respond(req, false, Value::object(), err); return; }
            output("console", "edb: " + std::string(S.m->board.board_name) + " (" + S.m->board.chip_name + "), " + program + info + "\n");
        }
        if (S.fw_path.empty()) { respond(req, false, Value::object(), "no firmware: set \"program\" in launch.json"); return; }
        launched = true;
        respond(req, true);
        event("initialized");
        return;
    }
    if (cmd == "configurationDone") {
        respond(req, true);
        configured = true;
        start_after_config();
        return;
    }
    if (cmd == "disconnect" || cmd == "terminate") {
        respond(req, true);
        if (cmd == "terminate") event("terminated");
        quit = true;
        return;
    }
    if (cmd == "restart") {
        S.restart();
        resume_refs();
        respond(req, true);
        start_after_config();
        return;
    }
    if (cmd == "threads") {
        Value b = Value::object(), ts = Value::array(), t = Value::object();
        t.set("id", THREAD_ID);
        t.set("name", strf("%s (%s)", m.board.board_name, m.board.chip_name));
        ts.push(t);
        b.set("threads", ts);
        respond(req, true, b);
        return;
    }
    if (cmd == "setBreakpoints") {
        std::string path = args.get("source").get("path").as_string();
        if (path.empty()) path = args.get("source").get("name").as_string();
        std::vector<int> &ids = source_bps[path];
        for (size_t i = 0; i < ids.size(); i++) S.remove_breakpoint(ids[i]);
        ids.clear();
        const Value &list = args.get("breakpoints");
        Value out = Value::array();
        for (size_t i = 0; i < list.size(); i++) {
            const Value &b = list.at(i);
            int line = (int)b.get("line").as_int();
            std::string e;
            int id = S.add_breakpoint(strf("%s:%d", path.c_str(), line), e, b.get("condition").as_string());
            Value o = Value::object();
            if (id < 0) {
                o.set("verified", false);
                o.set("message", e);
                o.set("line", line);
                out.push(o);
                continue;
            }
            ids.push_back(id);
            Breakpoint *bp = S.find_breakpoint(id);
            int hits = (int)b.get("hitCondition").as_int(0);
            if (b.get("hitCondition").is_string()) hits = atoi(b.get("hitCondition").as_string().c_str());
            if (hits > 1) bp->ignore = (uint32_t)(hits - 1);
            o.set("id", id);
            o.set("verified", bp->resolved);
            int r = bp->resolved ? S.dbg.row_at(bp->addr) : -1;
            o.set("line", r >= 0 ? S.dbg.rows[r].line : line);
            if (bp->resolved) o.set("instructionReference", hex_addr(bp->addr));
            else o.set("message", bp->error.empty() ? "pending" : bp->error);
            out.push(o);
        }
        Value body = Value::object();
        body.set("breakpoints", out);
        respond(req, true, body);
        return;
    }
    if (cmd == "setFunctionBreakpoints" || cmd == "setInstructionBreakpoints") {
        bool insn = cmd == "setInstructionBreakpoints";
        std::vector<int> &ids = insn ? instruction_bps : function_bps;
        for (size_t i = 0; i < ids.size(); i++) S.remove_breakpoint(ids[i]);
        ids.clear();
        const Value &list = args.get("breakpoints");
        Value out = Value::array();
        for (size_t i = 0; i < list.size(); i++) {
            const Value &b = list.at(i);
            std::string spec = b.get("name").as_string();
            if (insn) {
                uint32_t a;
                if (!parse_addr(b.get("instructionReference").as_string(), a)) a = 0;
                spec = strf("0x%x", (uint32_t)(a + b.get("offset").as_int(0)));
            }
            std::string e;
            int id = S.add_breakpoint(spec, e, b.get("condition").as_string());
            Value o = Value::object();
            if (id >= 0) {
                ids.push_back(id);
                Breakpoint *bp = S.find_breakpoint(id);
                o.set("id", id);
                o.set("verified", bp->resolved);
                if (bp->resolved) o.set("instructionReference", hex_addr(bp->addr));
            } else {
                o.set("verified", false);
                o.set("message", e);
            }
            out.push(o);
        }
        Value body = Value::object();
        body.set("breakpoints", out);
        respond(req, true, body);
        return;
    }
    if (cmd == "dataBreakpointInfo") {
        Value b = Value::object();
        std::string name = args.get("name").as_string();
        int ref = (int)args.get("variablesReference").as_int(0);
        std::string expr = name;
        if (ref > 0 && shown.count(ref))
            for (size_t i = 0; i < shown[ref].size(); i++) if (shown[ref][i].name == name) expr = shown[ref][i].eval;
        VarItem v;
        int frame = args.has("frameId") ? frame_of(args) : 0;
        if (ref > 0 && ref <= (int)refs.size()) frame = refs[ref - 1].frame;
        if (expr.empty() || !S.evaluate(expr, frame, v, err) || !v.lval_mem) {
            b.set("dataId", Value());
            b.set("description", "only a variable in memory can be watched");
        } else {
            b.set("dataId", frame ? strf("@%d:", frame) + expr : expr);   // an outer frame's variable carries its frame
            b.set("description", expr);
            Value at = Value::array();
            at.push("write");
            b.set("accessTypes", at);
        }
        respond(req, true, b);
        return;
    }
    if (cmd == "setDataBreakpoints") {
        for (size_t i = 0; i < data_bps.size(); i++) S.remove_breakpoint(data_bps[i]);
        data_bps.clear();
        const Value &list = args.get("breakpoints");
        Value out = Value::array();
        for (size_t i = 0; i < list.size(); i++) {
            std::string e, expr = list.at(i).get("dataId").as_string();
            int frame = 0;
            size_t colon = expr.find(':');
            if (!expr.empty() && expr[0] == '@' && colon != std::string::npos) {   // "@FRAME:expr" (dataBreakpointInfo)
                frame = (int)std::max(0L, std::min((long)Session::MAX_FRAMES, strtol(expr.c_str() + 1, 0, 10)));
                expr = expr.substr(colon + 1);
            }
            int id = S.add_watchpoint(expr, frame, e);
            Value o = Value::object();
            o.set("verified", id >= 0);
            if (id >= 0) { o.set("id", id); data_bps.push_back(id); }
            else o.set("message", e);
            out.push(o);
        }
        Value body = Value::object();
        body.set("breakpoints", out);
        respond(req, true, body);
        return;
    }
    if (cmd == "continue") { begin_run(Session::RUN_CONTINUE, req); return; }
    if (cmd == "next" || cmd == "stepIn" || cmd == "stepOut") {
        bool insn = args.get("granularity").as_string() == "instruction";
        Session::RunKind k = cmd == "stepOut" ? Session::RUN_FINISH
                           : cmd == "next" ? (insn ? Session::RUN_NEXT_INSN : Session::RUN_NEXT_LINE)
                                           : (insn ? Session::RUN_STEP_INSN : Session::RUN_STEP_LINE);
        begin_run(k, req);
        return;
    }
    if (cmd == "pause") {
        respond(req, true);
        if (S.running()) {
            S.pause();
            pump_serial();
            send_stopped(S.last_stop);
        }
        return;
    }
    if (S.running() && (cmd == "stackTrace" || cmd == "scopes" || cmd == "variables" || cmd == "evaluate" || cmd == "setVariable" ||
                        cmd == "setExpression" || cmd == "disassemble" || cmd == "readMemory" || cmd == "writeMemory")) {
        if (cmd == "evaluate" && args.get("context").as_string() == "repl") {
            // commands that make sense while running: interrupt, pin, adc, serial, info ...
        } else {
            respond(req, false, Value::object(), "the program is running");
            return;
        }
    }
    if (cmd == "stackTrace") {
        std::vector<StackFrame> bt = S.backtrace();
        int start = (int)std::max<int64_t>(0, std::min<int64_t>(Session::MAX_FRAMES, args.get("startFrame").as_int(0)));
        int levels = (int)std::max<int64_t>(0, std::min<int64_t>(Session::MAX_FRAMES, args.get("levels").as_int(0)));
        Value frames = Value::array();
        for (int i = std::max(0, start); i < (int)bt.size() && (levels <= 0 || i < start + levels); i++) {
            const StackFrame &f = bt[i];
            Value o = Value::object();
            o.set("id", f.level + 1);
            o.set("name", f.function);
            o.set("line", f.line);
            o.set("column", f.line ? 1 : 0);
            o.set("instructionPointerReference", hex_addr(f.pc));
            if (!f.file.empty()) {
                for (size_t k = 0; k < S.dbg.files.size(); k++)
                    if (S.dbg.files[k] == f.file) { o.set("source", source_json((int)k)); break; }
            } else o.set("presentationHint", "subtle");
            frames.push(o);
        }
        Value b = Value::object();
        b.set("stackFrames", frames);
        b.set("totalFrames", (int)bt.size());
        respond(req, true, b);
        return;
    }
    if (cmd == "scopes") {
        int frame = frame_of(args);
        std::vector<VarGroup> g = S.scopes(frame);
        Value sc = Value::array();
        for (size_t i = 0; i < g.size(); i++) {
            Ref r;
            r.kind = g[i].kind == VarGroup::CORE ? Ref::CORE : Ref::GROUP;
            r.frame = frame;
            r.group = (int)i;
            Value o = Value::object();
            o.set("name", g[i].title);
            o.set("variablesReference", add_ref(r));
            o.set("presentationHint", g[i].kind == VarGroup::FUNCTION || g[i].kind == VarGroup::INLINED ? "locals" : "globals");
            o.set("expensive", g[i].kind == VarGroup::CORE);
            sc.push(o);
        }
        Ref rr;
        rr.kind = Ref::REGISTERS;
        rr.frame = frame;
        rr.group = 0;
        Value o = Value::object();
        o.set("name", "Registers");
        o.set("variablesReference", add_ref(rr));
        o.set("presentationHint", "registers");
        o.set("expensive", false);
        sc.push(o);
        Ref rp;
        rp.kind = Ref::PINS;
        rp.frame = frame;
        rp.group = 0;
        Value p = Value::object();
        p.set("name", "Pins");
        p.set("variablesReference", add_ref(rp));
        p.set("expensive", false);
        sc.push(p);
        Value b = Value::object();
        b.set("scopes", sc);
        respond(req, true, b);
        return;
    }
    if (cmd == "variables") {
        int ref = (int)args.get("variablesReference").as_int(0);
        if (ref < 1 || ref > (int)refs.size()) { respond(req, false, Value::object(), "stale variable reference"); return; }
        Ref r = refs[ref - 1];
        shown[ref].clear();
        Value vars = Value::array();
        if (r.kind == Ref::GROUP || r.kind == Ref::CORE) {
            std::vector<VarGroup> g = S.scopes(r.frame, r.kind == Ref::CORE);
            if (r.group < (int)g.size()) {
                const VarGroup &grp = g[r.group];
                for (size_t i = 0; i < grp.vars.size(); i++) {
                    const VarItem &v = grp.vars[i];
                    std::string eval = v.ident.empty() ? v.name : v.ident;
                    if (grp.kind == VarGroup::STATICS && !grp.function.empty() && !v.ident.empty()) eval = grp.function + "::" + v.ident;
                    vars.push(var_json(v, eval, ref));
                }
            }
        } else if (r.kind == Ref::CHILDREN) {
            std::vector<VarItem> kids = S.children(r.item);
            for (size_t i = 0; i < kids.size(); i++) {
                const std::string &n = kids[i].name;
                std::string eval;
                if (!r.eval_name.empty()) eval = !n.empty() && n[0] == '[' ? r.eval_name + n : "(" + r.eval_name + ")." + n;
                vars.push(var_json(kids[i], eval, ref));
            }
        } else if (r.kind == Ref::REGISTERS) {
            dwarf::Machine fm = S.frame_machine(r.frame);
            for (int i = 0; i < m.reg_count(); i++) {
                RegInfo ri = m.reg_info(i);
                uint32_t v = m.reg(i);
                std::string n = ri.name;
                if (r.frame > 0) {
                    if (n == "pc" || n == "PC") v = fm.pc;
                    else if (n == "sp" || n == "SP") v = fm.sp;
                    else if (i < fm.nregs) v = fm.regs[i];
                }
                Value o = Value::object();
                o.set("name", n);
                o.set("value", ri.bits <= 8 ? strf("0x%02x", v) : ri.bits <= 16 ? strf("0x%04x", v) : strf("0x%08x", v));
                o.set("evaluateName", "$" + n);
                o.set("variablesReference", 0);
                vars.push(o);
                Shown sh = {n, "$" + n, VarItem(), true, i};
                shown[ref].push_back(sh);
            }
        } else if (r.kind == Ref::PINS) {
            for (int i = 0; i < m.board.npins; i++) {
                Value o = Value::object();
                o.set("name", strf("%s (%s)", m.board.pin_names[i], m.pin_port_name(i).c_str()));
                o.set("value", strf("%d %s", m.level(i), m.pin_mode(i).c_str()));
                o.set("variablesReference", 0);
                vars.push(o);
            }
        }
        Value b = Value::object();
        b.set("variables", vars);
        respond(req, true, b);
        return;
    }
    if (cmd == "setVariable") {
        int ref = (int)args.get("variablesReference").as_int(0);
        std::string name = args.get("name").as_string(), value = args.get("value").as_string();
        const Shown *sh = 0;
        if (shown.count(ref))
            for (size_t i = 0; i < shown[ref].size(); i++) if (shown[ref][i].name == name) sh = &shown[ref][i];
        if (!sh) { respond(req, false, Value::object(), "unknown variable " + name); return; }
        Value b = Value::object();
        if (sh->reg && refs[ref - 1].frame > 0) { respond(req, false, Value::object(), "registers are written in the innermost frame only"); return; }
        if (sh->reg) {
            VarItem v;
            if (!S.evaluate(value, 0, v, err)) { respond(req, false, Value::object(), err); return; }
            m.set_reg(sh->reg_index, (uint32_t)v.num);
            b.set("value", strf("0x%x", m.reg(sh->reg_index)));
            respond(req, true, b);
            return;
        }
        if (!S.set_value(sh->item, value, err)) { respond(req, false, Value::object(), err); return; }
        VarItem now;
        if (!sh->eval.empty() && S.evaluate(sh->eval, sh->item.frame, now, err)) b.set("value", S.value_text(now));
        else b.set("value", value);
        respond(req, true, b);
        return;
    }
    if (cmd == "setExpression") {
        int frame = frame_of(args);
        std::string expr = args.get("expression").as_string();
        if (!S.assign(expr, args.get("value").as_string(), frame, err)) { respond(req, false, Value::object(), err); return; }
        VarItem v;
        Value b = Value::object();
        if (S.evaluate(expr, frame, v, err)) b.set("value", S.value_text(v));
        respond(req, true, b);
        return;
    }
    if (cmd == "evaluate") {
        std::string expr = args.get("expression").as_string(), ctx = args.get("context").as_string();
        int frame = frame_of(args);
        Value b = Value::object();
        bool force_cmd = false;
        if (expr.compare(0, 6, "-exec ") == 0) { expr = expr.substr(6); force_cmd = true; }
        else if (!expr.empty() && expr[0] == '`') { expr = expr.substr(1); force_cmd = true; }
        VarItem v;
        std::string eerr;
        if (!force_cmd && !S.running() && S.evaluate(expr, frame, v, eerr)) {
            b.set("result", S.value_text(v));
            std::string t = S.type_text(v);
            if (!t.empty()) b.set("type", t);
            int ref = 0;
            if (S.expandable(v)) {
                Ref r;
                r.kind = Ref::CHILDREN;
                r.frame = frame;
                r.group = 0;
                r.item = v;
                r.eval_name = expr;
                ref = add_ref(r);
            }
            b.set("variablesReference", ref);
            if (v.lval_mem) b.set("memoryReference", hex_addr(S.target_data(v.addr)));
            respond(req, true, b);
            return;
        }
        if (ctx != "repl") { respond(req, false, Value::object(), eerr.empty() ? "the program is running" : eerr); return; }
        // the Debug Console: an edb command
        C.frame = frame;
        std::string out;
        bool keep = C.execute(expr, out);
        if (out.compare(0, 19, "Undefined command: ") == 0 && !eerr.empty() && !force_cmd) out = eerr + "\n";
        b.set("result", Commands::strip_rich(out));
        b.set("variablesReference", 0);
        respond(req, true, b);
        if (C.run_started()) {
            resume_refs();
            Value cb = Value::object();
            cb.set("threadId", THREAD_ID);
            cb.set("allThreadsContinued", true);
            event("continued", cb);
        } else if (S.last_stop.reason == StopReason::Pause && !S.running() && expr.compare(0, 9, "interrupt") == 0) {
            send_stopped(S.last_stop);
        }
        if (!keep) { event("terminated"); quit = true; }
        return;
    }
    if (cmd == "readMemory") {
        uint32_t a;
        if (!parse_addr(args.get("memoryReference").as_string(), a)) { respond(req, false, Value::object(), "bad memoryReference"); return; }
        a += (uint32_t)args.get("offset").as_int(0);
        size_t n = (size_t)std::max<int64_t>(0, std::min<int64_t>((int64_t)MAX_MEMORY_REQUEST, args.get("count").as_int(0)));
        std::vector<uint8_t> bytes;
        Value b = Value::object();
        b.set("address", hex_addr(a));
        if (!S.read_target(a, n, bytes)) {
            b.set("unreadableBytes", (int)n);
        } else {
            b.set("data", base64_encode(bytes));
            if (bytes.size() < n) b.set("unreadableBytes", (int)(n - bytes.size()));
        }
        respond(req, true, b);
        return;
    }
    if (cmd == "writeMemory") {
        uint32_t a;
        std::vector<uint8_t> bytes;
        if (!parse_addr(args.get("memoryReference").as_string(), a) || !base64_decode(args.get("data").as_string(), bytes) ||
            bytes.size() > MAX_MEMORY_REQUEST) {
            respond(req, false, Value::object(), "bad writeMemory arguments");
            return;
        }
        a += (uint32_t)args.get("offset").as_int(0);
        if (!S.write_target(a, bytes)) { respond(req, false, Value::object(), "memory not writable at " + hex_addr(a)); return; }
        Value b = Value::object();
        b.set("bytesWritten", (int)bytes.size());
        respond(req, true, b);
        event("memory", [&] { Value e = Value::object(); e.set("memoryReference", hex_addr(a)); e.set("offset", 0); e.set("count", (int)bytes.size()); return e; }());
        return;
    }
    if (cmd == "disassemble") {
        uint32_t ref;
        if (!parse_addr(args.get("memoryReference").as_string(), ref)) { respond(req, false, Value::object(), "bad memoryReference"); return; }
        ref += (uint32_t)args.get("offset").as_int(0);
        int ioff = (int)std::max<int64_t>(-MAX_DISASSEMBLE, std::min<int64_t>(MAX_DISASSEMBLE, args.get("instructionOffset").as_int(0)));
        int count = (int)std::max<int64_t>(0, std::min<int64_t>(MAX_DISASSEMBLE, args.get("instructionCount").as_int(0)));
        ref &= ~1u;
        // instructions before ref: decode forward from far enough back and keep those that land on ref
        std::vector<uint32_t> before;
        if (ioff < 0) {
            uint32_t back = (uint32_t)(-ioff) * MAX_INSN_BYTES;
            for (uint32_t shift = 0; shift < (uint32_t)MAX_INSN_BYTES; shift += MIN_INSN_BYTES) {
                uint32_t lo = ref > back + shift ? ref - back - shift : 0;
                std::vector<uint32_t> list;
                uint32_t a = lo;
                while (a < ref) { int len = 0; S.disassemble_one(a, len); list.push_back(a); a += (uint32_t)std::max(MIN_INSN_BYTES, len); }
                if (a == ref) { before = list; break; }
            }
        }
        Value insns = Value::array();
        std::vector<uint32_t> addrs;
        int need_before = ioff < 0 ? -ioff : 0;
        for (int i = need_before - (int)before.size(); i > 0; i--) addrs.push_back(UINT32_MAX);   // padding
        for (size_t i = before.size() > (size_t)need_before ? before.size() - (size_t)need_before : 0; i < before.size(); i++) addrs.push_back(before[i]);
        uint32_t a = ref;
        for (int i = 0; i < ioff; i++) { int len = 0; S.disassemble_one(a, len); a += (uint32_t)std::max(MIN_INSN_BYTES, len); }
        while ((int)addrs.size() < count) { addrs.push_back(a); int len = 0; S.disassemble_one(a, len); a += (uint32_t)std::max(MIN_INSN_BYTES, len); }
        addrs.resize((size_t)count);
        int last_line = -1, last_file = -1;
        for (size_t i = 0; i < addrs.size(); i++) {
            Value o = Value::object();
            if (addrs[i] == UINT32_MAX) {
                o.set("address", hex_addr(0));
                o.set("instruction", "");
                o.set("presentationHint", "invalid");
                insns.push(o);
                continue;
            }
            int len = 0;
            std::string text = S.disassemble_one(addrs[i], len);
            std::string bytes;
            for (int k = 0; k < std::max(MIN_INSN_BYTES, len); k++) bytes += strf("%02x ", S.code_byte(addrs[i] + (uint32_t)k));
            o.set("address", hex_addr(addrs[i]));
            o.set("instruction", text);
            o.set("instructionBytes", bytes);
            std::string sym = S.symbol_at(addrs[i]);
            if (!sym.empty()) o.set("symbol", sym);
            int r = S.dbg.row_at(addrs[i]);
            if (r >= 0 && (S.dbg.rows[r].line != last_line || S.dbg.rows[r].file != last_file)) {
                o.set("location", source_json(S.dbg.rows[r].file));
                o.set("line", S.dbg.rows[r].line);
                last_line = S.dbg.rows[r].line;
                last_file = S.dbg.rows[r].file;
            }
            insns.push(o);
        }
        Value b = Value::object();
        b.set("instructions", insns);
        respond(req, true, b);
        return;
    }
    if (cmd == "source") { respond(req, false, Value::object(), "source not available"); return; }
    respond(req, false, Value::object(), "unsupported request " + cmd);
}

} // namespace arduinoemu
