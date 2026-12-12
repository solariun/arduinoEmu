// arduinoEmu - a Debug Adapter Protocol server on a Session: VS Code (and nvim-dap, Emacs dape, Zed ...) debug
// any board through it, with no gdb. It reads requests (Content-Length framed JSON) from one file descriptor and
// writes responses and events to another; edb --dap uses stdin and stdout.
//
// One thread: while the firmware runs, the loop runs a slice of it, then looks for requests (poll with a short
// timeout, which also paces real time); while it is stopped, the loop sleeps in poll() until a request comes.
// SPDX-License-Identifier: MIT
#ifndef ARDUINOEMU_DAP_SERVER_H
#define ARDUINOEMU_DAP_SERVER_H

#include <map>
#include <string>
#include <vector>

#include "arduinoemu/commands.h"
#include "arduinoemu/json.h"
#include "arduinoemu/session.h"

namespace arduinoemu {

class DapServer {
public:
    DapServer(Session &s, Commands &c, int in_fd, int out_fd);
    int run();                         // until the client disconnects; the exit status
    double speed = 1.0;                // x real time; 0 = as fast as possible
    // for tests: handle one message (its JSON text); what it sends goes to the output descriptor
    void handle_text(const std::string &text);
    static const size_t MAX_HEADER = 8192;        // bytes of headers before the body
    static const size_t MAX_BODY = 16u << 20;     // a larger Content-Length closes the connection

private:
    Session &S;
    Commands &C;
    int in_fd, out_fd;
    int seq = 1;
    bool launched = false, configured = false, quit = false, req_stop_on_entry = false;
    std::string inbuf;
    std::string entry_point;           // runToEntryPoint ("" = none)
    std::map<std::string, std::vector<int> > source_bps;   // client path -> breakpoint ids
    std::vector<int> function_bps, instruction_bps, data_bps;

    // variable references, valid until the firmware runs again
    struct Ref {
        enum Kind { LOCALS, GROUP, STATICS, GLOBALS, CORE, REGISTERS, PINS, CHILDREN } kind;
        int frame;
        int group;
        VarItem item;                  // CHILDREN: the parent
        std::string eval_name;         // CHILDREN: the parent's expression
    };
    std::vector<Ref> refs;
    struct Shown { std::string name, eval; VarItem item; bool reg; int reg_index; };
    std::map<int, std::vector<Shown> > shown;   // what variables() last listed per reference (setVariable)

    void send(const json::Value &msg);
    void respond(const json::Value &req, bool ok, const json::Value &body = json::Value::object(), const std::string &message = "");
    void event(const std::string &name, const json::Value &body = json::Value::object());
    void output(const std::string &category, const std::string &text);
    void handle(const json::Value &req);
    void resume_refs() { refs.clear(); shown.clear(); }
    int add_ref(const Ref &r) { refs.push_back(r); return (int)refs.size(); }
    void begin_run(Session::RunKind k, const json::Value &req);
    void send_stopped(const StopInfo &st);
    void pump_serial();
    json::Value var_json(const VarItem &v, const std::string &eval, int parent_ref);
    json::Value source_json(int file);
    void start_after_config();
    bool extract(std::string &body, bool &bad);
};

std::string base64_encode(const std::vector<uint8_t> &b);
bool base64_decode(const std::string &s, std::vector<uint8_t> &out);

} // namespace arduinoemu

#endif
