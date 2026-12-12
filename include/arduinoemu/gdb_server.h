// arduinoEmu - a GDB remote serial protocol server on a Session: arm-none-eabi-gdb, avr-gdb, gdb-multiarch, and the
// IDEs that drive them (VS Code cppdbg, CLion, Eclipse) connect with "target remote :PORT". One client at a time.
//
// Two ways to drive it:
//   run()      edb --gdb: the server owns the loop (poll the sockets; run the firmware in slices while it runs)
//   service()  the TUI: called from the TUI's own loop, never blocks; the TUI runs the firmware itself and every stop
//              reaches gdb through Session::on_stop (the server hooks it, keeping any earlier hook)
// SPDX-License-Identifier: MIT
#ifndef ARDUINOEMU_GDB_SERVER_H
#define ARDUINOEMU_GDB_SERVER_H

#include <functional>
#include <map>
#include <string>

#include "arduinoemu/commands.h"
#include "arduinoemu/session.h"

namespace arduinoemu {

class GdbServer {
public:
    GdbServer(Session &s, Commands &c);
    ~GdbServer();
    GdbServer(const GdbServer &) = delete;
    GdbServer &operator=(const GdbServer &) = delete;

    // "[HOST:]PORT" ("3333", ":3333", "0.0.0.0:3333"); HOST defaults to 127.0.0.1. Port 0: any free port.
    bool listen(const std::string &addr, std::string &err);
    std::string address() const;      // "127.0.0.1:3333"
    int port() const { return bound_port; }
    bool connected() const { return cfd >= 0; }
    void close_all();
    void disconnect() { drop_client(); }   // the client only; the server keeps listening

    int run();                        // edb: until a signal stops it
    void service();                   // the TUI: accept / read / answer what is waiting, without blocking
    double speed = 1.0;               // run(): x real time; 0 = as fast as possible
    std::string status;               // one line for the TUI: "gdb connected from 127.0.0.1:52144"

    // for tests: no socket; feed() takes bytes as if from a client and returns what the server sent, take()
    // returns what it sent since (the stop reply after a run)
    std::string feed(const std::string &bytes);
    std::string take() { std::string s; s.swap(outbuf); return s; }

    static const size_t MAX_PACKET = 16384;   // bytes of one packet (PacketSize, in hex, in qSupported)
    static const size_t MAX_INBUF = 4 * MAX_PACKET;   // unanswered input past this drops the client

private:
    Session &S;
    Commands &C;
    int lfd = -1, cfd = -1;
    int bound_port = 0;
    std::string host;
    std::string inbuf, outbuf;         // outbuf: collects replies when feed() is used
    bool capture = false;
    bool no_ack = false;
    bool fresh = true;                 // nothing read yet from this client
    size_t drops = 0;                  // connections ended (a packet handler may end one)
    bool waiting = false;              // gdb resumed the target and waits for a stop reply
    std::map<uint32_t, int> bps;       // address -> session breakpoint id (Z0 / Z1)
    std::map<uint32_t, int> wps;       // address -> session watchpoint id (Z2)
    std::function<void(const StopInfo &)> prev_on_stop;

    void accept_client();
    bool read_client();                // false when the client went away
    void process();                    // the complete packets in inbuf
    void packet(const std::string &p);
    void send_raw(const std::string &s);
    void reply(const std::string &payload);
    void stopped(const StopInfo &st);
    std::string stop_reply(const StopInfo &st) const;
    std::string read_regs() const;
    bool write_regs(const std::string &hex);
    int reg_bytes(int i) const;
    bool read_mem(uint32_t addr, size_t n, std::string &hex) const;
    bool write_mem(uint32_t addr, const std::vector<uint8_t> &b);
    std::string target_xml() const;
    std::string xfer(const std::string &annex, const std::string &range) const;
    void resume(Session::RunKind k);
    std::string monitor(const std::string &hex_cmd);
    void drop_client();
};

} // namespace arduinoemu

#endif
