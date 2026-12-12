// arduinoEmu - GDB remote serial protocol server (gdb_server.h).
// SPDX-License-Identifier: MIT
#include "arduinoemu/gdb_server.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include "arduinoemu/util.h"

namespace arduinoemu {

using detail::strf;

namespace {
const char *DEFAULT_HOST = "127.0.0.1";
const int SIG_INT = 2, SIG_TRAP = 5, SIG_SEGV = 11;
const char INTERRUPT_BYTE = 0x03;
const double MAX_SLICE_S = 0.05;          // emulated seconds between looks at the socket (at speed 1)
const uint64_t FAST_SLICE = 400000;       // cycles per slice at speed 0
const int PACE_POLL_MS = 2;
const size_t READ_CHUNK = 4096;
const int LISTEN_BACKLOG = 1;
const size_t MAX_XFER_CHUNK = 4000;       // qXfer answer bytes per packet
const int SEND_POLL_MS = 100;             // waiting for a full socket buffer to drain
const int MAX_SEND_WAITS = 50;            // a client that reads nothing for 5 s is dropped (it would stall the TUI)

int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
bool from_hex(const std::string &h, std::vector<uint8_t> &out) {
    out.clear();
    if (h.size() % 2) return false;
    for (size_t i = 0; i < h.size(); i += 2) {
        int a = hexval(h[i]), b = hexval(h[i + 1]);
        if (a < 0 || b < 0) return false;
        out.push_back((uint8_t)(a * 16 + b));
    }
    return true;
}
std::string to_hex(const std::string &s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) o += strf("%02x", (unsigned char)s[i]);
    return o;
}
bool parse_hex_u32(const std::string &s, uint32_t &v) {
    if (s.empty() || s.size() > 8) return false;
    v = 0;
    for (size_t i = 0; i < s.size(); i++) {
        int d = hexval(s[i]);
        if (d < 0) return false;
        v = v * 16 + (uint32_t)d;
    }
    return true;
}
// "addr,len" (hex)
bool parse_addr_len(const std::string &s, uint32_t &a, uint32_t &n) {
    size_t c = s.find(',');
    return c != std::string::npos && parse_hex_u32(s.substr(0, c), a) && parse_hex_u32(s.substr(c + 1), n);
}
}

GdbServer::GdbServer(Session &s, Commands &c) : S(s), C(c) {
    prev_on_stop = S.on_stop;
    S.on_stop = [this](const StopInfo &st) {
        if (prev_on_stop) prev_on_stop(st);
        stopped(st);
    };
}

GdbServer::~GdbServer() {
    S.on_stop = prev_on_stop;
    close_all();
}

bool GdbServer::listen(const std::string &addr, std::string &err) {
    std::string h = DEFAULT_HOST, p = addr;
    size_t colon = addr.rfind(':');
    if (colon != std::string::npos) {
        if (colon > 0) h = addr.substr(0, colon);
        p = addr.substr(colon + 1);
    }
    if (h == "localhost") h = DEFAULT_HOST;
    char *e = 0;
    long port = strtol(p.c_str(), &e, 10);
    if (p.empty() || !e || *e || port < 0 || port > 65535) { err = "bad port in \"" + addr + "\" ([HOST:]PORT)"; return false; }
    sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, h.c_str(), &sa.sin_addr) != 1) { err = "bad host \"" + h + "\" (an IPv4 address)"; return false; }
    lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (lfd < 0) { err = strf("socket: %s", strerror(errno)); return false; }
    int one = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (bind(lfd, (sockaddr *)&sa, sizeof sa) < 0 || ::listen(lfd, LISTEN_BACKLOG) < 0) {
        err = strf("cannot listen on %s:%ld: %s", h.c_str(), port, strerror(errno));
        ::close(lfd);
        lfd = -1;
        return false;
    }
    fcntl(lfd, F_SETFL, fcntl(lfd, F_GETFL) | O_NONBLOCK);
    socklen_t sl = sizeof sa;
    getsockname(lfd, (sockaddr *)&sa, &sl);
    bound_port = ntohs(sa.sin_port);
    host = h;
    status = "gdb server on " + address();
    if (h.compare(0, 4, "127.") != 0) status += ": open to the network, no authentication";
    return true;
}

std::string GdbServer::address() const { return strf("%s:%d", host.c_str(), bound_port); }

void GdbServer::drop_client() {
    drops++;
    fresh = true;
    if (cfd >= 0) ::close(cfd);
    cfd = -1;
    inbuf.clear();
    no_ack = false;
    waiting = false;
    if (lfd >= 0) status = "gdb server on " + address() + (host.compare(0, 4, "127.") ? ": open to the network, no authentication" : "");
}

void GdbServer::close_all() {
    drop_client();
    if (lfd >= 0) ::close(lfd);
    lfd = -1;
}

void GdbServer::accept_client() {
    sockaddr_in sa;
    socklen_t sl = sizeof sa;
    int fd = accept(lfd, (sockaddr *)&sa, &sl);
    if (fd < 0) return;
    if (cfd >= 0) { ::close(fd); return; }   // one client at a time
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
#ifdef SO_NOSIGPIPE
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    cfd = fd;
    char ip[INET_ADDRSTRLEN] = "?";
    inet_ntop(AF_INET, &sa.sin_addr, ip, sizeof ip);
    status = strf("gdb connected from %s:%d", ip, ntohs(sa.sin_port));
    // gdb attaches to a stopped target
    if (S.running()) S.pause();
}

bool GdbServer::read_client() {
    char buf[READ_CHUNK];
    for (;;) {
        ssize_t n = read(cfd, buf, sizeof buf);
        if (n > 0) {
            inbuf.append(buf, (size_t)n);
            if (inbuf.size() > MAX_INBUF) return false;   // a client sending faster than packets are answered
            continue;
        }
        if (n == 0) return false;
        if (errno == EINTR) continue;
        return errno == EAGAIN || errno == EWOULDBLOCK;
    }
}

void GdbServer::send_raw(const std::string &s) {
    if (capture) { outbuf += s; return; }
    if (cfd < 0) return;
    size_t off = 0;
    int waits = 0;
    while (off < s.size()) {
        ssize_t n = send(cfd, s.data() + off, s.size() - off,
#ifdef MSG_NOSIGNAL
                         MSG_NOSIGNAL
#else
                         0
#endif
        );
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (++waits > MAX_SEND_WAITS) { drop_client(); return; }
            pollfd pfd = {cfd, POLLOUT, 0};
            poll(&pfd, 1, SEND_POLL_MS);
            continue;
        }
        if (n <= 0) { drop_client(); return; }
        off += (size_t)n;
    }
}

void GdbServer::reply(const std::string &payload) {
    std::string out = "$";
    uint8_t sum = 0;
    for (size_t i = 0; i < payload.size(); i++) {
        char c = payload[i];
        if (c == '$' || c == '#' || c == '}' || c == '*') {
            out += '}';
            c ^= 0x20;
            sum = (uint8_t)(sum + '}');
        }
        out += c;
        sum = (uint8_t)(sum + (uint8_t)c);
    }
    send_raw(out + strf("#%02x", sum));
}

void GdbServer::process() {
    // A gdb client's first byte is an ack, a packet or Ctrl-C. Anything else (an HTTP request a web page sent to
    // 127.0.0.1, say) closes the connection before a byte of it is obeyed.
    if (fresh && !inbuf.empty()) {
        char c0 = inbuf[0];
        if (c0 != '+' && c0 != '-' && c0 != '$' && c0 != INTERRUPT_BYTE) { drop_client(); return; }
        fresh = false;
    }
    size_t pos = 0;   // a read cursor: inbuf is erased once at the end (junk byte by byte would be quadratic)
    while (pos < inbuf.size()) {
        char c = inbuf[pos];
        if (c == '+' || c == '-') { pos++; continue; }   // acks (no resend: TCP does not lose packets)
        if (c == INTERRUPT_BYTE) {
            pos++;
            if (S.running()) S.pause();   // the stop reply goes out through on_stop
            continue;
        }
        if (c != '$') { pos++; continue; }
        size_t hash = inbuf.find('#', pos);
        if (hash == std::string::npos || hash - pos > MAX_PACKET + 1) {
            if (inbuf.size() - pos > MAX_PACKET + 1) { drop_client(); return; }   // longer than we said we take
            break;
        }
        if (inbuf.size() < hash + 3) break;
        std::string body = inbuf.substr(pos + 1, hash - pos - 1);
        int h1 = hexval(inbuf[hash + 1]), h2 = hexval(inbuf[hash + 2]);
        pos = hash + 3;
        uint8_t sum = 0;
        for (size_t i = 0; i < body.size(); i++) sum = (uint8_t)(sum + (uint8_t)body[i]);
        if (!no_ack) {
            if (h1 < 0 || h2 < 0 || sum != (uint8_t)(h1 * 16 + h2)) { send_raw("-"); continue; }
            send_raw("+");
        }
        // binary data (X): '}' escapes the next byte
        std::string p;
        for (size_t i = 0; i < body.size(); i++) {
            if (body[i] == '}' && i + 1 < body.size()) p += (char)(body[++i] ^ 0x20);
            else p += body[i];
        }
        size_t gen = drops;
        packet(p);
        if (drops != gen) return;   // the packet ended the connection (k, D): inbuf is already empty
    }
    inbuf.erase(0, std::min(pos, inbuf.size()));   // a failed send may have dropped the client (and emptied inbuf)
}

int GdbServer::reg_bytes(int i) const {
    RegInfo ri = S.m->reg_info(i);
    return ri.bits / 8;
}

std::string GdbServer::read_regs() const {
    std::string o;
    for (int i = 0; i < S.m->reg_count(); i++) {
        uint32_t v = S.m->reg(i);
        for (int b = 0; b < reg_bytes(i); b++) o += strf("%02x", (v >> (8 * b)) & 0xFF);
    }
    return o;
}

bool GdbServer::write_regs(const std::string &hex) {
    std::vector<uint8_t> b;
    if (!from_hex(hex, b)) return false;
    size_t off = 0;
    for (int i = 0; i < S.m->reg_count() && off < b.size(); i++) {
        int n = reg_bytes(i);
        if (off + (size_t)n > b.size()) break;
        uint32_t v = 0;
        for (int k = 0; k < n; k++) v |= (uint32_t)b[off + (size_t)k] << (8 * k);
        S.m->set_reg(i, v);
        off += (size_t)n;
    }
    return true;
}

bool GdbServer::read_mem(uint32_t addr, size_t n, std::string &hex) const {
    std::vector<uint8_t> b;
    if (!S.read_target(addr, std::min(n, MAX_PACKET / 2), b) || (b.empty() && n)) return false;
    hex.clear();
    for (size_t i = 0; i < b.size(); i++) hex += strf("%02x", b[i]);
    return true;
}

bool GdbServer::write_mem(uint32_t addr, const std::vector<uint8_t> &b) { return S.write_target(addr, b); }

std::string GdbServer::target_xml() const {
    Machine &m = *S.m;
    std::string x = "<?xml version=\"1.0\"?><!DOCTYPE target SYSTEM \"gdb-target.dtd\"><target version=\"1.0\">"
                    "<architecture>arm</architecture><feature name=\"org.gnu.gdb.arm.m-profile\">";
    for (int i = 0; i < m.reg_count(); i++) {
        RegInfo ri = m.reg_info(i);
        std::string n = ri.name;
        if (n == "msp") x += "</feature><feature name=\"org.gnu.gdb.arm.m-system\">";
        std::string type = n == "sp" || n == "msp" || n == "psp" ? "data_ptr" : n == "pc" || n == "lr" ? "code_ptr" : "int";
        x += strf("<reg name=\"%s\" bitsize=\"%d\" regnum=\"%d\" type=\"%s\"/>", ri.name, ri.bits, i, type.c_str());
    }
    return x + "</feature></target>";
}

std::string GdbServer::xfer(const std::string &annex, const std::string &range) const {
    if (S.m->board.arch != ARCH_ARM || annex != "target.xml") return "E00";
    uint32_t off, len;
    if (!parse_addr_len(range, off, len)) return "E01";
    std::string x = target_xml();
    if (off >= x.size()) return "l";
    len = std::min<uint32_t>(len, (uint32_t)MAX_XFER_CHUNK);
    std::string part = x.substr(off, len);
    return (off + part.size() >= x.size() ? "l" : "m") + part;
}

std::string GdbServer::stop_reply(const StopInfo &st) const {
    int sig = st.reason == StopReason::Pause ? SIG_INT : st.reason == StopReason::Fault ? SIG_SEGV : SIG_TRAP;
    std::string r = strf("T%02x", sig);
    if (st.reason == StopReason::Breakpoint) r += "swbreak:;";
    if (st.reason == StopReason::Watchpoint) {
        for (size_t i = 0; i < S.wps.size(); i++)
            if (S.wps[i].id == st.id) {
                uint32_t a = S.wps[i].addr + (S.m->board.arch == ARCH_AVR ? Session::AVR_DATA_SPACE : 0);
                r += strf("watch:%x;", a);
            }
    }
    return r + "thread:1;";
}

void GdbServer::stopped(const StopInfo &st) {
    if (!waiting) return;
    waiting = false;
    reply(stop_reply(st));
}

void GdbServer::resume(Session::RunKind k) {
    std::string err;
    waiting = true;
    if (!S.start(k, err)) {   // cannot start: report the target as stopped where it is
        waiting = false;
        reply(stop_reply(S.last_stop));
    }
}

std::string GdbServer::monitor(const std::string &hex_cmd) {
    std::vector<uint8_t> b;
    if (!from_hex(hex_cmd, b)) return "E01";
    std::string cmd(b.begin(), b.end()), out;
    while (cmd.compare(0, 8, "monitor ") == 0) cmd = cmd.substr(8);   // "monitor monitor ..." is one command
    bool files = C.host_files;
    C.host_files = false;   // a gdb client controls the board, not this machine's files
    bool keep = C.execute(cmd, out);
    C.host_files = files;
    if (!keep) out += "(\"quit\" ends gdb's session from gdb: detach or kill)\n";
    if (C.run_started()) {
        // a run from "monitor continue": gdb is not told the target runs; stop it again, as gdb expects
        S.pause();
        out += "(runs are started with gdb's own commands: continue, step, next)\n";
    }
    out = Commands::strip_rich(out);
    if (!out.empty()) reply("O" + to_hex(out));
    return "OK";
}

void GdbServer::packet(const std::string &p) {
    if (p.empty()) { reply(""); return; }
    char c = p[0];
    std::string a = p.substr(1);
    Machine &m = *S.m;
    switch (c) {
    case '?': reply(stop_reply(S.last_stop)); return;
    case 'g': reply(read_regs()); return;
    case 'G': reply(write_regs(a) ? "OK" : "E01"); return;
    case 'p': {
        uint32_t i;
        if (!parse_hex_u32(a, i) || i >= (uint32_t)m.reg_count()) { reply("E00"); return; }
        std::string o;
        uint32_t v = m.reg((int)i);
        for (int b = 0; b < reg_bytes((int)i); b++) o += strf("%02x", (v >> (8 * b)) & 0xFF);
        reply(o);
        return;
    }
    case 'P': {
        size_t eq = a.find('=');
        uint32_t i;
        std::vector<uint8_t> b;
        if (eq == std::string::npos || !parse_hex_u32(a.substr(0, eq), i) || i >= (uint32_t)m.reg_count() || !from_hex(a.substr(eq + 1), b)) {
            reply("E01");
            return;
        }
        uint32_t v = 0;
        for (size_t k = 0; k < b.size() && k < 4; k++) v |= (uint32_t)b[k] << (8 * k);
        m.set_reg((int)i, v);
        reply("OK");
        return;
    }
    case 'm': {
        uint32_t addr, n;
        std::string hex;
        if (!parse_addr_len(a, addr, n) || !read_mem(addr, n, hex)) { reply("E01"); return; }
        reply(hex);
        return;
    }
    case 'M': {
        size_t colon = a.find(':');
        uint32_t addr, n;
        std::vector<uint8_t> b;
        if (colon == std::string::npos || !parse_addr_len(a.substr(0, colon), addr, n) || !from_hex(a.substr(colon + 1), b) || b.size() != n) {
            reply("E01");
            return;
        }
        reply(write_mem(addr, b) ? "OK" : "E02");
        return;
    }
    case 'X': {
        size_t colon = a.find(':');
        uint32_t addr, n;
        if (colon == std::string::npos || !parse_addr_len(a.substr(0, colon), addr, n)) { reply("E01"); return; }
        std::string data = a.substr(colon + 1);
        if (data.size() != n) { reply("E01"); return; }
        reply(write_mem(addr, std::vector<uint8_t>(data.begin(), data.end())) ? "OK" : "E02");
        return;
    }
    case 'c':
    case 's': {
        if (!a.empty()) {
            uint32_t addr;
            if (parse_hex_u32(a, addr)) m.set_reg(m.board.arch == ARCH_ARM ? 15 : 34, addr);
        }
        resume(c == 'c' ? Session::RUN_CONTINUE : Session::RUN_STEP_INSN);
        return;
    }
    case 'C':
    case 'S': resume(c == 'C' ? Session::RUN_CONTINUE : Session::RUN_STEP_INSN); return;   // the signal is ignored
    case 'H':
    case 'T': reply("OK"); return;
    case 'k':
        S.restart();
        drop_client();
        return;
    case 'D': {   // detach: the target runs on (the protocol's rule), gdb's breakpoints go
        reply("OK");
        for (std::map<uint32_t, int>::iterator it = bps.begin(); it != bps.end(); ++it) S.remove_breakpoint(it->second);
        for (std::map<uint32_t, int>::iterator it = wps.begin(); it != wps.end(); ++it) S.remove_breakpoint(it->second);
        bps.clear();
        wps.clear();
        drop_client();
        std::string err;
        S.start(Session::RUN_CONTINUE, err);
        return;
    }
    case 'R': S.restart(); return;
    case 'Z':
    case 'z': {
        // Z0/Z1 breakpoint, Z2 write watchpoint; Z3 read / Z4 access watchpoints are not offered
        size_t c1 = a.find(','), c2 = c1 == std::string::npos ? c1 : a.find(',', c1 + 1);
        uint32_t addr, kind;
        if (a.empty() || c1 != 1 || c2 == std::string::npos || !parse_hex_u32(a.substr(2, c2 - 2), addr) || !parse_hex_u32(a.substr(c2 + 1, a.find(';', c2) - c2 - 1), kind)) {
            reply("E01");
            return;
        }
        char type = a[0];
        bool set = c == 'Z';
        std::string err;
        if (type == '0' || type == '1') {
            addr &= ~1u;
            if (set) {
                if (bps.count(addr) && S.find_breakpoint(bps[addr])) { reply("OK"); return; }   // still there (it may
                                                                                                  // have been deleted by monitor or the TUI)
                int id = S.add_breakpoint(strf("0x%x", addr), err);
                if (id < 0) { reply("E02"); return; }
                bps[addr] = id;
            } else if (bps.count(addr)) {
                S.remove_breakpoint(bps[addr]);
                bps.erase(addr);
            }
            reply("OK");
            return;
        }
        if (type == '2') {
            uint32_t da = addr;
            if (m.board.arch == ARCH_AVR) {
                if (addr < Session::AVR_DATA_SPACE || addr >= Session::AVR_EEPROM_SPACE) { reply("E03"); return; }
                da = addr - Session::AVR_DATA_SPACE;
            }
            if (set) {
                if (wps.count(addr)) S.remove_breakpoint(wps[addr]);   // one per address: a second Z2 replaces it
                int id = S.add_watch_address(da, kind, err);
                if (id < 0) { reply("E03"); return; }
                wps[addr] = id;
            } else if (wps.count(addr)) {
                S.remove_breakpoint(wps[addr]);
                wps.erase(addr);
            }
            reply("OK");
            return;
        }
        reply("");
        return;
    }
    case 'q':
    case 'Q':
    case 'v': break;
    default: reply(""); return;
    }
    // the named packets
    if (p.compare(0, 10, "qSupported") == 0) {
        std::string r = strf("PacketSize=%zx;QStartNoAckMode+;swbreak+;hwbreak+;vContSupported+", MAX_PACKET);
        if (m.board.arch == ARCH_ARM) r += ";qXfer:features:read+";
        reply(r);
        return;
    }
    if (p == "QStartNoAckMode") { reply("OK"); no_ack = true; return; }
    if (p == "qC") { reply("QC1"); return; }
    if (p == "qfThreadInfo") { reply("m1"); return; }
    if (p == "qsThreadInfo") { reply("l"); return; }
    if (p == "qAttached") { reply("1"); return; }
    if (p.compare(0, 16, "qThreadExtraInfo") == 0) { reply(to_hex(strf("%s (%s)", m.board.board_name, m.board.chip_name))); return; }
    if (p.compare(0, 20, "qXfer:features:read:") == 0) {
        std::string rest = p.substr(20);
        size_t colon = rest.find(':');
        if (colon == std::string::npos) { reply("E00"); return; }
        reply(xfer(rest.substr(0, colon), rest.substr(colon + 1)));
        return;
    }
    if (p.compare(0, 6, "qRcmd,") == 0) { reply(monitor(p.substr(6))); return; }
    if (p == "vCont?") { reply("vCont;c;C;s;S;t"); return; }
    if (p.compare(0, 6, "vCont;") == 0) {
        // one CPU: the first action decides
        char act = p.size() > 6 ? p[6] : 'c';
        if (act == 't') { if (S.running()) S.pause(); reply(stop_reply(S.last_stop)); return; }
        resume(act == 's' || act == 'S' ? Session::RUN_STEP_INSN : Session::RUN_CONTINUE);
        return;
    }
    if (p.compare(0, 4, "vRun") == 0) { S.restart(); reply(stop_reply(S.last_stop)); return; }
    if (p == "vMustReplyEmpty") { reply(""); return; }
    reply("");
}

void GdbServer::service() {
    if (lfd >= 0) accept_client();   // a second client is accepted and closed at once (else poll() spins on it)
    if (cfd < 0) return;
    if (!read_client()) { drop_client(); return; }
    process();
}

std::string GdbServer::feed(const std::string &bytes) {
    capture = true;   // from now on replies are kept for take()
    inbuf += bytes;
    process();
    return take();
}

int GdbServer::run() {
    double last = detail::mono();
    Machine *mp;
    while (lfd >= 0) {
        pollfd pfd[2];
        int n = 0;
        pfd[n++] = {lfd, POLLIN, 0};
        if (cfd >= 0) pfd[n++] = {cfd, POLLIN, 0};
        int timeout = S.running() ? (speed > 0 ? PACE_POLL_MS : 0) : -1;
        int r = poll(pfd, (nfds_t)n, timeout);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        service();
        if (!S.running()) { last = detail::mono(); continue; }
        mp = S.m.get();
        uint64_t slice = FAST_SLICE;
        if (speed > 0) {
            double now = detail::mono();
            double dt = std::min(now - last, MAX_SLICE_S);
            last = now;
            slice = std::max<uint64_t>(1, (uint64_t)(dt * mp->f_cpu * speed));
        }
        StopInfo st;
        S.advance(slice, st);   // a stop reaches gdb through on_stop
        std::string out = S.serial_out();
        if (!out.empty()) { fwrite(out.data(), 1, out.size(), stdout); fflush(stdout); }
    }
    return 0;
}

} // namespace arduinoemu
