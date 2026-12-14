// edb - arduinoEmu's debugger without a screen: gdb's commands on the command line, the Debug Adapter Protocol
// for VS Code (--dap) and the GDB remote protocol for gdb, CLion, Eclipse (--gdb). All three drive the same
// arduinoemu::Session as the TUI does.
// SPDX-License-Identifier: MIT
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <poll.h>
#include <string>
#include <unistd.h>
#include <vector>

#include "arduinoemu/commands.h"
#include "arduinoemu/dap_server.h"
#include "arduinoemu/gdb_server.h"
#include "arduinoemu/session.h"
#include "arduinoemu/util.h"

using namespace arduinoemu;

namespace {
const double DEFAULT_SPEED = 1.0;          // real time
const double MAX_SLICE_S = 0.05;           // emulated time run between checks for Ctrl-C (at speed 1)
const uint64_t FAST_SLICE = 400000;        // cycles per slice when running as fast as possible
const useconds_t PACE_SLEEP_US = 2000;     // sleep between real-time slices

std::atomic<bool> g_interrupt(false);
void on_sigint(int) { g_interrupt = true; }

void usage(const char *p) {
    fprintf(stderr,
            "usage: %s [options] [firmware.{elf,hex,bin}]\n"
            "  gdb-like debugger for the arduinoEmu boards: Nano, Mega 2560, ATtiny2313, Zero, Due, Blue Pill\n"
            "  --board B       nano, mega, attiny2313, zero, due, bluepill (default: from the .elf, else nano); --mcu too\n"
            "  -x FILE         run edb commands from FILE (after loading the firmware)\n"
            "  -ex CMD         run one command (repeatable, in order with -x)\n"
            "  -batch          run -x / -ex and quit (a run command waits for the program to stop)\n"
            "  -q              no banner\n"
            "  --dap           serve the Debug Adapter Protocol on stdin/stdout (VS Code, nvim-dap, ...)\n"
            "  --gdb [HOST:]PORT  serve the GDB remote protocol (127.0.0.1 unless HOST is given)\n"
            "  --speed X       x real time (default 1); 0 = as fast as possible\n"
            "  --max-time S    a run longer than S simulated seconds pauses (batch safety)\n"
            "  -S DIR          look for source files in DIR too\n"
            "  --ram N, --flash N, --freq F   as in arduinoemu (the Nano's RAM / flash, the AVR clock)\n"
            "Type \"help\" at the (edb) prompt for the commands.\n",
            p);
}

struct Cli {
    Session &S;
    Commands &C;
    double speed, max_time;
    Cli(Session &s, Commands &c, double sp, double mt) : S(s), C(c), speed(sp), max_time(mt) {}

    bool mid_line = false;   // the firmware's last output did not end a line
    void print_serial() {
        std::string s = S.serial_out();
        if (s.empty()) return;
        fwrite(s.data(), 1, s.size(), stdout);
        fflush(stdout);
        mid_line = s[s.size() - 1] != '\n';
    }
    // runs until the session stops; Ctrl-C pauses it
    void wait_stop() {
        Machine &m = *S.m;
        uint64_t start = m.cycles;
        uint64_t limit = max_time > 0 ? (uint64_t)(max_time * m.f_cpu) : 0;
        double last = detail::mono();
        StopInfo st;
        g_interrupt = false;   // a Ctrl-C typed at the prompt is not for this run
        for (;;) {
            if (g_interrupt.exchange(false)) S.request_pause();
            uint64_t slice = FAST_SLICE;
            if (speed > 0) {
                double now = detail::mono();
                double dt = std::min(now - last, MAX_SLICE_S);
                last = now;
                slice = std::max<uint64_t>(1, (uint64_t)(dt * m.f_cpu * speed));
            }
            if (limit && m.cycles - start + slice > limit) slice = limit > m.cycles - start ? limit - (m.cycles - start) : 1;
            bool stopped = S.advance(slice, st);
            print_serial();
            if (stopped) break;
            if (limit && m.cycles - start >= limit) {
                S.pause();
                st = S.last_stop;
                printf("\n[edb: --max-time %g s reached]\n", max_time);
                break;
            }
            if (speed > 0) usleep(PACE_SLEEP_US);
        }
        std::string t = C.stop_text(st);
        if (mid_line && !t.empty() && t[0] != '\n') fputc('\n', stdout);
        mid_line = false;
        fputs(t.c_str(), stdout);
        fflush(stdout);
    }
    // one command line; false on quit
    bool exec(const std::string &line) {
        std::string out;
        bool keep = C.execute(line, out);
        fputs(out.c_str(), stdout);
        if (C.run_started()) {
            int n = C.run_count();
            std::string word = line.substr(0, line.find_first_of(" \t"));
            wait_stop();
            for (int i = 1; i < n && S.last_stop.reason == StopReason::Step; i++) {
                std::string o2;
                C.execute(word, o2);
                fputs(o2.c_str(), stdout);
                if (!C.run_started()) break;
                wait_stop();
            }
        }
        fflush(stdout);
        return keep;
    }
};
}

int main(int argc, char **argv) {
    std::string file, gdb_addr;
    std::vector<std::pair<char, std::string> > pre;   // 'x' file or 'e' command, in order
    std::vector<std::string> dirs;
    bool batch = false, quiet = false, dap = false;
    int board = -1;
    Options o;
    double speed = DEFAULT_SPEED, max_time = 0;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        bool more = i + 1 < argc;
        if ((a == "--board" || a == "--mcu") && more) {
            board = find_board(argv[++i]);
            if (board < 0) { fprintf(stderr, "--board: nano, mega, attiny2313, zero, due or bluepill\n"); return 1; }
        } else if (a == "-x" && more) pre.push_back(std::make_pair('x', std::string(argv[++i])));
        else if ((a == "-ex" || a == "--ex" || a == "-e") && more) pre.push_back(std::make_pair('e', std::string(argv[++i])));
        else if (a == "-batch" || a == "--batch") batch = true;
        else if (a == "-q" || a == "-quiet" || a == "--quiet") quiet = true;
        else if (a == "--dap") dap = true;
        else if (a == "--gdb" && more) gdb_addr = argv[++i];
        else if (a == "--speed" && more) speed = atof(argv[++i]);
        else if (a == "--max-time" && more) max_time = atof(argv[++i]);
        else if (a == "-S" && more) dirs.push_back(argv[++i]);
        else if (a == "--ram" && more) o.ram_bytes = (uint32_t)detail::parse_size(argv[++i]);
        else if (a == "--flash" && more) o.flash_bytes = (uint32_t)detail::parse_size(argv[++i]);
        else if (a == "--freq" && more) o.f_cpu = detail::parse_freq(argv[++i]);
        else if (a == "-h" || a == "--help") { usage(argv[0]); return 0; }
        else if (!a.empty() && a[0] != '-') file = a;
        else { usage(argv[0]); return 1; }
    }
    signal(SIGPIPE, SIG_IGN);   // an IDE that closes the pipe ends edb by EOF / write error, not by a signal
    if (board < 0 && !file.empty()) board = elf_board(file);
    if (board < 0 && !file.empty()) {
        size_t dot = file.rfind('.');
        board = elf_board((dot == std::string::npos ? file : file.substr(0, dot)) + ".elf");
    }
    if (board < 0) board = BOARD_NANO;
    Session S((Board)board, o);
    S.src_dirs = dirs;
    Commands C(S);
    if (!file.empty()) {
        std::string err, info;
        if (!S.load(file, err, &info)) { fprintf(stderr, "edb: %s\n", err.c_str()); return 1; }
        if (!dap && !quiet) printf("Reading symbols from %s%s\n", file.c_str(), info.c_str());
    }
    if (dap) {
        DapServer D(S, C, 0, 1);
        D.speed = speed;
        return D.run();
    }
    if (!gdb_addr.empty()) {
        GdbServer G(S, C);
        std::string err;
        if (!G.listen(gdb_addr, err)) { fprintf(stderr, "edb: %s\n", err.c_str()); return 1; }
        if (G.address().compare(0, 4, "127.") != 0)
            fprintf(stderr, "edb: warning: %s is open to the network; whoever connects controls the board (no authentication)\n", G.address().c_str());
        fprintf(stderr, "edb: %s (%s) waiting for gdb on %s\n", S.m->board.board_name, S.m->board.chip_name, G.address().c_str());
        G.speed = speed;
        return G.run();
    }
    signal(SIGINT, on_sigint);
    Cli cli(S, C, speed, max_time);
    if (!quiet && !batch)
        printf("edb (arduinoEmu) on the %s (%s). Type \"help\" for the commands.\n", S.m->board.board_name, S.m->board.chip_name);
    for (size_t i = 0; i < pre.size(); i++) {
        bool keep = pre[i].first == 'x' ? cli.exec("source " + pre[i].second) : cli.exec(pre[i].second);
        if (!keep) return 0;
    }
    if (batch) return 0;
    std::string line;
    for (;;) {
        fputs("(edb) ", stdout);
        fflush(stdout);
        if (!std::getline(std::cin, line)) { fputs("quit\n", stdout); break; }
        if (!cli.exec(line)) break;
    }
    return 0;
}
